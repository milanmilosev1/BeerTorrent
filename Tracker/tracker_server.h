#pragma once
#include "net.h"
#include "RingBuffer.h"
#include "ThreadPool.h"
#include <stdint.h>

class ClientConnection;
class PeerRegistry;

#define BT_TRACKER_MAX_CONNECTIONS  4096
#define BT_REQUEST_BUFFER_INITIAL   64      // initial capacity, the buffer grows when needed
#define BT_TRACKER_WORKERS          8       // threads that process requests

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
//   TOZ thread:  takes requests from the ring buffer -> thread pool
//   pool worker: updates PeerRegistry and sends the reply
//   TCL thread:  removes peers that stopped sending ANNOUNCE (crashed, lost network)
//
// Peers and connections expire separately, after the same time: TCL removes silent
// peers from PeerRegistry, TL closes connections on which nothing arrives. A peer
// that lost its connection therefore has some time to connect again.
//
// Two requests of the same client can be processed at the same time, in any order.
// A client must therefore wait for the reply (REGISTER_OK, PEER_LIST) before it
// sends a message that depends on it.
//
// There is no error message in the protocol: if a request cannot be answered
// (invalid REGISTER, unknown peer), the connection is closed. A peer that is
// unknown because the tracker was restarted then connects and registers again.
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
    bool start(PeerRegistry& registry, uint16_t port, int workers = BT_TRACKER_WORKERS,
               DWORD peerTimeoutMs = BT_PEER_TIMEOUT_MS);

    // stops accepting, processes the requests already received, closes all connections
    void stop();

    uint32_t getConnectionCount() const;
    uint32_t getRequestCount() const;       // messages received since start
    uint32_t getErrorCount() const;         // requests that could not be answered

private:
    struct TaskArg
    {
        TrackerServer* server;
        TrackerRequest request;
    };

    static DWORD WINAPI tlThread(LPVOID param);
    static DWORD WINAPI tozThread(LPVOID param);
    static DWORD WINAPI tclThread(LPVOID param);
    static void requestTask(void* arg);

    void tlLoop();
    bool receiveFrom(ClientConnection* client);     // false: drop the connection
    void tozLoop();
    void tclLoop();
    bool isStopping() const;

    // false: the request cannot be answered, close the connection
    bool handle(const TrackerRequest& request);
    bool handleRegister(const TrackerRequest& request);
    bool handleAnnounce(const TrackerRequest& request);
    bool handleGetPeers(const TrackerRequest& request);
    void handleHave(const TrackerRequest& request);
    void handleUnregister(const TrackerRequest& request);

    // sends a list from the registry and frees it; loopback addresses in it are
    // replaced first if the client is on another computer
    static bool sendPeerList(ClientConnection* connection, uint8_t type, uint8_t* list, uint32_t length);

    PeerRegistry* registry;
    SOCKET listenSocket;
    HANDLE tl;
    HANDLE toz;
    HANDLE tcl;
    HANDLE stopEvent;           // for TL and TCL; TOZ stops when the ring buffer is closed
    RingBuffer<TrackerRequest>* requests;
    ThreadPool* pool;
    DWORD peerTimeoutMs;

    mutable volatile LONG connectionCount;
    mutable volatile LONG requestCount;
    mutable volatile LONG errorCount;
};
