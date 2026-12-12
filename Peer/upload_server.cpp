#include "upload_server.h"
#include "piece_manager.h"
#include "torrent_info.h"
#include "file_io.h"
#include <stdlib.h>
#include <string.h>

UploadServer::UploadServer()
    : torrent(nullptr), pieces(nullptr), filePath(nullptr), maxConnections(0),
      listenSocket(INVALID_SOCKET), thread(NULL), stopEvent(NULL), uploadSlots(NULL),
      pool(nullptr), connections(nullptr), uploaded(0), rejected(0), active(0)
{
    memset(peerId, 0, sizeof(peerId));
}

UploadServer::~UploadServer()
{
    stop();
}

bool UploadServer::start(const TorrentInfo& t, PieceManager& pm, const char* path,
                         const uint8_t id[BT_PEER_ID_SIZE], uint16_t port,
                         int maxConns, int slots)
{
    if (thread != NULL || !t.isValid() || path == nullptr || maxConns < 1 || slots < 1)
        return false;

    listenSocket = Net_Listen(port);
    if (listenSocket == INVALID_SOCKET)
        return false;

    size_t pathLength = strlen(path);
    filePath = (char*)malloc(pathLength + 1);
    if (filePath == nullptr)
    {
        stop();
        return false;
    }
    memcpy(filePath, path, pathLength + 1);

    torrent = &t;
    pieces = &pm;
    memcpy(peerId, id, BT_PEER_ID_SIZE);
    maxConnections = maxConns;
    uploaded = 0;
    rejected = 0;
    active = 0;

    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    uploadSlots = CreateSemaphore(NULL, slots, slots, NULL);
    pool = new ThreadPool(maxConns);
    connections = new SocketList(maxConns);

    thread = CreateThread(NULL, 0, listenThread, this, 0, NULL);
    if (stopEvent == NULL || uploadSlots == NULL || thread == NULL)
    {
        stop();
        return false;
    }
    return true;
}

void UploadServer::stop()
{
    if (stopEvent != NULL)
        SetEvent(stopEvent);

    // 1. listen thread sees the stop event within 200 ms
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

    // 2. wake workers blocked in recv/send, 3. wait for them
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

    if (uploadSlots != NULL)
    {
        CloseHandle(uploadSlots);
        uploadSlots = NULL;
    }
    if (stopEvent != NULL)
    {
        CloseHandle(stopEvent);
        stopEvent = NULL;
    }
    free(filePath);
    filePath = nullptr;
}

bool UploadServer::isStopping() const
{
    return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0;
}

// ---------- listen thread ----------

DWORD WINAPI UploadServer::listenThread(LPVOID param)
{
    static_cast<UploadServer*>(param)->listenLoop();
    return 0;
}

void UploadServer::listenLoop()
{
    while (!isStopping())
    {
        // wait with a timeout so the stop event is noticed
        int ready = Net_WaitReadable(listenSocket, 200);
        if (ready < 0)
            break;
        if (ready == 0)
            continue;

        SOCKET client = accept(listenSocket, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;

        if (InterlockedCompareExchange(&active, 0, 0) >= maxConnections)
        {
            closesocket(client);            // all upload workers are busy
            continue;
        }

        TaskArg* arg = (TaskArg*)malloc(sizeof(TaskArg));
        if (arg == nullptr)
        {
            closesocket(client);
            continue;
        }
        arg->server = this;
        arg->socket = client;

        InterlockedIncrement(&active);
        if (!pool->submit(uploadTask, arg))
        {
            InterlockedDecrement(&active);
            closesocket(client);
            free(arg);
        }
    }
}

// ---------- upload worker ----------

void UploadServer::uploadTask(void* param)
{
    TaskArg* arg = static_cast<TaskArg*>(param);
    UploadServer* server = arg->server;
    SOCKET s = arg->socket;
    free(arg);

    server->serve(s);
    InterlockedDecrement(&server->active);
}

void UploadServer::serve(SOCKET s)
{
    if (!connections->add(s))
    {
        closesocket(s);
        return;
    }
    Net_SetNoDelay(s);

    uint32_t bitfieldSize = BT_BITFIELD_SIZE(torrent->getPieceCount());
    uint8_t* sent = (uint8_t*)malloc(bitfieldSize);         // what the other side knows we have
    uint8_t* current = (uint8_t*)malloc(bitfieldSize);
    uint8_t* buffer = (uint8_t*)malloc(torrent->getPieceSize());
    HANDLE file = INVALID_HANDLE_VALUE;
    MsgHeader header;
    uint8_t* body = nullptr;

    if (sent == nullptr || current == nullptr || buffer == nullptr)
        goto done;

    // ---- HANDSHAKE: the other side speaks first ----
    if (Net_WaitReadable(s, 10000) != 1 || !Net_RecvMessage(s, header, &body, sizeof(HandshakeMsg)))
        goto done;
    if (header.type != MSG_HANDSHAKE || header.length != sizeof(HandshakeMsg) ||
        memcmp(((HandshakeMsg*)body)->infoHash, torrent->getInfoHash(), BT_HASH_SIZE) != 0)
        goto done;                          // other torrent: close the connection
    free(body);
    body = nullptr;

    {
        HandshakeMsg reply;
        memcpy(reply.infoHash, torrent->getInfoHash(), BT_HASH_SIZE);
        memcpy(reply.peerId, peerId, BT_PEER_ID_SIZE);
        if (!Net_SendMessage(s, MSG_HANDSHAKE, &reply, sizeof(reply)))
            goto done;
    }

    // ---- BITFIELD ----
    uint32_t sentHave;
    sentHave = pieces->getHaveCount();
    pieces->copyBitfield(sent, bitfieldSize);
    if (!Net_SendMessage(s, MSG_BITFIELD, sent, bitfieldSize))
        goto done;

    // the file exists: TW created it with its full size before we started
    file = CreateFileA(filePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        goto done;

    // ---- requests ----
    while (!isStopping())
    {
        int ready = Net_WaitReadable(s, 200);
        if (ready < 0)
            break;

        // tell the downloader about pieces we got in the meantime (peer HAVE)
        uint32_t haveNow = pieces->getHaveCount();
        if (haveNow != sentHave)
        {
            pieces->copyBitfield(current, bitfieldSize);
            bool ok = true;
            for (uint32_t i = 0; i < torrent->getPieceCount() && ok; ++i)
            {
                if (BT_BitfieldGet(current, i) && !BT_BitfieldGet(sent, i))
                {
                    PeerHaveMsg have;
                    have.pieceIndex = htonl(i);
                    ok = Net_SendMessage(s, MSG_HAVE, &have, sizeof(have));
                    BT_BitfieldSet(sent, i);
                }
            }
            if (!ok)
                break;
            sentHave = haveNow;
        }

        if (ready == 0)
            continue;

        if (!Net_RecvMessage(s, header, &body, 64))
            break;                          // closed, error or message too long

        bool ok = true;
        if (header.type == MSG_REQUEST && header.length == sizeof(RequestMsg))
            ok = handleRequest(s, file, body, header.length, buffer);
        // anything else from a downloader is ignored

        free(body);
        body = nullptr;
        if (!ok)
            break;
    }

done:
    free(body);
    free(sent);
    free(current);
    free(buffer);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    connections->remove(s);
    closesocket(s);
}

bool UploadServer::handleRequest(SOCKET s, HANDLE file, const uint8_t* body, uint32_t, uint8_t* buffer)
{
    const RequestMsg* request = (const RequestMsg*)body;
    uint32_t index = ntohl(request->pieceIndex);
    uint32_t offset = ntohl(request->offset);
    uint32_t length = ntohl(request->length);

    // malformed request: drop the connection
    if (index >= torrent->getPieceCount() || length == 0 || length > BT_MAX_PIECE_SIZE ||
        (uint64_t)offset + length > torrent->getPieceLength(index))
        return false;

    RejectMsg reject;
    reject.pieceIndex = htonl(index);

    if (!pieces->hasPiece(index))
    {
        InterlockedIncrement(&rejected);
        return Net_SendMessage(s, MSG_REJECT, &reject, sizeof(reject));
    }

    // limit how many pieces are sent at the same time
    if (WaitForSingleObject(uploadSlots, 0) != WAIT_OBJECT_0)
    {
        InterlockedIncrement(&rejected);
        return Net_SendMessage(s, MSG_REJECT, &reject, sizeof(reject));
    }

    bool ok = File_ReadAt(file, torrent->getPieceOffset(index) + offset, buffer, length);
    if (ok)
    {
        PieceMsgHeader piece;
        piece.pieceIndex = htonl(index);
        piece.offset = htonl(offset);
        piece.length = htonl(length);
        ok = Net_SendMessage(s, MSG_PIECE, &piece, sizeof(piece), buffer, length);
        if (ok)
            InterlockedIncrement(&uploaded);
    }

    ReleaseSemaphore(uploadSlots, 1, NULL);
    return ok;
}

uint32_t UploadServer::getUploadedPieces() const
{
    return (uint32_t)InterlockedCompareExchange(&uploaded, 0, 0);
}

uint32_t UploadServer::getRejected() const
{
    return (uint32_t)InterlockedCompareExchange(&rejected, 0, 0);
}

int UploadServer::getConnections() const
{
    return connections != nullptr ? connections->size() : 0;
}
