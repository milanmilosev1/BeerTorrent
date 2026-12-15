#include "peer_registry.h"
#include "torrent_info.h"
#include <stdlib.h>
#include <string.h>

static_assert(HashMap<PeerEntry*>::MAX_KEY_LENGTH == BT_PEER_ID_SIZE, "peerId is the HashMap key");
static_assert(HashMap<TorrentEntry*>::MAX_KEY_LENGTH == BT_HASH_SIZE, "infoHash is the HashMap key");

PeerRegistry::PeerRegistry()
    : torrents(16), peerCount(0)
{
    InitializeCriticalSection(&cs);
}

PeerRegistry::~PeerRegistry()
{
    clear();
    DeleteCriticalSection(&cs);
}

// ---------- freeing entries ----------

void PeerRegistry::destroyPeer(PeerEntry* peer)
{
    free(peer->bitfield);
    delete peer;
}

void PeerRegistry::destroyTorrent(TorrentEntry* torrent)
{
    torrent->peers.for_each([](const uint8_t*, PeerEntry*& peer) { destroyPeer(peer); });
    delete torrent;
}

void PeerRegistry::clear()
{
    EnterCriticalSection(&cs);
    torrents.for_each([](const uint8_t*, TorrentEntry*& torrent) { destroyTorrent(torrent); });
    torrents.clear();
    peerCount = 0;
    LeaveCriticalSection(&cs);
}

// ---------- lookup ----------

TorrentEntry* PeerRegistry::findTorrent(const uint8_t* infoHash)
{
    TorrentEntry** found = torrents.find(infoHash);
    return found != nullptr ? *found : nullptr;
}

PeerEntry* PeerRegistry::findPeer(const uint8_t* infoHash, const uint8_t* peerId)
{
    TorrentEntry* torrent = findTorrent(infoHash);
    if (torrent == nullptr)
        return nullptr;
    PeerEntry** found = torrent->peers.find(peerId);
    return found != nullptr ? *found : nullptr;
}

// ---------- REGISTER ----------

// Removes another peer with the same address. There is at most one, because this
// is called on every registration. The torrent stays even if it has no peers left,
// the caller is about to add one.
void PeerRegistry::removeSameAddress(TorrentEntry* torrent, const uint8_t* peerId, const PeerInfo& address)
{
    uint8_t oldId[BT_PEER_ID_SIZE];
    PeerEntry* old = nullptr;

    // only find it here, the map must not change during for_each
    torrent->peers.for_each([&](const uint8_t* id, PeerEntry*& peer)
    {
        if (peer->address.ip == address.ip && peer->address.port == address.port &&
            memcmp(id, peerId, BT_PEER_ID_SIZE) != 0)
        {
            memcpy(oldId, id, BT_PEER_ID_SIZE);
            old = peer;
        }
    });

    if (old != nullptr)
    {
        torrent->peers.remove(oldId);
        destroyPeer(old);
        --peerCount;
    }
}

bool PeerRegistry::registerPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                                const PeerInfo& address, const uint8_t* bitfield, uint32_t bitfieldLength)
{
    if (address.ip == 0 || address.port == 0 || bitfield == nullptr ||
        bitfieldLength == 0 || bitfieldLength > BT_BITFIELD_SIZE(BT_MAX_PIECE_COUNT))
        return false;

    // allocated before anything is changed, so a failure leaves the registry as it was
    uint8_t* copy = (uint8_t*)malloc(bitfieldLength);
    if (copy == nullptr)
        return false;
    memcpy(copy, bitfield, bitfieldLength);

    EnterCriticalSection(&cs);

    TorrentEntry* torrent = findTorrent(infoHash);
    if (torrent != nullptr && torrent->bitfieldLength != bitfieldLength)
    {
        LeaveCriticalSection(&cs);
        free(copy);
        return false;
    }
    if (torrent == nullptr)
    {
        torrent = new TorrentEntry();
        torrent->bitfieldLength = bitfieldLength;
        torrents.put(infoHash, torrent);
    }

    removeSameAddress(torrent, peerId, address);

    PeerEntry** found = torrent->peers.find(peerId);
    if (found != nullptr)
    {
        free((*found)->bitfield);
        (*found)->address = address;
        (*found)->bitfield = copy;
    }
    else
    {
        PeerEntry* peer = new PeerEntry();
        peer->address = address;
        peer->bitfield = copy;
        torrent->peers.put(peerId, peer);
        ++peerCount;
    }

    LeaveCriticalSection(&cs);
    return true;
}

// ---------- UNREGISTER ----------

bool PeerRegistry::unregisterPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE])
{
    EnterCriticalSection(&cs);

    PeerEntry* peer = findPeer(infoHash, peerId);
    if (peer != nullptr)
    {
        TorrentEntry* torrent = findTorrent(infoHash);
        torrent->peers.remove(peerId);
        destroyPeer(peer);
        --peerCount;

        if (torrent->peers.empty())
        {
            torrents.remove(infoHash);
            destroyTorrent(torrent);
        }
    }

    LeaveCriticalSection(&cs);
    return peer != nullptr;
}

// ---------- HAVE ----------

bool PeerRegistry::addPiece(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                            uint32_t pieceIndex)
{
    EnterCriticalSection(&cs);

    // The tracker does not know the exact piece count, only the bitfield length,
    // so up to 7 unused bits of the last byte are accepted too.
    PeerEntry* peer = findPeer(infoHash, peerId);
    bool ok = peer != nullptr && pieceIndex / 8 < findTorrent(infoHash)->bitfieldLength;
    if (ok)
        BT_BitfieldSet(peer->bitfield, pieceIndex);

    LeaveCriticalSection(&cs);
    return ok;
}

// ---------- state ----------

size_t PeerRegistry::getTorrentCount() const
{
    EnterCriticalSection(&cs);
    size_t n = torrents.size();
    LeaveCriticalSection(&cs);
    return n;
}

size_t PeerRegistry::getPeerCount() const
{
    EnterCriticalSection(&cs);
    size_t n = peerCount;
    LeaveCriticalSection(&cs);
    return n;
}
