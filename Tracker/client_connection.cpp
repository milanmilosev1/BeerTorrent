#include "client_connection.h"
#include "torrent_info.h"
#include <stdlib.h>
#include <string.h>

ClientConnection::ClientConnection(SOCKET s, const PeerInfo& remote, const PeerInfo& local)
    : socket(s), remoteAddress(remote), localAddress(local), references(1), disconnected(0),
      headerReceived(0), body(nullptr), bodyReceived(0), lastReceive(GetTickCount64())
{
    memset(&header, 0, sizeof(header));
    InitializeCriticalSection(&sendCs);

    DWORD timeout = BT_TRACKER_SEND_TIMEOUT_MS;
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
    Net_SetNoDelay(socket);
}

ClientConnection::~ClientConnection()
{
    free(body);                 // message that was never completed
    closesocket(socket);
    DeleteCriticalSection(&sendCs);
}

void ClientConnection::addRef()
{
    InterlockedIncrement(&references);
}

void ClientConnection::release()
{
    if (InterlockedDecrement(&references) == 0)
        delete this;
}

// ---------- receiving ----------

// Checked before the body is allocated. Only messages that a peer sends to the
// tracker are allowed, and only REGISTER has a variable length.
bool ClientConnection::isValidLength(uint8_t type, uint32_t length)
{
    switch (type)
    {
    case MSG_REGISTER:
        return length > sizeof(RegisterMsg) &&
               length <= sizeof(RegisterMsg) + BT_BITFIELD_SIZE(BT_MAX_PIECE_COUNT);
    case MSG_ANNOUNCE:
    case MSG_GET_PEERS:
    case MSG_UNREGISTER:
        return length == sizeof(TrackerPeerMsg);
    case MSG_HAVE:
        return length == sizeof(HaveMsg);
    default:
        return false;
    }
}

ClientConnection::ReceiveResult ClientConnection::receive()
{
    bool readingHeader = headerReceived < sizeof(header);

    char* target;
    uint32_t missing;
    if (readingHeader)
    {
        target = (char*)&header + headerReceived;
        missing = (uint32_t)sizeof(header) - headerReceived;
    }
    else
    {
        target = (char*)body + bodyReceived;
        missing = header.length - bodyReceived;
    }

    int got = recv(socket, target, (int)missing, 0);
    if (got == SOCKET_ERROR || got == 0)
        return RECEIVE_CLOSED;
    lastReceive = GetTickCount64();

    if (!readingHeader)
    {
        bodyReceived += (uint32_t)got;
        return bodyReceived == header.length ? RECEIVE_MESSAGE : RECEIVE_PARTIAL;
    }

    headerReceived += (uint32_t)got;
    if (headerReceived == sizeof(header))
    {
        header.length = ntohl(header.length);
        if (!isValidLength(header.type, header.length))
            return RECEIVE_CLOSED;

        body = (uint8_t*)malloc(header.length);     // never 0, see isValidLength
        if (body == nullptr)
            return RECEIVE_CLOSED;
        bodyReceived = 0;
    }
    return RECEIVE_PARTIAL;
}

void ClientConnection::takeMessage(uint8_t& type, uint8_t** outBody, uint32_t& length)
{
    type = header.type;
    length = header.length;
    *outBody = body;

    body = nullptr;             // ready for the next message
    bodyReceived = 0;
    headerReceived = 0;
}

ULONGLONG ClientConnection::getLastReceiveTime() const
{
    return lastReceive;
}

// ---------- sending ----------

bool ClientConnection::send(uint8_t type, const void* data, uint32_t length)
{
    EnterCriticalSection(&sendCs);
    bool ok = Net_SendMessage(socket, type, data, length);
    if (!ok)
        disconnect();           // before another worker can send after half of a message
    LeaveCriticalSection(&sendCs);
    return ok;
}

void ClientConnection::disconnect()
{
    InterlockedExchange(&disconnected, 1);
    shutdown(socket, SD_BOTH);
}

bool ClientConnection::isDisconnected() const
{
    return InterlockedCompareExchange(&disconnected, 0, 0) != 0;
}

SOCKET ClientConnection::getSocket() const
{
    return socket;
}

const PeerInfo& ClientConnection::getRemoteAddress() const
{
    return remoteAddress;
}

const PeerInfo& ClientConnection::getLocalAddress() const
{
    return localAddress;
}
