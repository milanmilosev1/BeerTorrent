#include "peer_registry.h"
#include "torrent_info.h"
#include "net.h"
#include "list.h"
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")      // htons, htonl

static_assert(HashMap<PeerEntry*>::MAX_KEY_LENGTH == BT_PEER_ID_SIZE, "peerId is the HashMap key");
static_assert(HashMap<TorrentEntry*>::MAX_KEY_LENGTH == BT_HASH_SIZE, "infoHash is the HashMap key");

PeerRegistry::PeerRegistry()
    : torrents(16), peerCount(0), lastSeq(0), randomState((uint32_t)GetTickCount64() | 1)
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
                                const PeerInfo& address, const uint8_t* bitfield, uint32_t bitfieldLength,
                                ULONGLONG now)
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
    PeerEntry* peer;
    if (found != nullptr)
    {
        peer = *found;
        free(peer->bitfield);
    }
    else
    {
        peer = new PeerEntry();
        torrent->peers.put(peerId, peer);
        ++peerCount;
    }
    peer->address = address;
    peer->bitfield = copy;
    peer->lastAnnounce = now;
    peer->registeredSeq = ++lastSeq;    // also when updated: others hear about the new address
    peer->knownSeq = 0;                 // not told about anyone yet

    LeaveCriticalSection(&cs);
    return true;
}

// ---------- UNREGISTER and expired peers ----------

// Removes the peer, and the torrent if that was its last peer.
bool PeerRegistry::removePeer(const uint8_t* infoHash, const uint8_t* peerId)
{
    PeerEntry* peer = findPeer(infoHash, peerId);
    if (peer == nullptr)
        return false;

    TorrentEntry* torrent = findTorrent(infoHash);
    torrent->peers.remove(peerId);
    destroyPeer(peer);
    --peerCount;

    if (torrent->peers.empty())
    {
        torrents.remove(infoHash);
        destroyTorrent(torrent);
    }
    return true;
}

bool PeerRegistry::unregisterPeer(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE])
{
    EnterCriticalSection(&cs);
    bool removed = removePeer(infoHash, peerId);
    LeaveCriticalSection(&cs);
    return removed;
}

uint32_t PeerRegistry::removeExpired(ULONGLONG now, DWORD timeoutMs)
{
    struct ExpiredPeer
    {
        uint8_t infoHash[BT_HASH_SIZE];
        uint8_t peerId[BT_PEER_ID_SIZE];
    };
    List<ExpiredPeer> expired;
    uint32_t removed = 0;

    EnterCriticalSection(&cs);

    // first collect the keys, the maps must not change during for_each
    torrents.for_each([&](const uint8_t* infoHash, TorrentEntry*& torrent)
    {
        torrent->peers.for_each([&](const uint8_t* peerId, PeerEntry*& peer)
        {
            // a peer can announce after the caller read the time: then lastAnnounce > now
            if (now > peer->lastAnnounce && now - peer->lastAnnounce > timeoutMs)
            {
                ExpiredPeer key;
                memcpy(key.infoHash, infoHash, BT_HASH_SIZE);
                memcpy(key.peerId, peerId, BT_PEER_ID_SIZE);
                expired.push_back(key);
            }
        });
    });

    ExpiredPeer key;
    while (expired.pop_front(key))
        if (removePeer(key.infoHash, key.peerId))
            ++removed;

    LeaveCriticalSection(&cs);
    return removed;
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

// ---------- GET_PEERS and ANNOUNCE ----------

uint32_t PeerRegistry::nextRandom()     // xorshift32
{
    randomState ^= randomState << 13;
    randomState ^= randomState >> 17;
    randomState ^= randomState << 5;
    return randomState;
}

bool PeerRegistry::buildPeerList(TorrentEntry* torrent, PeerEntry* requester, bool onlyNew,
                                 uint8_t** body, uint32_t& bodyLength)
{
    // Reservoir sampling: one pass through the map, and every suitable peer has
    // the same chance to be selected when there are more than the list can hold.
    PeerEntry* selected[BT_MAX_PEERS_IN_LIST];
    uint32_t suitable = 0;
    torrent->peers.for_each([&](const uint8_t*, PeerEntry*& peer)
    {
        if (peer == requester || (onlyNew && peer->registeredSeq <= requester->knownSeq))
            return;

        uint32_t place = suitable < BT_MAX_PEERS_IN_LIST ? suitable : nextRandom() % (suitable + 1);
        if (place < BT_MAX_PEERS_IN_LIST)
            selected[place] = peer;
        ++suitable;
    });
    uint32_t count = suitable < BT_MAX_PEERS_IN_LIST ? suitable : BT_MAX_PEERS_IN_LIST;

    uint32_t length = (uint32_t)(sizeof(PeerListHeader) +
                                 count * (sizeof(PeerInfo) + (size_t)torrent->bitfieldLength));
    uint8_t* buffer = (uint8_t*)malloc(length);
    if (buffer == nullptr)
        return false;

    PeerListHeader header;
    header.count = htons((uint16_t)count);
    header.bitfieldLength = htonl(torrent->bitfieldLength);
    memcpy(buffer, &header, sizeof(header));

    uint8_t* p = buffer + sizeof(header);
    for (uint32_t i = 0; i < count; ++i)
    {
        memcpy(p, &selected[i]->address, sizeof(PeerInfo));     // already in network byte order
        p += sizeof(PeerInfo);
        memcpy(p, selected[i]->bitfield, torrent->bitfieldLength);
        p += torrent->bitfieldLength;
    }

    // Peers that did not fit are not repeated in the next ANNOUNCE; GET_PEERS finds them.
    requester->knownSeq = lastSeq;

    *body = buffer;
    bodyLength = length;
    return true;
}

bool PeerRegistry::getPeers(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                            uint8_t** body, uint32_t& bodyLength)
{
    *body = nullptr;
    bodyLength = 0;

    EnterCriticalSection(&cs);
    PeerEntry* peer = findPeer(infoHash, peerId);
    bool ok = peer != nullptr && buildPeerList(findTorrent(infoHash), peer, false, body, bodyLength);
    LeaveCriticalSection(&cs);
    return ok;
}

bool PeerRegistry::announce(const uint8_t infoHash[BT_HASH_SIZE], const uint8_t peerId[BT_PEER_ID_SIZE],
                            ULONGLONG now, uint8_t** body, uint32_t& bodyLength)
{
    *body = nullptr;
    bodyLength = 0;

    EnterCriticalSection(&cs);
    PeerEntry* peer = findPeer(infoHash, peerId);
    bool ok = false;
    if (peer != nullptr)
    {
        peer->lastAnnounce = now;
        ok = buildPeerList(findTorrent(infoHash), peer, true, body, bodyLength);
    }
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

// ---------- loopback addresses ----------

bool IsLoopbackIp(uint32_t ip)
{
    return (ntohl(ip) >> 24) == 127;
}

void ReplaceLoopbackPeers(uint8_t* body, uint32_t bodyLength, uint32_t replacementIp)
{
    if (body == nullptr || replacementIp == 0 || IsLoopbackIp(replacementIp) ||
        bodyLength < sizeof(PeerListHeader))
        return;

    PeerListHeader header;
    memcpy(&header, body, sizeof(header));
    uint32_t count = ntohs(header.count);
    uint64_t entryLength = sizeof(PeerInfo) + (uint64_t)ntohl(header.bitfieldLength);

    uint64_t offset = sizeof(PeerListHeader);
    for (uint32_t i = 0; i < count && offset + sizeof(PeerInfo) <= bodyLength; ++i)
    {
        PeerInfo info;
        memcpy(&info, body + offset, sizeof(info));     // entries are not aligned
        if (IsLoopbackIp(info.ip))
        {
            info.ip = replacementIp;
            memcpy(body + offset, &info, sizeof(info));
        }
        offset += entryLength;
    }
}
