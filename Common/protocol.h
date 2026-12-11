#pragma once
#include <stdint.h>

// =====================================================================
//  BeerTorrent protokol
//
//  Svaka poruka (peer <-> peer i peer <-> tracker) ima isti oblik:
//      [MessageHeader][payload od header.length bajtova]
//
//  - Svi visebajtni brojevi idu preko mreze u NETWORK byte order-u
//    (htonl/htons pri slanju, ntohl/ntohs pri prijemu).
//  - Strukture su spakovane (pack 1), pa se mogu slati direktno
//    preko send/recv posle konverzije polja.
//  - Jedan REQUEST trazi ceo deo (piece), ne blok unutar dela.
// =====================================================================

// ---------- konstante ----------

#define BT_HASH_SIZE            20                  // SHA-1
#define BT_PEER_ID_SIZE         20
#define BT_PROTOCOL_NAME        "BeerTorrent"
#define BT_PROTOCOL_NAME_LEN    11                  // bez '\0'

#define BT_MAX_PIECE_SIZE       (1024 * 1024)       // gornja granica za PIECE payload
#define BT_MAX_PEERS_IN_LIST    50                  // max peer-ova u jednom PEER_LIST odgovoru

#define BT_DEFAULT_TRACKER_PORT 6000

// ---------- tipovi poruka ----------

enum MessageType : uint8_t
{
    // peer <-> peer
    MSG_HANDSHAKE   = 1,    // HandshakeMsg (obe strane salju, prva poruka na konekciji)
    MSG_BITFIELD    = 2,    // payload: BT_BITFIELD_SIZE(pieceCount) bajtova
    MSG_REQUEST     = 3,    // RequestMsg
    MSG_PIECE       = 4,    // PieceMsgHeader + dataLength bajtova podataka
    MSG_REJECT      = 5,    // RejectMsg

    // peer <-> tracker
    MSG_ANNOUNCE    = 20,   // peer -> tracker: AnnounceMsg (prijava na torrent)
    MSG_PEER_LIST   = 21,   // tracker -> peer: PeerListMsgHeader + count * PeerAddress
    MSG_HAVE        = 22,   // peer -> tracker: HaveMsg (peer je skinuo i proverio deo)
    MSG_LEAVE       = 23,   // peer -> tracker: LeaveMsg (peer napusta torrent)
};

enum RejectReason : uint8_t
{
    REJECT_NOT_AVAILABLE = 1,   // nemam taj deo
    REJECT_NO_SLOTS      = 2,   // svi upload slotovi su zauzeti
    REJECT_BAD_REQUEST   = 3,   // neispravan indeks ili poruka
};

#pragma pack(push, 1)

// ---------- zaglavlje ----------

struct MessageHeader
{
    uint32_t length;        // broj bajtova payload-a POSLE zaglavlja
    uint8_t  type;          // MessageType
};

// ---------- peer <-> peer ----------

struct HandshakeMsg
{
    char    protocol[BT_PROTOCOL_NAME_LEN];     // "BeerTorrent", bez '\0'
    uint8_t infoHash[BT_HASH_SIZE];             // SHA-1 info dela .torrent fajla
    uint8_t peerId[BT_PEER_ID_SIZE];
};

// MSG_BITFIELD: payload je niz bajtova; bit 7 (MSB) prvog bajta = deo 0.
// Visak bitova u poslednjem bajtu mora biti 0.

struct RequestMsg
{
    uint32_t pieceIndex;
};

struct PieceMsgHeader
{
    uint32_t pieceIndex;
    uint32_t dataLength;    // <= BT_MAX_PIECE_SIZE, posle ide dataLength bajtova
};

struct RejectMsg
{
    uint32_t pieceIndex;
    uint8_t  reason;        // RejectReason
};

// ---------- peer <-> tracker ----------

struct PeerAddress
{
    uint32_t ip;            // IPv4, network byte order (kao in_addr.s_addr)
    uint16_t port;          // listen port peer-a, network byte order
};

struct AnnounceMsg
{
    uint8_t  infoHash[BT_HASH_SIZE];
    uint8_t  peerId[BT_PEER_ID_SIZE];
    uint16_t listenPort;    // port na kome peer prima konekcije drugih peer-ova
    uint8_t  isSeeder;      // 1 ako peer ima ceo fajl
};

struct PeerListMsgHeader
{
    uint16_t count;         // <= BT_MAX_PEERS_IN_LIST, posle ide count * PeerAddress
};

struct HaveMsg
{
    uint8_t  infoHash[BT_HASH_SIZE];
    uint8_t  peerId[BT_PEER_ID_SIZE];
    uint32_t pieceIndex;
};

struct LeaveMsg
{
    uint8_t infoHash[BT_HASH_SIZE];
    uint8_t peerId[BT_PEER_ID_SIZE];
};

#pragma pack(pop)

// ---------- provere velicina (da se pack ne pokvari slucajno) ----------

static_assert(sizeof(MessageHeader)     == 5,  "MessageHeader size");
static_assert(sizeof(HandshakeMsg)      == 51, "HandshakeMsg size");
static_assert(sizeof(RequestMsg)        == 4,  "RequestMsg size");
static_assert(sizeof(PieceMsgHeader)    == 8,  "PieceMsgHeader size");
static_assert(sizeof(RejectMsg)         == 5,  "RejectMsg size");
static_assert(sizeof(PeerAddress)       == 6,  "PeerAddress size");
static_assert(sizeof(AnnounceMsg)       == 43, "AnnounceMsg size");
static_assert(sizeof(PeerListMsgHeader) == 2,  "PeerListMsgHeader size");
static_assert(sizeof(HaveMsg)           == 44, "HaveMsg size");
static_assert(sizeof(LeaveMsg)          == 40, "LeaveMsg size");

// ---------- pomocne funkcije ----------

// broj bajtova bitfield-a za dati broj delova
inline uint32_t BT_BITFIELD_SIZE(uint32_t pieceCount)
{
    return (pieceCount + 7) / 8;
}

inline bool BT_BitfieldGet(const uint8_t* bitfield, uint32_t index)
{
    return (bitfield[index / 8] >> (7 - index % 8)) & 1;
}

inline void BT_BitfieldSet(uint8_t* bitfield, uint32_t index)
{
    bitfield[index / 8] |= (uint8_t)(1 << (7 - index % 8));
}
