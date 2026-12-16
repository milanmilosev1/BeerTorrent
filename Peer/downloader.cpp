#include "downloader.h"
#include "piece_manager.h"
#include "piece_writer.h"
#include "torrent_info.h"
#include <stdlib.h>
#include <string.h>

namespace
{
    const DWORD CONNECT_TIMEOUT_MS  = 3000;
    const DWORD HANDSHAKE_TIMEOUT_MS = 10000;
    const DWORD PIECE_TIMEOUT_MS    = 30000;
    const DWORD IDLE_WAIT_MS        = 300;     // peer has nothing for us: wait for its HAVE
    const DWORD IDLE_LIMIT_MS       = 3000;    // ...but not forever, free the worker for other peers
    const DWORD REJECT_WAIT_MS      = 100;
    const DWORD RETRY_DELAY_MS      = 1000;

    bool samePeer(const PeerInfo& a, const PeerInfo& b)
    {
        return a.ip == b.ip && a.port == b.port;
    }
}

Downloader::Downloader()
    : torrent(nullptr), pieces(nullptr), writer(nullptr), candidates(nullptr), pool(nullptr),
      connections(nullptr), thread(NULL), stopEvent(NULL), activePeers(nullptr), activeCount(0),
      downloadedBytes(0), hashFailures(0)
{
    memset(peerId, 0, sizeof(peerId));
    InitializeCriticalSection(&activeCs);
}

Downloader::~Downloader()
{
    stop();
    DeleteCriticalSection(&activeCs);
}

bool Downloader::start(const TorrentInfo& t, PieceManager& pm, PieceWriter& w,
                       const uint8_t id[BT_PEER_ID_SIZE], int workers)
{
    if (thread != NULL || !t.isValid() || workers < 1)
        return false;

    torrent = &t;
    pieces = &pm;
    writer = &w;
    memcpy(peerId, id, BT_PEER_ID_SIZE);
    downloadedBytes = 0;
    hashFailures = 0;
    activeCount = 0;

    activePeers = (PeerInfo*)malloc(BT_MAX_KNOWN_PEERS * sizeof(PeerInfo));
    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    candidates = new SafeQueue<Candidate>();
    pool = new ThreadPool(workers);
    connections = new SocketList(workers);

    if (activePeers == nullptr || stopEvent == NULL)
    {
        stop();
        return false;
    }

    thread = CreateThread(NULL, 0, tdThread, this, 0, NULL);
    if (thread == NULL)
    {
        stop();
        return false;
    }
    return true;
}

bool Downloader::addCandidate(const PeerInfo& peer, bool keepTrying)
{
    if (candidates == nullptr || isStopping())
        return false;

    Candidate candidate;
    candidate.peer = peer;
    candidate.keepTrying = keepTrying;
    candidate.retry = false;
    candidate.connectFailures = 0;
    return candidates->enqueue(candidate);
}

void Downloader::stop()
{
    if (stopEvent != NULL)
        SetEvent(stopEvent);
    if (candidates != nullptr)
        candidates->close();

    // 1. TD
    if (thread != NULL)
    {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        thread = NULL;
    }

    // 2. wake workers blocked in recv, 3. wait for them
    if (connections != nullptr)
        connections->shutdownAll();
    if (pool != nullptr)
    {
        pool->shutdown();
        delete pool;
        pool = nullptr;
    }
    delete connections;
    connections = nullptr;
    delete candidates;              // frees candidates that were never taken
    candidates = nullptr;

    free(activePeers);
    activePeers = nullptr;
    activeCount = 0;
    if (stopEvent != NULL)
    {
        CloseHandle(stopEvent);
        stopEvent = NULL;
    }
}

bool Downloader::isStopping() const
{
    return stopEvent == NULL || WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0;
}

// ---------- list of active candidates ----------

bool Downloader::markActive(const PeerInfo& peer)
{
    EnterCriticalSection(&activeCs);
    bool ok = activeCount < BT_MAX_KNOWN_PEERS;
    for (int i = 0; i < activeCount && ok; ++i)
        if (samePeer(activePeers[i], peer))
            ok = false;
    if (ok)
        activePeers[activeCount++] = peer;
    LeaveCriticalSection(&activeCs);
    return ok;
}

void Downloader::unmarkActive(const PeerInfo& peer)
{
    EnterCriticalSection(&activeCs);
    for (int i = 0; i < activeCount; ++i)
    {
        if (samePeer(activePeers[i], peer))
        {
            activePeers[i] = activePeers[--activeCount];
            break;
        }
    }
    LeaveCriticalSection(&activeCs);
}

// ---------- TD thread ----------

DWORD WINAPI Downloader::tdThread(LPVOID param)
{
    static_cast<Downloader*>(param)->tdLoop();
    return 0;
}

void Downloader::tdLoop()
{
    while (!isStopping())
    {
        Candidate candidate;
        if (!candidates->dequeue(candidate, 500))
            continue;
        if (pieces->isComplete())
            continue;                       // nothing left to download
        if (!candidate.retry && !markActive(candidate.peer))
            continue;                       // already connected or waiting

        TaskArg* arg = (TaskArg*)malloc(sizeof(TaskArg));
        if (arg == nullptr)
        {
            unmarkActive(candidate.peer);
            continue;
        }
        arg->downloader = this;
        arg->candidate = candidate;
        if (!pool->submit(downloadTask, arg))
        {
            unmarkActive(candidate.peer);
            free(arg);
        }
    }
}

// ---------- download worker ----------

void Downloader::downloadTask(void* param)
{
    TaskArg* arg = static_cast<TaskArg*>(param);
    Downloader* d = arg->downloader;
    Candidate candidate = arg->candidate;
    free(arg);

    Result result = d->isStopping() ? RESULT_DONE : d->download(candidate.peer);

    bool retry = false;
    if (result == RESULT_RETRY)             // it was reachable, but the connection ended early
    {
        candidate.connectFailures = 0;
        retry = true;
    }
    else if (result == RESULT_UNREACHABLE)
    {
        ++candidate.connectFailures;
        retry = candidate.keepTrying || candidate.connectFailures < BT_MAX_CONNECT_FAILURES;
    }

    // Try this peer again a bit later. It stays active in the meantime, so the same
    // peer from a tracker list cannot take the place of one from the command line.
    candidate.retry = true;
    if (retry && !d->pieces->isComplete() &&
        WaitForSingleObject(d->stopEvent, RETRY_DELAY_MS) == WAIT_TIMEOUT &&
        d->candidates->enqueue(candidate))
        return;

    d->unmarkActive(candidate.peer);
}

Downloader::Result Downloader::download(const PeerInfo& peer)
{
    SOCKET s = Net_Connect(peer, CONNECT_TIMEOUT_MS);
    if (s == INVALID_SOCKET)
        return RESULT_UNREACHABLE;
    if (!connections->add(s))
    {
        closesocket(s);
        return RESULT_DONE;
    }

    uint32_t pieceCount = torrent->getPieceCount();
    uint32_t bitfieldSize = BT_BITFIELD_SIZE(pieceCount);
    uint8_t* peerBitfield = nullptr;        // what the other peer has
    bool registered = false;                // its bitfield is counted in availability
    bool requested = false;                 // a piece is U_TOKU because of us
    uint32_t index = 0;
    Result result = RESULT_RETRY;
    MsgHeader header;
    uint8_t* body = nullptr;

    // ---- HANDSHAKE ----
    {
        HandshakeMsg hello;
        memcpy(hello.infoHash, torrent->getInfoHash(), BT_HASH_SIZE);
        memcpy(hello.peerId, peerId, BT_PEER_ID_SIZE);
        if (!Net_SendMessage(s, MSG_HANDSHAKE, &hello, sizeof(hello)))
            goto done;
    }
    if (Net_WaitReadable(s, HANDSHAKE_TIMEOUT_MS) != 1 ||
        !Net_RecvMessage(s, header, &body, sizeof(HandshakeMsg)) ||
        header.type != MSG_HANDSHAKE || header.length != sizeof(HandshakeMsg) ||
        memcmp(((HandshakeMsg*)body)->infoHash, torrent->getInfoHash(), BT_HASH_SIZE) != 0)
        goto done;
    if (memcmp(((HandshakeMsg*)body)->peerId, peerId, BT_PEER_ID_SIZE) == 0)
    {
        result = RESULT_NEVER;                     // we connected to ourselves
        goto done;
    }
    free(body);
    body = nullptr;

    // ---- BITFIELD ----
    if (Net_WaitReadable(s, HANDSHAKE_TIMEOUT_MS) != 1 ||
        !Net_RecvMessage(s, header, &body, bitfieldSize) ||
        header.type != MSG_BITFIELD || header.length != bitfieldSize ||
        !pieces->addPeerBitfield(body, bitfieldSize))
        goto done;
    peerBitfield = body;                    // keep it, updated by HAVE messages
    body = nullptr;
    registered = true;

    // ---- pieces ----
    ULONGLONG idleSince;
    idleSince = 0;
    while (!isStopping() && !pieces->isComplete())
    {
        // Do not download faster than TW can write. The ring buffer can grow,
        // but without this a fast network and a slow disk would keep most of
        // the file in memory (and the piece would not be shared with other
        // peers until it is on disk anyway).
        if (writer->getPendingCount() >= BT_MAX_PENDING_WRITES)
        {
            WaitForSingleObject(stopEvent, 10);
            continue;
        }

        if (!pieces->pickRarest(peerBitfield, bitfieldSize, index))
        {
            // the peer has nothing we need right now: wait for its HAVE for a while
            ULONGLONG now = GetTickCount64();
            if (idleSince == 0)
                idleSince = now;
            else if (now - idleSince > IDLE_LIMIT_MS)
                break;                      // RESULT_RETRY: reconnect later, maybe it has more then

            int ready = Net_WaitReadable(s, IDLE_WAIT_MS);
            if (ready < 0)
                break;
            if (ready == 0)
                continue;
            if (!Net_RecvMessage(s, header, &body, 64))
                break;
            if (header.type == MSG_HAVE && header.length == sizeof(PeerHaveMsg))
            {
                uint32_t have = ntohl(((PeerHaveMsg*)body)->pieceIndex);
                if (have < pieceCount && !BT_BitfieldGet(peerBitfield, have))
                {
                    BT_BitfieldSet(peerBitfield, have);
                    pieces->addPeerPiece(have);
                }
            }
            free(body);
            body = nullptr;
            continue;
        }

        idleSince = 0;
        requested = true;
        uint32_t length = torrent->getPieceLength(index);

        RequestMsg request;
        request.pieceIndex = htonl(index);
        request.offset = 0;                 // whole piece
        request.length = htonl(length);
        if (!Net_SendMessage(s, MSG_REQUEST, &request, sizeof(request)))
            break;

        // wait for PIECE or REJECT; HAVE messages can come in between
        bool connectionOk = true;
        while (requested)
        {
            if (Net_WaitReadable(s, PIECE_TIMEOUT_MS) != 1 ||
                !Net_RecvMessage(s, header, &body, sizeof(PieceMsgHeader) + BT_MAX_PIECE_SIZE))
            {
                connectionOk = false;
                break;
            }

            if (header.type == MSG_HAVE && header.length == sizeof(PeerHaveMsg))
            {
                uint32_t have = ntohl(((PeerHaveMsg*)body)->pieceIndex);
                if (have < pieceCount && !BT_BitfieldGet(peerBitfield, have))
                {
                    BT_BitfieldSet(peerBitfield, have);
                    pieces->addPeerPiece(have);
                }
            }
            else if (header.type == MSG_REJECT && header.length == sizeof(RejectMsg) &&
                     ntohl(((RejectMsg*)body)->pieceIndex) == index)
            {
                pieces->markFailed(index);      // back to NEMA, maybe another peer has a slot
                requested = false;
                WaitForSingleObject(stopEvent, REJECT_WAIT_MS);
            }
            else if (header.type == MSG_PIECE && header.length == sizeof(PieceMsgHeader) + length)
            {
                PieceMsgHeader* piece = (PieceMsgHeader*)body;
                if (ntohl(piece->pieceIndex) != index || ntohl(piece->offset) != 0 ||
                    ntohl(piece->length) != length)
                {
                    connectionOk = false;
                    break;
                }

                // move the data to the start of the buffer and hand the buffer to TW
                uint8_t* data = body;
                memmove(data, body + sizeof(PieceMsgHeader), length);

                if (!torrent->verifyPiece(index, data, length))
                {
                    InterlockedIncrement(&hashFailures);
                    connectionOk = false;       // bad data: drop this peer
                    break;
                }
                if (writer->submit(index, data, length))
                {
                    body = nullptr;             // TW owns it now
                    InterlockedExchangeAdd64(&downloadedBytes, length);
                }
                else
                {
                    pieces->markFailed(index);
                }
                requested = false;
            }
            else
            {
                connectionOk = false;           // protocol error
                break;
            }

            free(body);
            body = nullptr;
        }

        if (!connectionOk)
            break;
    }

    if (pieces->isComplete())
        result = RESULT_DONE;

done:
    if (requested)
        pieces->markFailed(index);          // the piece we waited for goes back to NEMA
    if (registered)
        pieces->removePeerBitfield(peerBitfield, bitfieldSize);
    free(body);
    free(peerBitfield);
    connections->remove(s);
    closesocket(s);
    return result;
}

// ---------- stats ----------

uint64_t Downloader::getDownloadedBytes() const
{
    return (uint64_t)InterlockedCompareExchange64(&downloadedBytes, 0, 0);
}

uint32_t Downloader::getHashFailures() const
{
    return (uint32_t)InterlockedCompareExchange(&hashFailures, 0, 0);
}

int Downloader::getConnections() const
{
    return connections != nullptr ? connections->size() : 0;
}
