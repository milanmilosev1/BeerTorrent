#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"
#include "hashmap.h"

// One peer of a torrent (value in the peerId -> PeerEntry map)
struct PeerEntry
{
    PeerInfo address;           // where other peers connect to (network byte order)
    uint8_t* bitfield;          // malloc'ed, TorrentEntry::bitfieldLength bytes
    ULONGLONG lastAnnounce;     // GetTickCount64 of the last REGISTER or ANNOUNCE (for TCL)
    uint64_t registeredSeq;     // number of its last REGISTER, grows with every registration
    uint64_t knownSeq;          // it was already told about registrations up to this one
};

// One torrent (value in the infoHash -> TorrentEntry map)
struct TorrentEntry
{
    HashMap<PeerEntry*> peers;
    uint32_t bitfieldLength;    // set by the first peer, the same for all of them

    TorrentEntry() : peers(16), bitfieldLength(0) {}
};

// The tracker's records: which peers share which torrent and which pieces they have.
//
// All public methods are thread safe (one critical section for both levels of maps).
// Pointers to entries never leave this class, so an entry cannot be freed while
// another thread is using it.
//
// The maps store pointers and HashMap does not free them: entries are freed only
// by destroyPeer / destroyTorrent. A torrent exists while it has at least one peer.
//
// Time is passed in as a parameter (GetTickCount64), so expiry can be tested
// without waiting.
class PeerRegistry
{
public:
    PeerRegistry();
    ~PeerRegistry();

    PeerRegistry(const PeerRegistry&) = delete;
    PeerRegistry& operator=(const PeerRegistry&) = delete;

    // REGISTER. The bitfield is copied. A peer that is already registered gets the
    // new address and bitfield. An older peer with the same address is removed
    // (the process was restarted and has a new peerId).
    // false: bad address or bitfield length (it must match the rest of the torrent)
    bool registerPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                      const PeerInfo& address, const uint8_t* bitfield, uint32_t bitfieldLength,
                      ULONGLONG now);

    // UNREGISTER. false: unknown peer
    bool unregisterPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE]);

    // HAVE (pieceIndex in host byte order). false: unknown peer or index out of range
    bool addPiece(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                  uint32_t pieceIndex);

    // GET_PEERS, and the list in REGISTER_OK: the other peers of the torrent. If there
    // are more than BT_MAX_PEERS_IN_LIST, a random selection.
    // body: ready to send (PeerListHeader + entries, network byte order), the caller
    // frees it with free. An empty list is also a valid body.
    // false: unknown peer (or out of memory), body is nullptr
    bool getPeers(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                  uint8_t** body, uint32_t& bodyLength);

    // ANNOUNCE: the peer is alive. Same as getPeers, but only peers that registered
    // since the last list this peer got.
    bool announce(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                  ULONGLONG now, uint8_t** body, uint32_t& bodyLength);

    // TCL: removes peers that did not announce for longer than timeoutMs, returns how many
    uint32_t removeExpired(ULONGLONG now, DWORD timeoutMs);

    void clear();

    size_t getTorrentCount() const;
    size_t getPeerCount() const;        // in all torrents together

private:
    // all of these are called under lock
    TorrentEntry* findTorrent(const uint8_t* infoHash);
    PeerEntry* findPeer(const uint8_t* infoHash, const uint8_t* peerId);
    void removeSameAddress(TorrentEntry* torrent, const uint8_t* peerId, const PeerInfo& address);
    bool removePeer(const uint8_t* infoHash, const uint8_t* peerId);
    bool buildPeerList(TorrentEntry* torrent, PeerEntry* requester, bool onlyNew,
                       uint8_t** body, uint32_t& bodyLength);
    uint32_t nextRandom();

    static void destroyPeer(PeerEntry* peer);
    static void destroyTorrent(TorrentEntry* torrent);      // with all its peers

    mutable CRITICAL_SECTION cs;
    HashMap<TorrentEntry*> torrents;
    size_t peerCount;
    uint64_t lastSeq;           // registrations so far
    uint32_t randomState;
};

// A peer on the tracker's computer that registered over loopback is stored as
// 127.x.x.x, which is useless to peers on other computers. Before a list goes to
// such a peer, this replaces every loopback address (127.0.0.0/8) in a PEER_LIST
// body (PeerListHeader + entries, as getPeers / announce build it) with
// replacementIp: the tracker's address on that peer's connection, i.e. the same
// computer as seen from there. The ports and bitfields stay as they are.
// Does nothing if replacementIp is 0 or itself loopback, or past the end of a
// body that is too short.
void ReplaceLoopbackPeers(uint8_t* body, uint32_t bodyLength, uint32_t replacementIp);

// ip in network byte order
bool IsLoopbackIp(uint32_t ip);
