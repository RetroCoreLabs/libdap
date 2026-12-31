/*
 * test_client_queue.c - a client that does not read must not hold the server.
 *
 * The server sent every message on the thread that had it, with a send() that waits when the
 * client's buffers are full. In an emulator that thread holds the emulated CPU while it answers a
 * request, so a client that stopped reading stopped the machine, and the end of the debugger waited
 * for it for ever. The messages now go through a queue with a thread of its own (dap_transport.c).
 *
 * Checked here: sends return at once; output events are left out when too much waits, and one line
 * tells how many; responses and stopped events are never left out; the order is kept; the end of a
 * client that does not read ends; nothing is sent before the response to initialize.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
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

#define TEXT_SIZE 65536
#define OUTPUTS   100 /* of TEXT_SIZE bytes: more than the sockets and the queue take */
#define LATER     20

static double now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ((double)ts.tv_nsec / 1e9);
}

/* Connect a client with a small receive buffer to 127.0.0.1:port; -1 on failure. */
static int connect_client(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        return -1;
    }
    int small = 4096;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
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

/* The server's own loop until it has taken the client. */
static int accept_client(DAPServer *server)
{
    for (int i = 0; i < 100 && server->transport->client_fd < 0; i++)
    {
        (void)dap_server_run(server);
    }
    return server->transport->client_fd >= 0 ? 0 : -1;
}

/* An output event that starts with its number and is TEXT_SIZE long. */
static void send_numbered_output(DAPServer *server, int number)
{
    static char text[TEXT_SIZE + 1];
    memset(text, '.', TEXT_SIZE);
    text[TEXT_SIZE] = '\0';
    int n = snprintf(text, TEXT_SIZE, "#%d#", number);
    text[n] = '.';
    (void)dap_server_send_output_category(server, DAP_OUTPUT_CONSOLE, text);
}

/* What the client has read, as one text. */
static char *s_text = NULL;
static size_t s_length = 0;
static size_t s_room = 0;

/* Read until nothing comes for quiet_ms, while the server's loop runs. */
static void client_reads(DAPServer *server, int fd, int quiet_ms)
{
    double last = now_seconds();
    while ((now_seconds() - last) * 1000.0 < quiet_ms)
    {
        (void)dap_server_run(server);
        struct pollfd p = { fd, POLLIN, 0 };
        while (poll(&p, 1, 1) > 0)
        {
            if (s_room - s_length < 65537)
            {
                s_room = (s_room * 2) + 1048576;
                char *more = realloc(s_text, s_room);
                if (!more)
                {
                    printf("  FAIL: out of memory\n");
                    exit(1);
                }
                s_text = more;
            }
            ssize_t n = recv(fd, s_text + s_length, 65536, 0);
            if (n <= 0)
            {
                return;
            }
            s_length += (size_t)n;
            s_text[s_length] = '\0';
            last = now_seconds();
        }
    }
}

static int count_of(const char *what)
{
    int n = 0;
    for (const char *p = s_text; p && (p = strstr(p, what)) != NULL; p++)
    {
        n++;
    }
    return n;
}

int main(void)
{
    /* the old server waits here for ever: end the test instead */
    alarm(40);
    setvbuf(stdout, NULL, _IONBF, 0);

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
    CHECK(getsockname((int)server->transport->listen_fd, (struct sockaddr *)&bound, &len) == 0,
          "the listening port is known");
    int port = ntohs(bound.sin_port);

    int client = connect_client(port);
    CHECK(client >= 0 && accept_client(server) == 0, "the client is accepted");

    /* -- before initialize -- */
    (void)dap_server_send_stopped_event(server, "breakpoint", "too early");
    client_reads(server, client, 100);
    CHECK(s_length == 0, "nothing is sent before the client's initialize");
    (void)dap_server_process_message(
        server, "{\"seq\":1,\"type\":\"request\",\"command\":\"initialize\",\"arguments\":{\"adapterID\":\"x\"}}");
    client_reads(server, client, 100);
    const char *response = s_text ? strstr(s_text, "\"type\":\"response\"") : NULL;
    const char *event = s_text ? strstr(s_text, "\"type\":\"event\"") : NULL;
    CHECK(response && event && response < event, "the response to initialize comes before any event");

    /* -- a client that does not read -- */
    s_length = 0;
    double start = now_seconds();
    for (int i = 0; i < OUTPUTS; i++)
    {
        send_numbered_output(server, i);
    }
    CHECK(dap_server_send_stopped_event(server, "breakpoint", "THE STOP") == 0, "a stopped event is taken");
    (void)dap_server_process_message(
        server, "{\"seq\":2,\"type\":\"request\",\"command\":\"configurationDone\",\"arguments\":{}}");
    for (int i = 0; i < LATER; i++)
    {
        send_numbered_output(server, OUTPUTS + i);
    }
    double took = now_seconds() - start;
    printf("  %d sends to a client that does not read took %.3f s\n", OUTPUTS + LATER + 2, took);
    CHECK(took < 2.0, "the sends do not wait for the client");

    client_reads(server, client, 300);
    int came = 0;
    int last = -1;
    int in_order = 1;
    for (const char *p = s_text; p && (p = strstr(p, "\"output\":\"#")) != NULL; p++)
    {
        int number = (int)strtol(p + 11, NULL, 10);
        in_order = in_order && number > last;
        last = number;
        came++;
    }
    CHECK(in_order, "the output that came is in order");
    CHECK(count_of("THE STOP") == 1, "the stopped event came, once");
    CHECK(count_of("\"request_seq\":2") == 1, "the response came, once");
    CHECK(count_of("output messages left out") == 1, "one line tells that output was left out");
    const char *note = s_text ? strstr(s_text, " output messages left out") : NULL;
    int told = 0;
    if (note)
    {
        const char *digits = note;
        while (digits > s_text && digits[-1] >= '0' && digits[-1] <= '9')
        {
            digits--;
        }
        told = (int)strtol(digits, NULL, 10);
    }
    printf("  %d outputs came, %d were told to be left out\n", came, told);
    CHECK(told > 0 && came + told == OUTPUTS + LATER, "its number is right");

    /* -- the end of a client that does not read -- */
    for (int i = 0; i < OUTPUTS; i++)
    {
        send_numbered_output(server, i);
    }
    start = now_seconds();
    CHECK(dap_server_end_client(server) == 0, "the client is ended");
    took = now_seconds() - start;
    printf("  the end of a client that does not read took %.3f s\n", took);
    CHECK(took < 6.0, "without waiting for it for ever");

    /* -- the next client has its own session -- */
    int next = connect_client(port);
    CHECK(next >= 0 && accept_client(server) == 0, "the next client is accepted");
    s_length = 0;
    client_reads(server, next, 100);
    CHECK(s_length == 0, "and is sent nothing before its own initialize");

    /* -- a client that is gone -- */
    close(next);
    for (int i = 0; i < 100 && server->is_running; i++)
    {
        send_numbered_output(server, i);
        (void)dap_server_run(server);
    }
    CHECK(!server->is_running, "a client that is gone is seen");

    close(client);
    dap_server_free(server);
    free(s_text);
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
