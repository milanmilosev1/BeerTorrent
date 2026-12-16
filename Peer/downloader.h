#pragma once
#include "net.h"
#include "ThreadPool.h"
#include "safe_queue.h"
#include "socket_list.h"
#include <stdint.h>

class TorrentInfo;
class PieceManager;
class PieceWriter;

#define BT_DOWNLOAD_WORKERS     8       // peers we download from at the same time
#define BT_MAX_KNOWN_PEERS      256     // candidates that are connected or waiting
#define BT_MAX_CONNECT_FAILURES 3       // in a row, then a candidate from the tracker is dropped

// Download side of a peer.
//
//   addCandidate():   TT (tracker lists) or the command line adds peers
//   TD thread:        takes candidates from the list and hands each new one
//                     to the download pool
//   download worker:  connect -> HANDSHAKE -> BITFIELD (availability)
//                     loop: pick rarest piece the peer has -> REQUEST
//                           PIECE: verify hash -> ring buffer to TW
//                           REJECT: piece back to NEMA, try again a bit later
//                           HAVE: the peer got a new piece
//                     when the connection ends early the candidate is retried
//
// A peer from the tracker that cannot be reached is dropped after a few attempts,
// so peers that left do not keep the workers busy. If it is still alive, it comes
// back with the next list. A peer from the command line is retried until the end,
// because nobody would add it again.
class Downloader
{
public:
    Downloader();
    ~Downloader();

    Downloader(const Downloader&) = delete;
    Downloader& operator=(const Downloader&) = delete;

    bool start(const TorrentInfo& torrent, PieceManager& pieces, PieceWriter& writer,
               const uint8_t peerId[BT_PEER_ID_SIZE], int workers = BT_DOWNLOAD_WORKERS);

    // adds a peer to the candidate list (thread safe); false if stopped
    // keepTrying: do not drop it when it cannot be reached
    bool addCandidate(const PeerInfo& peer, bool keepTrying = true);

    // disconnects everyone and waits for TD and all workers
    void stop();

    uint64_t getDownloadedBytes() const;
    uint32_t getHashFailures() const;
    int      getConnections() const;

private:
    struct Candidate
    {
        PeerInfo peer;
        bool     keepTrying;
        bool     retry;             // was already tried, it is still in activePeers
        int      connectFailures;   // in a row
    };

    struct TaskArg
    {
        Downloader* downloader;
        Candidate   candidate;
    };

    enum Result { RESULT_RETRY, RESULT_UNREACHABLE, RESULT_DONE, RESULT_NEVER };

    static DWORD WINAPI tdThread(LPVOID param);
    static void downloadTask(void* arg);
    void tdLoop();
    Result download(const PeerInfo& peer);
    bool markActive(const PeerInfo& peer);      // false if already connected / queued
    void unmarkActive(const PeerInfo& peer);
    bool isStopping() const;

    const TorrentInfo* torrent;
    PieceManager*      pieces;
    PieceWriter*       writer;
    uint8_t            peerId[BT_PEER_ID_SIZE];

    SafeQueue<Candidate>* candidates;   // list of new peers for TD
    ThreadPool*          pool;
    SocketList*          connections;
    HANDLE               thread;
    HANDLE               stopEvent;

    PeerInfo*        activePeers;       // candidates handed to the pool or waiting for a retry
    int              activeCount;
    CRITICAL_SECTION activeCs;

    mutable volatile LONGLONG downloadedBytes;
    mutable volatile LONG     hashFailures;
};
