/**
 * @file dap_transport.h
 * @brief Transport layer definitions for the DAP library
 */

#ifndef ND100X_DAP_TRANSPORT_H
#define ND100X_DAP_TRANSPORT_H

#include <stddef.h>
#include <stdbool.h>
/* Pulls in the right socket headers for the platform (BSD sockets or Winsock2)
 * and defines dap_socket_t. Replaces the direct sys/socket.h + netinet + sys/un
 * + netdb includes that only existed on POSIX. */
#include "dap_net_compat.h"

/**
 * @brief Transport configuration
 */
typedef struct {
    enum {
        DAP_TRANSPORT_TCP,
        DAP_TRANSPORT_UNIX,
        DAP_TRANSPORT_PIPE,
        DAP_TRANSPORT_STDIO
    } type;
    union {
        struct {
            const char* host;
            int port;
        } tcp;
        struct {
            const char* path;
        } unix_socket;
        struct {
            const char* path;
        } pipe;
    } config;
} DAPTransportConfig;

/** Output events are left out while more than this many bytes wait for the client to read. */
#define DAP_QUEUE_OUTPUT_LIMIT (1024u * 1024u)
/** No request is read while more than this many bytes wait for the client to read. */
#define DAP_QUEUE_FULL (4u * 1024u * 1024u)

/** The messages to an accepted client and the thread that sends them (dap_transport.c). */
struct DAPWriter;

/**
 * @brief Transport instance
 */
typedef struct DAPTransport {
    DAPTransportConfig config;
    /* dap_socket_t, not int: a Winsock SOCKET is an unsigned pointer-sized
     * handle, and storing it in an int would both truncate it on x64 and break
     * every "fd < 0" error test in the transport. */
    dap_socket_t listen_fd;
    dap_socket_t client_fd;
    bool is_server;    
    bool debuglog;
    /* Server side: a message to the client is put in a queue, and a thread of its own sends it. A
     * client that does not read stops that thread only, never the thread that has the message to
     * send (it may hold the emulated CPU at that moment). The client side (dap_transport_connect)
     * sends on the calling thread, as before. */
    struct DAPWriter* writer;
} DAPTransport;

/**
 * @brief Create a new transport instance
 * 
 * @param config Transport configuration
 * @return DAPTransport* New transport instance, or NULL on error
 */
DAPTransport* dap_transport_create(const DAPTransportConfig* config);

/**
 * @brief Start the transport
 * 
 * @param transport Transport instance
 * @return int 0 on success, -1 on error
 */
int dap_transport_start(DAPTransport* transport);

/**
 * @brief Stop the transport
 * 
 * @param transport Transport instance
 * @return int 0 on success, -1 on error
 */
int dap_transport_stop(DAPTransport* transport);

/**
 * @brief Close the client socket of a server transport; the listening socket stays open
 *
 * @param transport Transport instance (server side, started)
 * @return int 0 on success (also when no client was connected), -1 when the transport
 *         is not listening
 */
int dap_transport_close_client(DAPTransport* transport);

/**
 * @brief Free the transport
 * 
 * @param transport Transport instance
 */
void dap_transport_free(DAPTransport* transport);

/**
 * @brief Send data through the transport
 *
 * To an accepted client the message is queued and this returns at once; the messages go out in the
 * order they were queued and none is left out. To a server the message is written here.
 * 
 * @param transport Transport instance
 * @param data Data to send
 * @return int 0 on success, -1 on error (also when an earlier message could not be sent: the client
 *         is gone)
 */
int dap_transport_send(DAPTransport* transport, const char* data);

/**
 * @brief Send a message that may be left out when the client does not keep up (an output event)
 *
 * It is left out, and counted, when more than DAP_QUEUE_OUTPUT_LIMIT bytes wait for the client.
 *
 * @param transport Transport instance
 * @param data Data to send
 * @return int 0 when it is queued or sent, 1 when it was left out, -1 on error
 */
int dap_transport_send_output(DAPTransport* transport, const char* data);

/**
 * @brief How many messages dap_transport_send_output has left out, once the client reads again
 *
 * @param transport Transport instance
 * @return The number since the last call that gave one; 0 when there are none, or while the queue
 *         is still more than half full (the caller then asks again later)
 */
unsigned long dap_transport_take_left_out(DAPTransport* transport);

/**
 * @brief Whether so much waits for the client that no further request is to be read
 *
 * @param transport Transport instance
 * @return true above DAP_QUEUE_FULL bytes
 */
bool dap_transport_is_full(DAPTransport* transport);

/**
 * @brief Whether a message could not be sent: the client is gone
 *
 * @param transport Transport instance
 * @return true once a send to the accepted client has failed
 */
bool dap_transport_has_failed(DAPTransport* transport);

/**
 * @brief Receive data from the transport
 * 
 * @param transport Transport instance
 * @param message Output parameter for the received message (caller must free)
 * @return int 0 on success, -1 on error
 */
int dap_transport_receive(DAPTransport* transport, char** message);

/**
 * @brief Accept a new connection on the transport
 * 
 * @param transport Transport instance
 * @return int 0 on success, -1 on error
 */
int dap_transport_accept(DAPTransport* transport);

/**
 * @brief Connect to a server (client-side function)
 * 
 * @param transport Transport instance
 * @return int 0 on success, -1 on failure
 */
int dap_transport_connect(DAPTransport* transport);


/**
 * @brief Check if the transport is connected
 * 
 * @param transport Transport instance
 * @return int 0 on success, -1 on failure
 */
int dap_transport_is_connected(DAPTransport* transport);
#endif /* ND100X_DAP_TRANSPORT_H */ 

