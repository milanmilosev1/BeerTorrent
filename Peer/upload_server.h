#pragma once
#include "net.h"
#include "ThreadPool.h"
#include "socket_list.h"
#include <stdint.h>

class TorrentInfo;
class PieceManager;

#define BT_MAX_UPLOAD_CONNECTIONS   32      // upload workers (one per connected downloader)
#define BT_UPLOAD_SLOTS             4       // pieces sent at the same time (semaphore)

// Upload side of a peer.
//
//   listen thread:  accept -> hands the connection to the upload pool
//   upload worker:  HANDSHAKE (infoHash must match) -> HANDSHAKE + BITFIELD
//                   REQUEST -> PIECE, or REJECT if we do not have the piece
//                   or no upload slot is free
//                   while idle: HAVE for every piece TW wrote since the BITFIELD
class UploadServer
{
public:
    UploadServer();
    ~UploadServer();

    UploadServer(const UploadServer&) = delete;
    UploadServer& operator=(const UploadServer&) = delete;

    bool start(const TorrentInfo& torrent, PieceManager& pieces, const char* filePath,
               const uint8_t peerId[BT_PEER_ID_SIZE], uint16_t port,
               int maxConnections = BT_MAX_UPLOAD_CONNECTIONS, int uploadSlots = BT_UPLOAD_SLOTS);

    // stops accepting, disconnects everyone and waits for all threads
    void stop();

    uint32_t getUploadedPieces() const;
    uint32_t getRejected() const;
    int      getConnections() const;

private:
    struct TaskArg
    {
        UploadServer* server;
        SOCKET        socket;
    };

    static DWORD WINAPI listenThread(LPVOID param);
    static void uploadTask(void* arg);
    void listenLoop();
    void serve(SOCKET s);
    bool handleRequest(SOCKET s, HANDLE file, const uint8_t* body, uint32_t length, uint8_t* buffer);
    bool isStopping() const;

    const TorrentInfo* torrent;
    PieceManager*      pieces;
    char*              filePath;
    uint8_t            peerId[BT_PEER_ID_SIZE];
    int                maxConnections;

    SOCKET      listenSocket;
    HANDLE      thread;
    HANDLE      stopEvent;
    HANDLE      uploadSlots;        // semaphore: free upload slots
    ThreadPool* pool;
    SocketList* connections;

    mutable volatile LONG uploaded;
    mutable volatile LONG rejected;
    mutable volatile LONG active;
};
