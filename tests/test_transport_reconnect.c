/*
 * test_transport_reconnect.c - a second client that connects while the server is
 * still ending the first one.
 *
 * nd100x and nd500x served the next client by stopping the server and starting it
 * again (dap_server_stop + dap_server_start). That closes the LISTENING socket too.
 * A client that connected in the moment between "first client closed" and "listening
 * socket closed" sat in the listen queue of the old socket, and the kernel answered it
 * with a reset when that socket was closed: the client's first read failed with
 * "Connection reset by peer". Seen as the dump_dap test failing now and then in a
 * parallel ctest (nd100x BUGS T3); reproduced with 64 copies of that test side by side.
 *
 * dap_server_end_client() closes the client socket only, so a client already waiting
 * in the listen queue is the next one accepted. This test puts the second client in the
 * queue BEFORE the first one is ended, which is the window above made certain.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "dap_server.h"
#include "dap_transport.h"

static int s_failed = 0;
static int s_checks = 0;

#define CHECK(cond, msg)                                                       \
    do                                                                         \
    {                                                                          \
        s_checks++;                                                            \
        if (!(cond))                                                           \
        {                                                                      \
            printf("  FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);         \
            s_failed++;                                                        \
        }                                                                      \
    } while (0)

/* Connect a plain client socket to 127.0.0.1:port; -1 on failure. */
static int connect_client(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        return -1;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

/* Accept with the transport's own 100 ms wait, tried up to 20 times. */
static int accept_client(DAPTransport *t)
{
    for (int i = 0; i < 20; i++)
    {
        if (dap_transport_accept(t) == 0)
        {
            return 0;
        }
    }
    return -1;
}

int main(void)
{
    DAPServerConfig config;
    memset(&config, 0, sizeof(config));
    config.transport.type = DAP_TRANSPORT_TCP;
    config.transport.config.tcp.host = "127.0.0.1";
    config.transport.config.tcp.port = 0; /* any free port; read back below */
    DAPServer *server = dap_server_create(&config);
    CHECK(server != NULL, "server created");
    if (!server)
    {
        return 1;
    }
    CHECK(dap_server_start(server) == 0, "server listens");

    struct sockaddr_in bound;
    socklen_t len = sizeof(bound);
    int port = 0;
    if (getsockname((int)server->transport->listen_fd, (struct sockaddr *)&bound, &len) == 0)
    {
        port = ntohs(bound.sin_port);
    }
    CHECK(port > 0, "the listening port is known");

    int first = connect_client(port);
    CHECK(first >= 0, "first client connects");
    CHECK(accept_client(server->transport) == 0, "first client accepted");

    /* The second client connects while the first is still being served: it waits in the
     * listen queue. */
    int second = connect_client(port);
    CHECK(second >= 0, "second client connects into the listen queue");

    dap_socket_t listen_before = server->transport->listen_fd;
    CHECK(dap_server_end_client(server) == 0, "the first client is ended");
    CHECK(server->transport->client_fd == DAP_INVALID_SOCKET, "no client after the end");
    CHECK(server->transport->listen_fd == listen_before, "the listening socket is kept");
    CHECK(server->is_running, "the server still runs");

    /* The first client sees an orderly close (0), not a reset. */
    char buf[16];
    ssize_t n = recv(first, buf, sizeof(buf), 0);
    CHECK(n == 0, "first client reads the end of the line");

    CHECK(accept_client(server->transport) == 0, "the waiting second client is accepted");
    CHECK(dap_transport_send(server->transport, "{\"x\":1}") == 0, "server writes to it");
    n = recv(second, buf, sizeof(buf), 0);
    CHECK(n > 0, "second client reads it, no reset");
    if (n < 0)
    {
        printf("  recv: %s\n", strerror(errno));
    }

    close(first);

    /* The second client closes its own side. The server must see the client as gone even
     * when errno still holds EAGAIN from an earlier wait: recv() gives 0 at the end of the
     * line and sets no errno, and dap_server_run() read the old EAGAIN as "no data yet",
     * so it kept the dead client forever and never accepted the next one (nd100x BUGS D1:
     * after a client left, the next client's initialize was never answered). */
    /* Read all the server wrote first: a socket closed with unread data sends a reset,
     * which the server does see; the orderly close (FIN) is the case that was missed. */
    usleep(20000);
    while (recv(second, buf, sizeof(buf), MSG_DONTWAIT) > 0)
    {
    }
    close(second);
    usleep(20000);
    errno = EAGAIN;
    CHECK(dap_server_run(server) == 0, "the server loop runs once");
    CHECK(!server->is_running, "a client that closed its side is seen as gone");

    /* Writing to that closed client must give an error, not end the process. The first write
     * gets a reset back, the next one raised SIGPIPE, whose default action killed the whole
     * program (nd100x died with signal 13 when it sent its last events after a client had
     * gone: BUGS D1). */
    (void)dap_transport_send(server->transport, "{\"x\":2}");
    usleep(20000);
    CHECK(dap_transport_send(server->transport, "{\"x\":3}") != 0, "a write to a gone client is an error");
    CHECK(1, "the process is still alive after writing to a gone client");
    CHECK(dap_server_end_client(server) == 0, "the second client is ended");
    dap_server_stop(server);
    dap_server_free(server);

    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
