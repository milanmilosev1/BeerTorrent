#pragma once
#include "net.h"
#include "safe_queue.h"
#include <stdint.h>

class TorrentInfo;
class PieceManager;
class Downloader;

// TT: a single thread that talks to the tracker over one connection.
//
//   connect -> REGISTER (with our bitfield) -> list of peers
//   then:  HAVE for every piece TW wrote (from the HAVE queue)
//          ANNOUNCE every BT_ANNOUNCE_INTERVAL_MS -> new peers
//          GET_PEERS from time to time, while the download is not complete
//          (often while some download workers are free)
//   stop:  UNREGISTER
//
// Peers from the lists become candidates of the Downloader. Their bitfields are not
// added to the availability in PieceManager: the Downloader does that when it
// connects to the peer, so the same peer would be counted twice.
//
// If the connection is lost (or the tracker is not running yet), TT connects and
// registers again. The download does not depend on it, peers that are already
// connected keep exchanging pieces.
//
// The tracker can process two requests of one peer in any order, so TT always
// waits for the reply before it sends the next message.
//
// Shutdown order: stop() before Downloader::stop(), because TT adds candidates.
class TrackerClient
{
public:
    TrackerClient();
    ~TrackerClient();

    TrackerClient(const TrackerClient&) = delete;
    TrackerClient& operator=(const TrackerClient&) = delete;

    // listenPort: where UploadServer accepts other peers (host byte order)
    // ownIp: address for other peers (network byte order), 0 = the one the tracker sees
    // The Downloader of a seeder does not have to be started, it then ignores the peers.
    bool start(const TorrentInfo& torrent, PieceManager& pieces, Downloader& downloader,
               SafeQueue<uint32_t>& haveQueue, const uint8_t peerId[BT_PEER_ID_SIZE],
               const PeerInfo& tracker, uint16_t listenPort, uint32_t ownIp = 0);

    // sends UNREGISTER (if connected) and waits for the thread
    void stop();

    bool isRegistered() const;

private:
    static DWORD WINAPI threadMain(LPVOID param);
    void run();
    bool isStopping() const;

    // all of these return false if the connection is not usable any more
    bool registerPeer(SOCKET s);
    bool talk(SOCKET s);                                        // until stop() or an error
    bool requestPeers(SOCKET s, uint8_t type);                  // ANNOUNCE or GET_PEERS
    bool receivePeerList(SOCKET s, uint8_t expectedType);
    void unregisterPeer(SOCKET s);
    uint32_t nextRandom();

    const TorrentInfo*   torrent;
    PieceManager*        pieces;
    Downloader*          downloader;
    SafeQueue<uint32_t>* haveQueue;
    TrackerPeerMsg       identity;      // infoHash + peerId, the same for every message
    PeerInfo             tracker;
    PeerInfo             ownAddress;

    HANDLE thread;
    HANDLE stopEvent;
    uint32_t randomState;
    mutable volatile LONG registered;
};
