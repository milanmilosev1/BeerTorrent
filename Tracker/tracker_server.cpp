#include "tracker_server.h"
#include "client_connection.h"
#include <stdlib.h>
#include <string.h>

namespace
{
    const int POLL_TIMEOUT_MS = 200;        // how quickly TL notices stop and disconnect()
    const int MAX_ACCEPTS_PER_PASS = 64;    // then connected clients get their turn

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
    : listenSocket(INVALID_SOCKET), thread(NULL), stopEvent(NULL), requests(nullptr),
      connectionCount(0), requestCount(0)
{
}

TrackerServer::~TrackerServer()
{
    stop();
}

bool TrackerServer::start(uint16_t port)
{
    if (thread != NULL)
        return false;

    listenSocket = Net_Listen(port);
    if (listenSocket == INVALID_SOCKET)
        return false;

    // Non-blocking, so accept cannot block TL if a client gives up in the meantime
    u_long nonBlocking = 1;
    ioctlsocket(listenSocket, FIONBIO, &nonBlocking);

    connectionCount = 0;
    requestCount = 0;
    requests = new RingBuffer<TrackerRequest>(BT_REQUEST_BUFFER_INITIAL);
    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (stopEvent != NULL)
        thread = CreateThread(NULL, 0, tlThread, this, 0, NULL);
    if (thread == NULL)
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
    if (thread != NULL)
    {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        thread = NULL;
    }
    if (listenSocket != INVALID_SOCKET)
    {
        closesocket(listenSocket);
        listenSocket = INVALID_SOCKET;
    }

    // 2. requests that nobody took
    if (requests != nullptr)
    {
        requests->close();
        TrackerRequest left;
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
        for (ULONG i = list.count - 1; i >= 1; --i)
        {
            ClientConnection* client = list.clients[i];
            if (client->isDisconnected() ||
                (list.sockets[i].revents != 0 && !receiveFrom(client)))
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
                ClientConnection* client = new ClientConnection(s, remote);
                if (!list.add(s, client))
                    client->release();
            }
        }

        InterlockedExchange(&connectionCount, (LONG)list.count - 1);
    }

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

// ---------- stats ----------

uint32_t TrackerServer::getConnectionCount() const
{
    return (uint32_t)InterlockedCompareExchange(&connectionCount, 0, 0);
}

uint32_t TrackerServer::getRequestCount() const
{
    return (uint32_t)InterlockedCompareExchange(&requestCount, 0, 0);
}
