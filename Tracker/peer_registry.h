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
                      const PeerInfo& address, const uint8_t* bitfield, uint32_t bitfieldLength);

    // UNREGISTER. false: unknown peer
    bool unregisterPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE]);

    // HAVE (pieceIndex in host byte order). false: unknown peer or index out of range
    bool addPiece(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                  uint32_t pieceIndex);

    void clear();

    size_t getTorrentCount() const;
    size_t getPeerCount() const;        // in all torrents together

private:
    // all of these are called under lock
    TorrentEntry* findTorrent(const uint8_t* infoHash);
    PeerEntry* findPeer(const uint8_t* infoHash, const uint8_t* peerId);
    void removeSameAddress(TorrentEntry* torrent, const uint8_t* peerId, const PeerInfo& address);

    static void destroyPeer(PeerEntry* peer);
    static void destroyTorrent(TorrentEntry* torrent);      // with all its peers

    mutable CRITICAL_SECTION cs;
    HashMap<TorrentEntry*> torrents;
    size_t peerCount;
};
