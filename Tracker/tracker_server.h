#pragma once
#include "net.h"
#include "RingBuffer.h"
#include <stdint.h>

class ClientConnection;

#define BT_TRACKER_MAX_CONNECTIONS  4096
#define BT_REQUEST_BUFFER_INITIAL   64      // initial capacity, the buffer grows when needed

// Element of the ring buffer from TL to TOZ: one complete message.
// Whoever takes it out frees the body and releases the connection.
struct TrackerRequest
{
    ClientConnection* connection;       // holds one reference
    uint8_t           type;             // MessageType
    uint32_t          length;           // host byte order, already checked for this type
    uint8_t*          body;             // malloc'ed
};

// Network side of the tracker.
//
//   TL thread:  accepts peers and receives their messages (WSAPoll over all sockets)
//               -> every complete message goes to the ring buffer
//
// Only TL uses the list of connections. Another thread that wants to drop a client
// calls ClientConnection::disconnect(), and TL removes it from the list.
class TrackerServer
{
public:
    TrackerServer();
    ~TrackerServer();

    TrackerServer(const TrackerServer&) = delete;
    TrackerServer& operator=(const TrackerServer&) = delete;

    // false: the port is in use (or out of resources)
    bool start(uint16_t port);

    // stops accepting, waits for TL, closes all connections
    void stop();

    uint32_t getConnectionCount() const;
    uint32_t getRequestCount() const;       // messages received since start

private:
    static DWORD WINAPI tlThread(LPVOID param);
    void tlLoop();
    bool receiveFrom(ClientConnection* client);     // false: drop the connection
    bool isStopping() const;

    SOCKET listenSocket;
    HANDLE thread;              // TL
    HANDLE stopEvent;
    RingBuffer<TrackerRequest>* requests;

    mutable volatile LONG connectionCount;
    mutable volatile LONG requestCount;
};
