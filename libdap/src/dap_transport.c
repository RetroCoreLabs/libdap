/*
 * Copyright (c) 2025 Ronny Hansen
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file dap_transport.c
 * @brief Transport layer implementation for the DAP library
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
/* All the socket headers that used to be listed here individually - netdb,
 * sys/socket, sys/un, netinet/in, netinet/tcp, arpa/inet, unistd, fcntl,
 * sys/select, sys/time - are POSIX-only. dap_net_compat.h pulls in the right
 * set for the platform (those on POSIX, winsock2 + ws2tcpip on Windows) and
 * supplies dap_socket_close(), dap_socket_errno() and
 * dap_socket_set_nonblocking() for the calls that have no Winsock equivalent.
 *
 * select() itself needs no wrapper: Winsock provides it with the same shape,
 * as long as it is only ever handed SOCKETS (which is the case here). */
#include "dap_transport.h"
#include "dap_error.h"

#define DEBUG_LOG_ENABLED 0

// Debug logging macro - doesn't check transport->debuglog directly
#define DEBUG_LOG(...)                                                     \
    do                                                                     \
    {                                                                      \
        if (DEBUG_LOG_ENABLED)                                             \
        {                                                                  \
            fprintf(stderr, "[DAP TRANSPORT %s:%d] ", __func__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                                  \
            fprintf(stderr, "\n");                                         \
            fflush(stderr);                                                \
        }                                                                  \
    } while (0)

// Debug logging macro that also checks transport->debuglog
#define DEBUG_LOG_CHECK(transport, ...)                                    \
    do                                                                     \
    {                                                                      \
        if (DEBUG_LOG_ENABLED && (transport && transport->debuglog))       \
        {                                                                  \
            fprintf(stderr, "[DAP TRANSPORT %s:%d] ", __func__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                                  \
            fprintf(stderr, "\n");                                         \
            fflush(stderr);                                                \
        }                                                                  \
    } while (0)

static struct DAPWriter *writer_create(void);
static int writer_start(DAPTransport *transport, dap_socket_t fd);
static void writer_end(DAPTransport *transport);

DAPTransport *dap_transport_create(const DAPTransportConfig *config)
{
    if (!config)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid configuration");
        return NULL;
    }

    DEBUG_LOG("Creating transport with type %d", config->type);
    DAPTransport *transport = malloc(sizeof(DAPTransport));
    if (!transport)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to allocate transport");
        return NULL;
    }

    transport->config = *config;
    transport->listen_fd = DAP_INVALID_SOCKET;
    transport->client_fd = DAP_INVALID_SOCKET;
    transport->is_server = true;
    transport->debuglog = false; // Initialize debuglog to false by default
    transport->writer = writer_create();
    if (!transport->writer)
    {
        free(transport);
        dap_error_set(DAP_ERROR_MEMORY, "Failed to allocate the queue to the client");
        return NULL;
    }

    return transport;
}

int dap_transport_start(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }

    DEBUG_LOG("Starting transport");
    switch (transport->config.type)
    {
    case DAP_TRANSPORT_TCP:
    {
        DEBUG_LOG("Creating TCP socket");
        /* On Windows nothing below works until WSAStartup has run. Refcounted,
         * so calling it again from the client side is harmless. */
        if (dap_net_init() != 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to initialise socket layer");
            return -1;
        }
        dap_socket_t fd = (dap_socket_t)socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to create socket");
            return -1;
        }

        // Allow reuse of the address
        int opt = 1;
        if (setsockopt(DAP_SOCK(fd), SOL_SOCKET, SO_REUSEADDR, DAP_SOCKOPT(&opt), sizeof(opt)) < 0)
        {
            int e = dap_socket_errno();
            DEBUG_LOG("Failed to set socket option: %s (errno=%d)", dap_socket_strerror(e), e);
            dap_socket_close(fd);
            return -1;
        }

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(transport->config.config.tcp.port);

        DEBUG_LOG("Binding to port %d", transport->config.config.tcp.port);
        if (bind(DAP_SOCK(fd), (struct sockaddr *)&addr, sizeof(addr)) < 0)
        {
            int e = dap_socket_errno();
            DEBUG_LOG("Failed to bind socket: %s (errno=%d)", dap_socket_strerror(e), e);
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to bind socket");
            dap_socket_close(fd);
            return -1;
        }

        DEBUG_LOG("Listening for connections");
        if (listen(DAP_SOCK(fd), 5) < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to listen on socket");
            dap_socket_close(fd);
            return -1;
        }

        transport->listen_fd = fd;
        transport->client_fd = DAP_INVALID_SOCKET;
        DEBUG_LOG("TCP transport started successfully");
        break;
    }

    case DAP_TRANSPORT_UNIX:
    {
#ifndef DAP_HAVE_AF_UNIX
        /* Windows gained AF_UNIX in 10 build 17063, but only through
         * <afunix.h>. A toolchain without that header cannot build this at
         * all, so refuse cleanly instead of failing to compile. */
        dap_error_set(DAP_ERROR_NOT_IMPLEMENTED,
                      "UNIX-socket transport is not available on this platform");
        return -1;
#else
        if (dap_net_init() != 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to initialise socket layer");
            return -1;
        }
        dap_socket_t fd = (dap_socket_t)socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to create socket");
            return -1;
        }

        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, transport->config.config.unix_socket.path,
                sizeof(addr.sun_path) - 1);

        /* Remove a stale socket file left by a previous run. remove() rather
         * than unlink(): identical for files, and it is in <stdio.h> on every
         * platform, whereas unlink() needs unistd.h. */
        remove(transport->config.config.unix_socket.path);

        if (bind(DAP_SOCK(fd), (struct sockaddr *)&addr, sizeof(addr)) < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to bind socket");
            dap_socket_close(fd);
            return -1;
        }

        if (listen(DAP_SOCK(fd), 5) < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to listen on socket");
            dap_socket_close(fd);
            return -1;
        }

        transport->listen_fd = fd;
        transport->client_fd = DAP_INVALID_SOCKET;
        break;
#endif
    }

    case DAP_TRANSPORT_PIPE:
    case DAP_TRANSPORT_STDIO:
        dap_error_set(DAP_ERROR_NOT_IMPLEMENTED, "Transport type not implemented");
        return -1;

    default:
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport type");
        return -1;
    }

    return 0;
}

int dap_transport_accept(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }

    if (transport->listen_fd < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Transport not started");
        return -1;
    }

    DEBUG_LOG("Waiting for client connection");

    // Set up select timeout
    fd_set read_fds;
    struct timeval tv;
    FD_ZERO(&read_fds);
    FD_SET(DAP_SOCK(transport->listen_fd), &read_fds);

    // Set timeout to 100ms
    tv.tv_sec = 0;
    tv.tv_usec = 100000; // 100ms in microseconds

    /* Wait for connection with timeout.
     * The first argument is ignored by Winsock (it tracks fd_set membership by
     * handle, not by numbering), and passing listen_fd + 1 on a large SOCKET
     * handle is harmless there. On POSIX it still means what it always did. */
    int select_result = select((int)(transport->listen_fd + 1), &read_fds, NULL, NULL, &tv);
    if (select_result < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Select failed");
        return -1;
    }
    if (select_result == 0)
    {
        /* Timeout. Deliberately the C-library errno and NOT the socket error:
         * this is a hand-rolled signal to the caller, and dap_server.c reads it
         * back with the same plain errno test. Keeping both ends on errno makes
         * the handshake work identically on Windows, where Winsock errors would
         * never have shown up in errno at all. */
        errno = EAGAIN;
        return -1;
    }

    // Connection is available, accept it
    struct sockaddr_in client_addr;
    dap_socklen_t client_len = sizeof(client_addr);
    dap_socket_t client_fd = (dap_socket_t)accept(DAP_SOCK(transport->listen_fd),
                                                  (struct sockaddr *)&client_addr, &client_len);
    if (client_fd < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to accept connection");
        return -1;
    }

    if (writer_start(transport, client_fd) != 0)
    {
        dap_socket_close(client_fd);
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to start the thread that sends to the client");
        return -1;
    }
    transport->client_fd = client_fd;
#if !defined(_WIN32) && !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
    /* no MSG_NOSIGNAL here: a write to a gone client must not raise SIGPIPE (dap_net_compat.h) */
    {
        int on = 1;
        (void)setsockopt(DAP_SOCK(client_fd), SOL_SOCKET, SO_NOSIGPIPE, DAP_SOCKOPT(&on), sizeof(on));
    }
#endif

    // Convert IP address to string safely
    char ip_str[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &client_addr.sin_addr, ip_str, sizeof(ip_str)) == NULL)
    {
        if (transport->debuglog)
        {
            DEBUG_LOG("Client connected from unknown address");
        }
    }
    else
    {
        if (transport->debuglog)
        {
            DEBUG_LOG("Client connected from %s:%d", ip_str, ntohs(client_addr.sin_port));
        }
    }

    return 0;
}

/// @brief Check if the transport is connected
/// @param transport Transport instance
/// @return 0 if not connected, 1 if connected
int dap_transport_is_connected(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }
    return transport->client_fd >= 0;
}

/// @brief Close the client socket only; the listening socket stays open, so a client
/// already waiting in its queue is the next one accepted (nd100x BUGS T3)
/// @param transport Transport instance
/// @return 0 on success, -1 when the transport is not listening
int dap_transport_close_client(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }
    if (transport->listen_fd < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Transport not started");
        return -1;
    }
    if (transport->client_fd >= 0)
    {
        writer_end(transport); // first what is still queued, and no send on a closed socket
        dap_socket_close(transport->client_fd);
        transport->client_fd = DAP_INVALID_SOCKET;
    }
    return 0;
}

/// @brief Stop the transport layer
/// @param transport Transport instance
/// @return 0 on success, -1 on failure
int dap_transport_stop(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }

    if (transport->client_fd >= 0)
    {
        writer_end(transport); // first what is still queued, and no send on a closed socket
        dap_socket_close(transport->client_fd);
        transport->client_fd = DAP_INVALID_SOCKET;
    }

    if (transport->listen_fd >= 0)
    {
        dap_socket_close(transport->listen_fd);
        transport->listen_fd = DAP_INVALID_SOCKET;
        /* Balances the dap_net_init() in dap_transport_start(). Refcounted, so
         * a client transport still running keeps Winsock alive. */
        dap_net_shutdown();
    }

    return 0;
}

/********************************** THE QUEUE TO THE CLIENT **********************************/

/* How long the end of a client waits for the messages still in the queue: this long without one byte
 * less in it, and never longer than the second time. */
#define DRAIN_STILL_MS 1000
#define DRAIN_MAX_MS   5000

typedef struct DAPQueued
{
    struct DAPQueued *next;
    size_t length;
    char text[]; /* ends with a 0 */
} DAPQueued;

/* All fields are guarded by the lock, but for the socket, which the thread alone uses for sending
 * while it runs. */
struct DAPWriter
{
    pthread_mutex_t lock;
    pthread_cond_t changed; /* a message came, a message has gone, or the end is asked for */
    pthread_t thread;
    bool running;           /* the thread is started and not joined yet */
    bool ending;            /* the thread ends when the queue is empty */
    bool stop_now;          /* the thread ends, whatever is in the queue */
    bool failed;            /* a send has failed: the client is gone */
    dap_socket_t fd;
    DAPQueued *first;
    DAPQueued *last;
    size_t bytes;           /* in the queue, with the message that is being sent */
    unsigned long left_out;
};

static int write_message(DAPTransport *transport, dap_socket_t fd, const char *message);

/// @brief The thread that sends the queued messages to the client, in order
static void *writer_thread(void *arg)
{
    DAPTransport *transport = arg;
    struct DAPWriter *w = transport->writer;

    pthread_mutex_lock(&w->lock);
    while (!w->stop_now)
    {
        DAPQueued *m = w->first;
        if (!m)
        {
            if (w->ending)
            {
                break;
            }
            pthread_cond_wait(&w->changed, &w->lock);
            continue;
        }
        w->first = m->next;
        if (!w->first)
        {
            w->last = NULL;
        }
        const bool send_it = !w->failed;
        pthread_mutex_unlock(&w->lock);

        /* here a client that does not read may hold this thread; nobody waits for the lock */
        const int result = send_it ? write_message(transport, w->fd, m->text) : -1;

        pthread_mutex_lock(&w->lock);
        w->bytes -= m->length;
        free(m);
        if (result != 0)
        {
            w->failed = true;
        }
        pthread_cond_broadcast(&w->changed);
    }
    pthread_mutex_unlock(&w->lock);
    return NULL;
}

/// @brief Make the queue; its lock lives as long as the transport
static struct DAPWriter *writer_create(void)
{
    struct DAPWriter *w = calloc(1, sizeof(*w));
    if (!w)
    {
        return NULL;
    }
    if (pthread_mutex_init(&w->lock, NULL) != 0)
    {
        free(w);
        return NULL;
    }
    if (pthread_cond_init(&w->changed, NULL) != 0)
    {
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    w->fd = DAP_INVALID_SOCKET;
    return w;
}

/// @brief Start the thread for an accepted client
static int writer_start(DAPTransport *transport, dap_socket_t fd)
{
    struct DAPWriter *w = transport->writer;
    pthread_mutex_lock(&w->lock);
    w->ending = false;
    w->stop_now = false;
    w->failed = false;
    w->left_out = 0;
    w->fd = fd;
#ifndef _WIN32
    /* the signals of the process are for its other threads */
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
#endif
    const int result = pthread_create(&w->thread, NULL, writer_thread, transport);
#ifndef _WIN32
    pthread_sigmask(SIG_SETMASK, &before, NULL);
#endif
    w->running = (result == 0);
    pthread_mutex_unlock(&w->lock);
    return result == 0 ? 0 : -1;
}

/// @brief Wait until the queue is empty, for as long as the client goes on reading
static void writer_drain_locked(struct DAPWriter *w)
{
    size_t seen = w->bytes;
    int still_ms = 0;
    for (int total_ms = 0; total_ms < DRAIN_MAX_MS && still_ms < DRAIN_STILL_MS; total_ms += 10)
    {
        if (w->bytes == 0 || w->failed)
        {
            return;
        }
        /* a plain sleep: a timed wait would need the clock of the condition, which differs
         * between the platforms */
        pthread_mutex_unlock(&w->lock);
        usleep(10000);
        pthread_mutex_lock(&w->lock);
        still_ms = (w->bytes == seen) ? still_ms + 10 : 0;
        seen = w->bytes;
    }
}

/// @brief End the thread: what is queued is sent first when the client still reads
static void writer_end(DAPTransport *transport)
{
    struct DAPWriter *w = transport->writer;
    if (!w)
    {
        return;
    }
    pthread_mutex_lock(&w->lock);
    if (!w->running)
    {
        pthread_mutex_unlock(&w->lock);
        return;
    }
    w->running = false; /* from here on no other caller joins it, and nothing is queued */
    w->ending = true;
    pthread_cond_broadcast(&w->changed);
    writer_drain_locked(w);
    if (w->bytes > 0)
    {
        /* the client does not read: a send that waits for it gives an error now */
        w->stop_now = true;
        shutdown(DAP_SOCK(w->fd), DAP_SHUT_RDWR);
    }
    pthread_mutex_unlock(&w->lock);
    pthread_join(w->thread, NULL);

    pthread_mutex_lock(&w->lock);
    while (w->first)
    {
        DAPQueued *m = w->first;
        w->first = m->next;
        free(m);
    }
    w->last = NULL;
    w->bytes = 0;
    w->fd = DAP_INVALID_SOCKET;
    pthread_mutex_unlock(&w->lock);
}

/// @brief Put a message at the end of the queue
/// @param may_leave_out An output event: left out when the client is too far behind
/// @return 0 queued, 1 left out, -1 the client is gone or there is no memory
static int writer_put(struct DAPWriter *w, const char *message, bool may_leave_out)
{
    const size_t length = strlen(message);
    pthread_mutex_lock(&w->lock);
    if (!w->running || w->failed)
    {
        pthread_mutex_unlock(&w->lock);
        dap_error_set(DAP_ERROR_TRANSPORT, "The client is gone");
        return -1;
    }
    if (may_leave_out && w->bytes + length > DAP_QUEUE_OUTPUT_LIMIT)
    {
        w->left_out++;
        pthread_mutex_unlock(&w->lock);
        return 1;
    }
    DAPQueued *m = malloc(sizeof(*m) + length + 1);
    if (!m)
    {
        pthread_mutex_unlock(&w->lock);
        dap_error_set(DAP_ERROR_MEMORY, "Failed to queue a message");
        return -1;
    }
    m->next = NULL;
    m->length = length;
    memcpy(m->text, message, length + 1);
    if (w->last)
    {
        w->last->next = m;
    }
    else
    {
        w->first = m;
    }
    w->last = m;
    w->bytes += length;
    pthread_cond_broadcast(&w->changed);
    pthread_mutex_unlock(&w->lock);
    return 0;
}

int dap_transport_send(DAPTransport *transport, const char *message)
{
    if (!transport || !message)
    {
        return -1;
    }
    if (transport->is_server)
    {
        return writer_put(transport->writer, message, false);
    }
    return write_message(transport, transport->client_fd, message);
}

int dap_transport_send_output(DAPTransport *transport, const char *message)
{
    if (!transport || !message)
    {
        return -1;
    }
    if (transport->is_server)
    {
        return writer_put(transport->writer, message, true);
    }
    return write_message(transport, transport->client_fd, message);
}

unsigned long dap_transport_take_left_out(DAPTransport *transport)
{
    if (!transport || !transport->writer)
    {
        return 0;
    }
    struct DAPWriter *w = transport->writer;
    unsigned long n = 0;
    pthread_mutex_lock(&w->lock);
    if (w->bytes <= DAP_QUEUE_OUTPUT_LIMIT / 2)
    {
        n = w->left_out;
        w->left_out = 0;
    }
    pthread_mutex_unlock(&w->lock);
    return n;
}

bool dap_transport_is_full(DAPTransport *transport)
{
    if (!transport || !transport->writer)
    {
        return false;
    }
    pthread_mutex_lock(&transport->writer->lock);
    const bool full = transport->writer->bytes > DAP_QUEUE_FULL;
    pthread_mutex_unlock(&transport->writer->lock);
    return full;
}

bool dap_transport_has_failed(DAPTransport *transport)
{
    if (!transport || !transport->writer)
    {
        return false;
    }
    pthread_mutex_lock(&transport->writer->lock);
    const bool failed = transport->writer->failed;
    pthread_mutex_unlock(&transport->writer->lock);
    return failed;
}

/// @brief Write one message to a socket: the header and the text. Waits when the other side does not read.
/// @return 0 on success, -1 when the other side is gone
static int write_message(DAPTransport *transport, dap_socket_t fd, const char *message)
{
    DEBUG_LOG_CHECK(transport, "Sending message - Length: %zu", strlen(message));

    // Format the message with header - ENSURE PROPER LINE ENDINGS
    char header[64];
    size_t content_length = strlen(message);
    // Use explicit \r\n sequence as bytes, not as string literals that might get converted
    int header_length = snprintf(header, sizeof(header), "Content-Length: %zu%c%c%c%c",
                                 content_length, 13, 10, 13, 10);

    if (header_length < 0 || (size_t)header_length >= sizeof(header))
    {
        DEBUG_LOG_CHECK(transport, "Header too long");
        return -1;
    }

    // Set TCP_NODELAY to ensure timely delivery
    if (transport->config.type == DAP_TRANSPORT_TCP)
    {
        int flag = 1;
        if (setsockopt(DAP_SOCK(fd), IPPROTO_TCP, TCP_NODELAY,
                       DAP_SOCKOPT(&flag), sizeof(flag)) < 0)
        {
            DEBUG_LOG_CHECK(transport, "Failed to set TCP_NODELAY: %s",
                            dap_socket_strerror(dap_socket_errno()));
        }
        else
        {
            DEBUG_LOG_CHECK(transport, "TCP_NODELAY set successfully");
        }
    }

    /* dap_ssize_t, not ssize_t: Winsock's send/recv return int and MinGW has no
     * ssize_t in its socket headers. */
    dap_ssize_t total_sent = 0;
    dap_ssize_t remaining = header_length;
    const char *curr_ptr = header;

    if (transport->debuglog)
    {
        DEBUG_LOG_CHECK(transport, "------------------------------>>>>>");
        DEBUG_LOG_CHECK(transport, "Sending message - Header length: %d, Content length: %zu",
                        header_length, content_length);
        DEBUG_LOG_CHECK(transport, "Content: '%s'", message);
    }

    // Send header
    while (remaining > 0)
    {
        dap_ssize_t sent = send(DAP_SOCK(fd), DAP_CBUF(curr_ptr),
                                DAP_LEN(remaining), DAP_SEND_FLAGS);
        if (sent <= 0)
        {
            int e = dap_socket_errno();
            if (e == DAP_EINTR)
            {
                continue;
            }
            DEBUG_LOG_CHECK(transport, "Failed to send header: %s", dap_socket_strerror(e));
            return -1;
        }
        total_sent += sent;
        curr_ptr += sent;
        remaining -= sent;
    }

    /* %ld with a long cast, not %zd: dap_ssize_t is ssize_t on POSIX but plain
     * int on Windows, so no single length modifier is right for both. */
    DEBUG_LOG_CHECK(transport, "Header: sent %ld/%d bytes", (long)total_sent, header_length);

    // Reset for content
    total_sent = 0;
    remaining = content_length;
    curr_ptr = message;

    // Send content
    while (remaining > 0)
    {
        dap_ssize_t sent = send(DAP_SOCK(fd), DAP_CBUF(curr_ptr),
                                DAP_LEN(remaining), DAP_SEND_FLAGS);
        if (sent <= 0)
        {
            int e = dap_socket_errno();
            if (e == DAP_EINTR)
            {
                continue;
            }
            DEBUG_LOG_CHECK(transport, "Failed to send content: %s", dap_socket_strerror(e));
            return -1;
        }
        total_sent += sent;
        curr_ptr += sent;
        remaining -= sent;
    }

    DEBUG_LOG_CHECK(transport, "Content: sent %ld/%zu bytes", (long)total_sent, content_length);
    DEBUG_LOG_CHECK(transport, "Message sent successfully - Total bytes: %zu", header_length + content_length);

    // Force flush the TCP buffer by toggling TCP_NODELAY
    if (transport->config.type == DAP_TRANSPORT_TCP)
    {
        int flag = 0;
        setsockopt(DAP_SOCK(fd), IPPROTO_TCP, TCP_NODELAY,
                   DAP_SOCKOPT(&flag), sizeof(flag));
        flag = 1;
        setsockopt(DAP_SOCK(fd), IPPROTO_TCP, TCP_NODELAY,
                   DAP_SOCKOPT(&flag), sizeof(flag));

        // Force a small write to trigger immediate flush
        char flush_byte = 0;
        send(DAP_SOCK(fd), DAP_CBUF(&flush_byte), 0, DAP_SEND_FLAGS);

        DEBUG_LOG_CHECK(transport, "Socket flush completed");
    }

    return 0;
}

void dap_transport_free(DAPTransport *transport)
{
    if (!transport)
        return;

    dap_transport_stop(transport);
    if (transport->writer)
    {
        pthread_cond_destroy(&transport->writer->changed);
        pthread_mutex_destroy(&transport->writer->lock);
        free(transport->writer);
    }
    free(transport);
}

/**
 * @brief Check if a file descriptor has an error condition
 *
 * @param fd File descriptor to check
 * @param timeout_ms Timeout in milliseconds
 * @return true if error condition exists, false otherwise
 */
static bool check_fd_error(dap_socket_t fd, int timeout_ms)
{
    fd_set error_fds;
    struct timeval tv;

    // Initialize the file descriptor set
    FD_ZERO(&error_fds);
    FD_SET(DAP_SOCK(fd), &error_fds);

    // Set timeout
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    // Check for error condition using select
    int result = select((int)(fd + 1), NULL, NULL, &error_fds, &tv);

    // Return true if select indicates an error condition
    return (result > 0 && FD_ISSET(DAP_SOCK(fd), &error_fds));
}

/**
 * @brief Check if a file descriptor has data available to read
 *
 * @param fd File descriptor to check
 * @param timeout_ms Timeout in milliseconds
 * @return true if data is available to read, false otherwise
 */
static bool check_fd_readable(dap_socket_t fd, int timeout_ms)
{
    fd_set read_fds;
    struct timeval tv;

    // Initialize the file descriptor set
    FD_ZERO(&read_fds);
    FD_SET(DAP_SOCK(fd), &read_fds);

    // Set timeout
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    // Check for readability using select
    int result = select((int)(fd + 1), &read_fds, NULL, NULL, &tv);

    // Return true if select indicates data is available to read
    return (result > 0 && FD_ISSET(DAP_SOCK(fd), &read_fds));
}

int try_receive_message(DAPTransport *transport, char *buf, int maxlen, bool readHeader)
{
    int bufcnt = 0;
    char smallbuf[1]; // We only need 1 byte at a time

    while (true)
    {
        dap_ssize_t rcvcnt = recv(DAP_SOCK(transport->client_fd), DAP_BUF(smallbuf), 1, 0);
        if (rcvcnt == 0)
        {
            /* The client closed its side (an orderly close). recv() sets no errno for
             * that, and dap_server_run() tells "no data yet" (EAGAIN) from "the client is
             * gone" by errno alone: an EAGAIN left by an earlier accept() wait made the
             * server keep the dead client forever and never take the next one (nd100x
             * BUGS D1). Say it plainly. */
            errno = ECONNRESET;
            return -1;
        }
        if (rcvcnt < 0)
        {
            return -1;
        }

        // Bounds check BEFORE writing to prevent buffer overflow.
        // For headers: maxlen is the buffer size, so we must stay within [0..maxlen-2]
        //              to leave room for the null terminator at buf[maxlen-1].
        // For body:    caller allocates maxlen+1 bytes, so writing up to buf[maxlen-1]
        //              and null terminator at buf[maxlen] is safe.
        if (readHeader && bufcnt >= maxlen - 1)
        {
            return -1; // Header too large for buffer
        }

        buf[bufcnt++] = smallbuf[0];

        // Detect end of header
        if (readHeader)
        {
            if (bufcnt >= 4)
            {
                // Check the last 4 bytes in the main buffer for \r\n\r\n
                if (buf[bufcnt - 4] == '\r' &&
                    buf[bufcnt - 3] == '\n' &&
                    buf[bufcnt - 2] == '\r' &&
                    buf[bufcnt - 1] == '\n')
                {
                    break;
                }
            }
        }
        else
        {
            // Read until we have maxlen bytes when receiving body
            if (bufcnt >= maxlen)
                break;
        }
    }
    buf[bufcnt] = '\0';
    return bufcnt;
    
}

/**
 * @brief Receive a message from the transport
 *
 * @param transport The transport to receive from
 * @param message Output parameter for the received message
 * @return int 0 on success, -1 on failure
 */
int dap_transport_receive(DAPTransport *transport, char **message)
{
    if (!transport || !message)
    {
        if (transport && transport->debuglog)
        {
            DEBUG_LOG_CHECK(transport, "Invalid arguments");
        }
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    if (check_fd_error(transport->client_fd, 10))
    {
        return -1;
    }

    if (!check_fd_readable(transport->client_fd, 10))
    {
        return 0;
    }

    // Read header first
    char header_buffer[1024];
    int header_received = try_receive_message(transport, header_buffer, sizeof(header_buffer), true);
    if (header_received <= 0)
    {
        DEBUG_LOG_CHECK(transport, "Failed to receive header: %s",
                        dap_socket_strerror(dap_socket_errno()));
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to receive header");
        return -1;
    }

    // Parse Content-Length
    char *content_length_str = strstr(header_buffer, "Content-Length: ");
    if (!content_length_str)
    {
        DEBUG_LOG_CHECK(transport, "Missing Content-Length header in received data");
        dap_error_set(DAP_ERROR_TRANSPORT, "Missing Content-Length header");
        return -1;
    }
    content_length_str += strlen("Content-Length: ");
    size_t content_length = (size_t)atoi(content_length_str);

    // Validate content length to prevent overflow
    if (content_length > 10 * 1024 * 1024)
    { // Limit to 10MB to prevent malicious inputs
        DEBUG_LOG_CHECK(transport, "Content length too large: %zu", content_length);
        dap_error_set(DAP_ERROR_TRANSPORT, "Content length too large");
        return -1;
    }

    // Skip the two newlines after the header
    char *content_start = strstr(header_buffer, "\r\n\r\n");
    if (!content_start)
    {
        content_start = strstr(header_buffer, "\n\n");
        if (!content_start)
        {
            DEBUG_LOG_CHECK(transport, "Invalid header format - no delimiter found");
            dap_error_set(DAP_ERROR_TRANSPORT, "Invalid header format");
            return -1;
        }
        content_start += 2;
    }
    else
    {
        content_start += 4;
    }

    // Calculate how much of the content we already received in the header buffer
    size_t header_content_len = header_received - (content_start - header_buffer);

    // Make sure we don't exceed the header buffer
    if (header_content_len > (size_t)header_received)
    {
        DEBUG_LOG_CHECK(transport, "Invalid header format - content calculation error");
        dap_error_set(DAP_ERROR_TRANSPORT, "Invalid header format");
        return -1;
    }

    // Allocate buffer for full content with space for null terminator
    char *buffer = malloc(content_length + 1);
    if (!buffer)
    {
        DEBUG_LOG_CHECK(transport, "Failed to allocate memory for message");
        dap_error_set(DAP_ERROR_MEMORY, "Failed to allocate message buffer");
        return -1;
    }

    dap_ssize_t content_received = try_receive_message(transport, buffer, content_length, false);

    if (content_received < 0)
    {
        DEBUG_LOG_CHECK(transport, "Failed to receive content: %s",
                        dap_socket_strerror(dap_socket_errno()));
        free(buffer);
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to receive content");
        return -1;
    }

    // Ensure null termination
    buffer[content_length] = '\0';
    *message = buffer;

    if (transport->debuglog)
    {
        DEBUG_LOG_CHECK(transport, "<<<<<------------------------------");
        DEBUG_LOG_CHECK(transport, "Received message: %zu bytes", content_length);
        DEBUG_LOG_CHECK(transport, "Message content: %s", buffer);
    }

    return 0;
}

/**
 * @brief Connect to a server (client-side function)
 *
 * @param transport Transport instance
 * @return int 0 on success, -1 on failure
 */
int dap_transport_connect(DAPTransport *transport)
{
    if (!transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport");
        return -1;
    }

    if (transport->client_fd >= 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Already connected");
        return -1;
    }

    switch (transport->config.type)
    {
    case DAP_TRANSPORT_TCP:
    {
        // Create socket
        if (dap_net_init() != 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to initialise socket layer");
            return -1;
        }
        dap_socket_t fd = (dap_socket_t)socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to create socket");
            return -1;
        }

        // Enable TCP_NODELAY to disable Nagle's algorithm for timely delivery
        int flag = 1;
        if (setsockopt(DAP_SOCK(fd), IPPROTO_TCP, TCP_NODELAY,
                       DAP_SOCKOPT(&flag), sizeof(flag)) < 0)
        {
            DEBUG_LOG("Warning: Failed to set TCP_NODELAY: %s",
                      dap_socket_strerror(dap_socket_errno()));
        }

        // Set up server address
        struct sockaddr_in server_addr;
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sin_family = AF_INET;
        server_addr.sin_port = htons(transport->config.config.tcp.port);

        /* Resolve the host name.
         * getaddrinfo rather than gethostbyname: gethostbyname is deprecated on
         * both platforms, is not thread-safe, and is IPv4-only. getaddrinfo is
         * the one spelling that exists and behaves the same on POSIX and
         * Winsock. */
        {
            struct addrinfo hints, *res = NULL;
            char portstr[16];
            memset(&hints, 0, sizeof hints);
            hints.ai_family   = AF_INET;          /* sockaddr_in below is IPv4 */
            hints.ai_socktype = SOCK_STREAM;
            snprintf(portstr, sizeof portstr, "%d", transport->config.config.tcp.port);

            if (getaddrinfo(transport->config.config.tcp.host, portstr, &hints, &res) != 0
                || res == NULL)
            {
                dap_error_set(DAP_ERROR_TRANSPORT, "Could not resolve hostname");
                dap_socket_close(fd);
                return -1;
            }
            memcpy(&server_addr, res->ai_addr, sizeof(server_addr));
            freeaddrinfo(res);
        }

        // Connect to server with a timeout to avoid blocking the caller
        // (e.g. a GUI main thread) for 20+ seconds on unreachable hosts.
        dap_socket_set_nonblocking(fd, 1);

        int conn_rc = connect(DAP_SOCK(fd), (struct sockaddr *)&server_addr, sizeof(server_addr));
        /* A non-blocking connect that has not finished reports EINPROGRESS on
         * POSIX and WSAEWOULDBLOCK on Winsock - DAP_EINPROGRESS is whichever
         * applies here. */
        if (conn_rc < 0 && dap_socket_errno() == DAP_EINPROGRESS)
        {
            // Wait for connection with a 3-second timeout
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(DAP_SOCK(fd), &wfds);
            struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };

            int sel = select((int)(fd + 1), NULL, &wfds, NULL, &tv);
            if (sel <= 0)
            {
                dap_error_set(DAP_ERROR_TRANSPORT,
                    sel == 0 ? "Connection timed out" : "Connection failed");
                dap_socket_close(fd);
                return -1;
            }

            // Check if the connection actually succeeded
            int so_error = 0;
            dap_socklen_t so_len = sizeof(so_error);
            getsockopt(DAP_SOCK(fd), SOL_SOCKET, SO_ERROR, DAP_BUF(&so_error), &so_len);
            if (so_error != 0)
            {
                dap_error_set(DAP_ERROR_TRANSPORT, "Connection refused");
                dap_socket_close(fd);
                return -1;
            }
        }
        else if (conn_rc < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to connect to server");
            dap_socket_close(fd);
            return -1;
        }

        // Restore blocking mode for subsequent I/O
        dap_socket_set_nonblocking(fd, 0);

        transport->client_fd = fd;
        break;
    }

    case DAP_TRANSPORT_UNIX:
    {
#ifndef DAP_HAVE_AF_UNIX
        /* See the matching guard in dap_transport_start(): AF_UNIX needs
         * <afunix.h>, which older Windows toolchains do not ship. */
        dap_error_set(DAP_ERROR_NOT_IMPLEMENTED,
                      "UNIX-socket transport is not available on this platform");
        return -1;
#else
        // Create socket
        if (dap_net_init() != 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to initialise socket layer");
            return -1;
        }
        dap_socket_t fd = (dap_socket_t)socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to create socket");
            return -1;
        }

        // Set up server address
        struct sockaddr_un server_addr;
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sun_family = AF_UNIX;
        strncpy(server_addr.sun_path, transport->config.config.unix_socket.path,
                sizeof(server_addr.sun_path) - 1);

        // Connect to server
        if (connect(DAP_SOCK(fd), (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
        {
            dap_error_set(DAP_ERROR_TRANSPORT, "Failed to connect to server");
            dap_socket_close(fd);
            return -1;
        }

        transport->client_fd = fd;
        break;
#endif
    }

    case DAP_TRANSPORT_PIPE:
    case DAP_TRANSPORT_STDIO:
        dap_error_set(DAP_ERROR_NOT_IMPLEMENTED, "Transport type not implemented");
        return -1;

    default:
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid transport type");
        return -1;
    }

    return 0;
}