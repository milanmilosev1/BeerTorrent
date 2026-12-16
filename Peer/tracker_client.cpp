#include "tracker_client.h"
#include "downloader.h"
#include "piece_manager.h"
#include "torrent_info.h"
#include <stdlib.h>
#include <string.h>

namespace
{
    const DWORD CONNECT_TIMEOUT_MS     = 2000;
    const DWORD REPLY_TIMEOUT_MS       = 10000;
    const DWORD STOP_TIMEOUT_MS        = 2000;      // how long stop() may wait for the tracker
    const DWORD SOCKET_TIMEOUT_MS      = 5000;      // tracker stopped in the middle of a message
    const DWORD RECONNECT_DELAY_MS     = 2000;
    const DWORD GET_PEERS_INTERVAL_MS  = 30000;
    const DWORD FREE_WORKERS_INTERVAL_MS = 1000;    // GET_PEERS while we could download from more peers
    const DWORD WAIT_STEP_MS           = 200;       // how quickly TT notices stop()
}

TrackerClient::TrackerClient()
    : torrent(nullptr), pieces(nullptr), downloader(nullptr), haveQueue(nullptr),
      thread(NULL), stopEvent(NULL), randomState(1), registered(0)
{
    memset(&identity, 0, sizeof(identity));
    memset(&tracker, 0, sizeof(tracker));
    memset(&ownAddress, 0, sizeof(ownAddress));
}

TrackerClient::~TrackerClient()
{
    stop();
}

bool TrackerClient::start(const TorrentInfo& t, PieceManager& pm, Downloader& d,
                          SafeQueue<uint32_t>& haves, const uint8_t peerId[BT_PEER_ID_SIZE],
                          const PeerInfo& trackerAddress, uint16_t listenPort, uint32_t ownIp)
{
    if (thread != NULL || !t.isValid() || listenPort == 0)
        return false;

    torrent = &t;
    pieces = &pm;
    downloader = &d;
    haveQueue = &haves;
    memcpy(identity.infoHash, t.getInfoHash(), BT_HASH_SIZE);
    memcpy(identity.peerId, peerId, BT_PEER_ID_SIZE);
    tracker = trackerAddress;
    ownAddress.ip = ownIp;
    ownAddress.port = htons(listenPort);
    registered = 0;

    // different for every peer, also when they start at the same moment
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    randomState = (uint32_t)counter.QuadPart ^ (GetCurrentProcessId() * 2654435761u);
    if (randomState == 0)
        randomState = 1;

    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (stopEvent != NULL)
        thread = CreateThread(NULL, 0, threadMain, this, 0, NULL);
    if (thread == NULL)
    {
        stop();
        return false;
    }
    return true;
}

void TrackerClient::stop()
{
    if (stopEvent != NULL)
        SetEvent(stopEvent);
    if (thread != NULL)
    {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        thread = NULL;
    }
    if (stopEvent != NULL)
    {
        CloseHandle(stopEvent);
        stopEvent = NULL;
    }
}

bool TrackerClient::isStopping() const
{
    return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0;
}

bool TrackerClient::isRegistered() const
{
    return InterlockedCompareExchange(&registered, 0, 0) != 0;
}

// ---------- TT thread ----------

DWORD WINAPI TrackerClient::threadMain(LPVOID param)
{
    static_cast<TrackerClient*>(param)->run();
    return 0;
}

void TrackerClient::run()
{
    while (!isStopping())
    {
        SOCKET s = Net_Connect(tracker, CONNECT_TIMEOUT_MS);
        if (s != INVALID_SOCKET)
        {
            DWORD timeout = SOCKET_TIMEOUT_MS;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));

            if (registerPeer(s))
            {
                InterlockedExchange(&registered, 1);
                if (talk(s))
                    unregisterPeer(s);
                InterlockedExchange(&registered, 0);
            }
            closesocket(s);
        }
        WaitForSingleObject(stopEvent, RECONNECT_DELAY_MS);
    }
}

// Returns true when stop() was called, false when the connection is lost.
bool TrackerClient::talk(SOCKET s)
{
    ULONGLONG lastAnnounce = GetTickCount64();
    ULONGLONG lastGetPeers = lastAnnounce;

    while (!isStopping())
    {
        // Every reply was already read and the tracker sends nothing on its own,
        // so a readable socket means that it closed the connection.
        if (Net_WaitReadable(s, 0) != 0)
            return false;

        // A HAVE that could not be sent is not lost: the piece is in the bitfield
        // of the next REGISTER.
        uint32_t index;
        if (haveQueue->dequeue(index, WAIT_STEP_MS))
        {
            HaveMsg have;
            memcpy(have.infoHash, identity.infoHash, BT_HASH_SIZE);
            memcpy(have.peerId, identity.peerId, BT_PEER_ID_SIZE);
            have.pieceIndex = htonl(index);
            if (!Net_SendMessage(s, MSG_HAVE, &have, sizeof(have)))
                return false;
        }

        ULONGLONG now = GetTickCount64();
        if (now - lastAnnounce >= BT_ANNOUNCE_INTERVAL_MS)
        {
            lastAnnounce = now;
            if (!requestPeers(s, MSG_ANNOUNCE))
                return false;
        }
        if (!pieces->isComplete())
        {
            // Peers that registered after us are not in our first list. While download
            // workers are free, do not wait for the next ANNOUNCE to hear about them:
            // otherwise the peers that came first would download only from the seeder.
            DWORD interval = downloader->getConnections() < BT_DOWNLOAD_WORKERS
                                 ? FREE_WORKERS_INTERVAL_MS : GET_PEERS_INTERVAL_MS;
            if (now - lastGetPeers >= interval)
            {
                lastGetPeers = now;
                if (!requestPeers(s, MSG_GET_PEERS))
                    return false;
            }
        }
    }
    return true;
}

uint32_t TrackerClient::nextRandom()    // xorshift32, only TT
{
    randomState ^= randomState << 13;
    randomState ^= randomState >> 17;
    randomState ^= randomState << 5;
    return randomState;
}

// ---------- messages ----------

bool TrackerClient::registerPeer(SOCKET s)
{
    // TW marks a piece before it adds it to the queue, so everything that is in the
    // queue now is also in the bitfield we are about to copy.
    uint32_t index;
    while (haveQueue->tryDequeue(index)) {}

    uint32_t bitfieldSize = BT_BITFIELD_SIZE(torrent->getPieceCount());
    uint8_t* bitfield = (uint8_t*)malloc(bitfieldSize);
    if (bitfield == nullptr)
        return false;

    RegisterMsg message;
    memcpy(message.infoHash, identity.infoHash, BT_HASH_SIZE);
    memcpy(message.peerId, identity.peerId, BT_PEER_ID_SIZE);
    message.ip = ownAddress.ip;
    message.port = ownAddress.port;

    bool ok = pieces->copyBitfield(bitfield, bitfieldSize) &&
              Net_SendMessage(s, MSG_REGISTER, &message, sizeof(message), bitfield, bitfieldSize);
    free(bitfield);
    return ok && receivePeerList(s, MSG_REGISTER_OK);
}

bool TrackerClient::requestPeers(SOCKET s, uint8_t type)
{
    return Net_SendMessage(s, type, &identity, sizeof(identity)) &&
           receivePeerList(s, MSG_PEER_LIST);
}

bool TrackerClient::receivePeerList(SOCKET s, uint8_t expectedType)
{
    // wait in short steps; after stop() only a bit longer, so that UNREGISTER can be sent
    ULONGLONG deadline = GetTickCount64() + REPLY_TIMEOUT_MS;
    bool shortened = false;
    for (;;)
    {
        int ready = Net_WaitReadable(s, WAIT_STEP_MS);
        if (ready < 0)
            return false;
        if (ready > 0)
            break;

        if (!shortened && isStopping())
        {
            deadline = GetTickCount64() + STOP_TIMEOUT_MS;
            shortened = true;
        }
        if (GetTickCount64() >= deadline)
            return false;
    }

    uint32_t bitfieldSize = BT_BITFIELD_SIZE(torrent->getPieceCount());
    uint32_t entrySize = (uint32_t)sizeof(PeerInfo) + bitfieldSize;

    MsgHeader header;
    uint8_t* body = nullptr;
    if (!Net_RecvMessage(s, header, &body, (uint32_t)sizeof(PeerListHeader) + BT_MAX_PEERS_IN_LIST * entrySize))
        return false;

    bool ok = header.type == expectedType && header.length >= sizeof(PeerListHeader);
    if (ok)
    {
        const PeerListHeader* list = (const PeerListHeader*)body;
        uint32_t count = ntohs(list->count);
        ok = ntohl(list->bitfieldLength) == bitfieldSize &&
             header.length == sizeof(PeerListHeader) + (uint64_t)count * entrySize;

        // Shuffle: the tracker lists the peers in the same order for everyone, and there
        // are fewer download workers than peers, so all would connect to the same few.
        uint32_t order[BT_MAX_PEERS_IN_LIST] = {};  // count fits, the length was checked
        for (uint32_t i = 0; ok && i < count; ++i)
        {
            uint32_t j = nextRandom() % (i + 1);
            order[i] = order[j];
            order[j] = i;
        }

        // TD skips peers that are already connected or waiting. One that cannot be
        // reached may be dropped, GET_PEERS returns it again if it is still alive.
        for (uint32_t i = 0; ok && i < count; ++i)
            downloader->addCandidate(*(const PeerInfo*)(body + sizeof(PeerListHeader) + order[i] * entrySize), false);
    }
    free(body);
    return ok;
}

void TrackerClient::unregisterPeer(SOCKET s)
{
    if (!Net_SendMessage(s, MSG_UNREGISTER, &identity, sizeof(identity)))
        return;

    // There is no reply, but the tracker closes the connection only after it has
    // processed everything we sent.
    shutdown(s, SD_SEND);
    Net_WaitReadable(s, STOP_TIMEOUT_MS);
}
