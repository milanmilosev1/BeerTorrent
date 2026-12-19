#include "tracker_server.h"
#include "client_connection.h"
#include "peer_registry.h"
#include <stdlib.h>
#include <string.h>

namespace
{
    const int POLL_TIMEOUT_MS = 200;        // how quickly TL notices stop and disconnect()
    const int MAX_ACCEPTS_PER_PASS = 64;    // then connected clients get their turn
    const DWORD CLEANUP_INTERVAL_MS = 1000; // how often TCL looks for silent peers

    // Connections of TL. sockets[0] is the listening socket (clients[0] is not used),
    // sockets[i] belongs to clients[i]. WSAPoll needs the sockets in one array.
    class PollList
    {
    public:
        explicit PollList(SOCKET listenSocket)
            : sockets(nullptr), clients(nullptr), count(0), capacity(0)
        {
            add(listenSocket, nullptr);
        }

        ~PollList()
        {
            while (count > 1)
                remove(count - 1);
            free(sockets);
            free(clients);
        }

        PollList(const PollList&) = delete;
        PollList& operator=(const PollList&) = delete;

        // takes over TL's reference to the client; false: out of memory
        bool add(SOCKET s, ClientConnection* client)
        {
            if (count == capacity && !grow())
                return false;
            sockets[count].fd = s;
            sockets[count].events = POLLRDNORM;
            sockets[count].revents = 0;
            clients[count] = client;
            ++count;
            return true;
        }

        // the last one moves to the empty place
        void remove(ULONG i)
        {
            clients[i]->release();
            --count;
            sockets[i] = sockets[count];
            clients[i] = clients[count];
        }

        WSAPOLLFD*         sockets;
        ClientConnection** clients;
        ULONG              count;

    private:
        bool grow()
        {
            ULONG newCapacity = capacity == 0 ? 64 : capacity * 2;

            void* biggerSockets = realloc(sockets, newCapacity * sizeof(WSAPOLLFD));
            if (biggerSockets == nullptr)
                return false;
            sockets = (WSAPOLLFD*)biggerSockets;

            void* biggerClients = realloc(clients, newCapacity * sizeof(ClientConnection*));
            if (biggerClients == nullptr)
                return false;
            clients = (ClientConnection**)biggerClients;

            capacity = newCapacity;
            return true;
        }

        ULONG capacity;
    };

    void freeRequest(TrackerRequest& request)
    {
        free(request.body);
        request.connection->release();
    }
}

TrackerServer::TrackerServer()
    : registry(nullptr), listenSocket(INVALID_SOCKET), tl(NULL), toz(NULL), tcl(NULL),
      stopEvent(NULL), requests(nullptr), pool(nullptr), peerTimeoutMs(BT_PEER_TIMEOUT_MS),
      connectionCount(0), requestCount(0), errorCount(0)
{
}

TrackerServer::~TrackerServer()
{
    stop();
}

bool TrackerServer::start(PeerRegistry& peerRegistry, uint16_t port, int workers, DWORD timeoutMs)
{
    if (tl != NULL || workers < 1)
        return false;

    listenSocket = Net_Listen(port);
    if (listenSocket == INVALID_SOCKET)
        return false;

    // Non-blocking, so accept cannot block TL if a client gives up in the meantime
    u_long nonBlocking = 1;
    ioctlsocket(listenSocket, FIONBIO, &nonBlocking);

    registry = &peerRegistry;
    peerTimeoutMs = timeoutMs;
    connectionCount = 0;
    requestCount = 0;
    errorCount = 0;
    requests = new RingBuffer<TrackerRequest>(BT_REQUEST_BUFFER_INITIAL);
    pool = new ThreadPool(workers);
    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);

    // TL last, when there is someone to process its requests
    toz = CreateThread(NULL, 0, tozThread, this, 0, NULL);
    if (stopEvent != NULL)
        tcl = CreateThread(NULL, 0, tclThread, this, 0, NULL);
    if (toz != NULL && tcl != NULL)
        tl = CreateThread(NULL, 0, tlThread, this, 0, NULL);
    if (tl == NULL)
    {
        stop();
        return false;
    }
    return true;
}

void TrackerServer::stop()
{
    if (stopEvent != NULL)
        SetEvent(stopEvent);

    // 1. TL: no new connections or requests; it releases its connections
    if (tl != NULL)
    {
        WaitForSingleObject(tl, INFINITE);
        CloseHandle(tl);
        tl = NULL;
    }
    if (listenSocket != INVALID_SOCKET)
    {
        closesocket(listenSocket);
        listenSocket = INVALID_SOCKET;
    }

    // 2. TOZ: gives the pool what is left in the ring buffer, then exits
    if (requests != nullptr)
        requests->close();
    if (toz != NULL)
    {
        WaitForSingleObject(toz, INFINITE);
        CloseHandle(toz);
        toz = NULL;
    }

    // 3. workers process everything they got (peers that just sent UNREGISTER)
    if (pool != nullptr)
    {
        pool->shutdown();
        delete pool;
        pool = nullptr;
    }

    // 4. TCL: wakes up on the stop event
    if (tcl != NULL)
    {
        WaitForSingleObject(tcl, INFINITE);
        CloseHandle(tcl);
        tcl = NULL;
    }

    if (requests != nullptr)
    {
        TrackerRequest left;        // normally none, only if TOZ was never started
        while (requests->tryPop(left))
            freeRequest(left);
        delete requests;
        requests = nullptr;
    }

    if (stopEvent != NULL)
    {
        CloseHandle(stopEvent);
        stopEvent = NULL;
    }
}

bool TrackerServer::isStopping() const
{
    return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0;
}

// ---------- TL thread ----------

DWORD WINAPI TrackerServer::tlThread(LPVOID param)
{
    static_cast<TrackerServer*>(param)->tlLoop();
    return 0;
}

void TrackerServer::tlLoop()
{
    PollList list(listenSocket);
    if (list.count == 0)
        return;                             // out of memory

    while (!isStopping())
    {
        if (WSAPoll(list.sockets, list.count, POLL_TIMEOUT_MS) == SOCKET_ERROR)
        {
            WaitForSingleObject(stopEvent, POLL_TIMEOUT_MS);    // do not spin on an error
            continue;
        }

        // Connected clients, from the end: remove() then moves one that is already done.
        // A closed connection is also reported in revents, and receive() finds out.
        ULONGLONG now = GetTickCount64();
        for (ULONG i = list.count - 1; i >= 1; --i)
        {
            ClientConnection* client = list.clients[i];
            bool keep;
            if (client->isDisconnected())
                keep = false;
            else if (list.sockets[i].revents != 0)
                keep = receiveFrom(client);
            else                            // a live peer sends ANNOUNCE more often than this
                keep = now - client->getLastReceiveTime() <= peerTimeoutMs;

            if (!keep)
                list.remove(i);
        }

        // new clients
        if (list.sockets[0].revents != 0)
        {
            for (int n = 0; n < MAX_ACCEPTS_PER_PASS; ++n)
            {
                sockaddr_in address;
                int addressLength = sizeof(address);
                SOCKET s = accept(listenSocket, (sockaddr*)&address, &addressLength);
                if (s == INVALID_SOCKET)
                {
                    int error = WSAGetLastError();
                    if (error != WSAEWOULDBLOCK && error != WSAECONNRESET)
                        WaitForSingleObject(stopEvent, POLL_TIMEOUT_MS);
                    break;
                }
                if (list.count > BT_TRACKER_MAX_CONNECTIONS)    // count includes the listening socket
                {
                    closesocket(s);
                    continue;
                }

                // an accepted socket inherits the non-blocking mode, but replies use blocking send
                u_long blocking = 0;
                ioctlsocket(s, FIONBIO, &blocking);

                PeerInfo remote;
                remote.ip = address.sin_addr.s_addr;
                remote.port = address.sin_port;

                // our address as this client sees it: given out instead of loopback addresses
                PeerInfo local = {};
                sockaddr_in localAddress;
                int localLength = sizeof(localAddress);
                if (getsockname(s, (sockaddr*)&localAddress, &localLength) == 0 &&
                    localAddress.sin_family == AF_INET)
                {
                    local.ip = localAddress.sin_addr.s_addr;
                    local.port = localAddress.sin_port;
                }

                ClientConnection* client = new ClientConnection(s, remote, local);
                if (!list.add(s, client))
                    client->release();
            }
        }

        InterlockedExchange(&connectionCount, (LONG)list.count - 1);
    }

    // The requests already received are still processed (UNREGISTER), but nobody needs
    // the replies: a worker must not wait for a client that does not read.
    for (ULONG i = 1; i < list.count; ++i)
        list.clients[i]->disconnect();

    InterlockedExchange(&connectionCount, 0);
}

bool TrackerServer::receiveFrom(ClientConnection* client)
{
    ClientConnection::ReceiveResult result = client->receive();
    if (result != ClientConnection::RECEIVE_MESSAGE)
        return result == ClientConnection::RECEIVE_PARTIAL;

    TrackerRequest request;
    request.connection = client;
    client->takeMessage(request.type, &request.body, request.length);
    client->addRef();                       // for the request
    if (!requests->push(request))
    {
        freeRequest(request);
        return false;
    }
    InterlockedIncrement(&requestCount);
    return true;
}

// ---------- TOZ thread ----------

DWORD WINAPI TrackerServer::tozThread(LPVOID param)
{
    static_cast<TrackerServer*>(param)->tozLoop();
    return 0;
}

void TrackerServer::tozLoop()
{
    TrackerRequest request;
    while (requests->pop(request))          // false: closed and empty
    {
        TaskArg* arg = (TaskArg*)malloc(sizeof(TaskArg));
        if (arg != nullptr)
        {
            arg->server = this;
            arg->request = request;
            if (pool->submit(requestTask, arg))
                continue;                   // the worker owns it now
            free(arg);
        }

        // the client would wait for a reply that never comes
        InterlockedIncrement(&errorCount);
        request.connection->disconnect();
        freeRequest(request);
    }
}

// ---------- pool worker ----------

void TrackerServer::requestTask(void* param)
{
    TaskArg* arg = static_cast<TaskArg*>(param);
    TrackerServer* server = arg->server;
    TrackerRequest request = arg->request;
    free(arg);

    if (!server->handle(request))
    {
        // when stopping, TL disconnects the clients, so failed replies are expected
        if (!server->isStopping())
            InterlockedIncrement(&server->errorCount);
        request.connection->disconnect();
    }
    freeRequest(request);
}

// The length of the body was already checked by ClientConnection.
bool TrackerServer::handle(const TrackerRequest& request)
{
    switch (request.type)
    {
    case MSG_REGISTER:   return handleRegister(request);
    case MSG_ANNOUNCE:   return handleAnnounce(request);
    case MSG_GET_PEERS:  return handleGetPeers(request);
    case MSG_HAVE:       handleHave(request);       return true;
    case MSG_UNREGISTER: handleUnregister(request); return true;
    default:             return false;
    }
}

bool TrackerServer::handleRegister(const TrackerRequest& request)
{
    const RegisterMsg* message = (const RegisterMsg*)request.body;
    const uint8_t* bitfield = request.body + sizeof(RegisterMsg);
    uint32_t bitfieldLength = request.length - (uint32_t)sizeof(RegisterMsg);

    PeerInfo address;
    address.ip = message->ip;
    address.port = message->port;
    if (address.ip == 0)                    // the peer does not know its address: use the one we see
        address.ip = request.connection->getRemoteAddress().ip;

    if (!registry->registerPeer(message->infoHash, message->peerId, address,
                                bitfield, bitfieldLength, GetTickCount64()))
        return false;

    uint8_t* list;
    uint32_t length;
    if (!registry->getPeers(message->infoHash, message->peerId, &list, length))
        return false;
    return sendPeerList(request.connection, MSG_REGISTER_OK, list, length);
}

bool TrackerServer::handleAnnounce(const TrackerRequest& request)
{
    const AnnounceMsg* message = (const AnnounceMsg*)request.body;

    uint8_t* list;
    uint32_t length;
    if (!registry->announce(message->infoHash, message->peerId, GetTickCount64(), &list, length))
        return false;
    return sendPeerList(request.connection, MSG_PEER_LIST, list, length);
}

bool TrackerServer::handleGetPeers(const TrackerRequest& request)
{
    const GetPeersMsg* message = (const GetPeersMsg*)request.body;

    uint8_t* list;
    uint32_t length;
    if (!registry->getPeers(message->infoHash, message->peerId, &list, length))
        return false;
    return sendPeerList(request.connection, MSG_PEER_LIST, list, length);
}

// A peer on our computer that connected over loopback is registered as 127.0.0.1.
// That is right for other local peers, but a peer on another computer needs the
// address it reaches this computer at: our end of its connection.
bool TrackerServer::sendPeerList(ClientConnection* connection, uint8_t type, uint8_t* list, uint32_t length)
{
    if (!IsLoopbackIp(connection->getRemoteAddress().ip))
        ReplaceLoopbackPeers(list, length, connection->getLocalAddress().ip);
    bool sent = connection->send(type, list, length);
    free(list);
    return sent;
}

// HAVE and UNREGISTER have no reply, so for an unknown peer they are just ignored.
void TrackerServer::handleHave(const TrackerRequest& request)
{
    const HaveMsg* message = (const HaveMsg*)request.body;
    registry->addPiece(message->infoHash, message->peerId, ntohl(message->pieceIndex));
}

void TrackerServer::handleUnregister(const TrackerRequest& request)
{
    const UnregisterMsg* message = (const UnregisterMsg*)request.body;
    registry->unregisterPeer(message->infoHash, message->peerId);
}

// ---------- TCL thread ----------

DWORD WINAPI TrackerServer::tclThread(LPVOID param)
{
    static_cast<TrackerServer*>(param)->tclLoop();
    return 0;
}

void TrackerServer::tclLoop()
{
    while (WaitForSingleObject(stopEvent, CLEANUP_INTERVAL_MS) == WAIT_TIMEOUT)
        registry->removeExpired(GetTickCount64(), peerTimeoutMs);
}

// ---------- stats ----------

uint32_t TrackerServer::getConnectionCount() const
{
    return (uint32_t)InterlockedCompareExchange(&connectionCount, 0, 0);
}

uint32_t TrackerServer::getRequestCount() const
{
    return (uint32_t)InterlockedCompareExchange(&requestCount, 0, 0);
}

uint32_t TrackerServer::getErrorCount() const
{
    return (uint32_t)InterlockedCompareExchange(&errorCount, 0, 0);
}
