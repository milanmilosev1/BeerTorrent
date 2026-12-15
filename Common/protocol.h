#pragma once
#include <stdint.h>

// =====================================================================
//  BeerTorrent protokol
//
//  Svaka poruka (peer <-> tracker i peer <-> peer) ima isti oblik:
//      [MsgHeader][telo od header.length bajtova]
//
//  - Primalac uvek prvo procita zaglavlje (5 bajtova), pa zatim tacno
//    header.length bajtova tela. TCP je stream: poruka se ne sme citati
//    jednim recv, nego u petlji dok ne stigne ceo broj bajtova.
//  - Svi visebajtni brojevi idu preko mreze u NETWORK byte order-u
//    (htonl/htons pri slanju, ntohl/ntohs pri prijemu).
//  - Strukture su spakovane (pack 1), pa se mogu slati direktno
//    preko send/recv posle konverzije polja.
// =====================================================================

// ---------- konstante ----------

#define BT_HASH_SIZE            20                  // SHA-1
#define BT_PEER_ID_SIZE         20
#define BT_MAX_PIECE_SIZE       (1024 * 1024)       // gornja granica za duzinu u PIECE
#define BT_MAX_PEERS_IN_LIST    50                  // N: najvise peer-ova u jednoj listi

#define BT_DEFAULT_TRACKER_PORT 6000
#define BT_ANNOUNCE_INTERVAL_MS 10000               // na koliko peer salje ANNOUNCE
#define BT_PEER_TIMEOUT_MS      30000               // tracker brise peer-a koji se ovoliko ne javi

// ---------- tipovi poruka ----------

enum MessageType : uint8_t
{
    // peer -> tracker (i odgovori tracker-a)
    MSG_REGISTER    = 1,    // RegisterMsg + bitfield          -> MSG_REGISTER_OK
    MSG_REGISTER_OK = 2,    // tracker -> peer: lista peer-ova (PeerListHeader + ...)
    MSG_ANNOUNCE    = 3,    // AnnounceMsg (periodicno, "ziv sam") -> MSG_PEER_LIST (novi peer-ovi)
    MSG_GET_PEERS   = 4,    // GetPeersMsg                     -> MSG_PEER_LIST (najvise N)
    MSG_PEER_LIST   = 5,    // tracker -> peer: PeerListHeader + count * (PeerInfo + bitfield)
    MSG_UNREGISTER  = 6,    // UnregisterMsg (peer napusta torrent), bez odgovora

    // HAVE postoji u oba protokola, sa razlicitim telom:
    //   peer -> tracker: HaveMsg      (infoHash, peerId, indeks)
    //   peer -> peer:    PeerHaveMsg  (indeks)
    MSG_HAVE        = 7,

    // peer <-> peer
    MSG_HANDSHAKE   = 10,   // HandshakeMsg, prva poruka; zatvoriti konekciju ako se infoHash ne poklapa
    MSG_BITFIELD    = 11,   // telo: BT_BITFIELD_SIZE(pieceCount) bajtova
    MSG_REQUEST     = 12,   // RequestMsg (ceo deo ili blok dela)
    MSG_PIECE       = 13,   // PieceMsgHeader + length bajtova podataka
    MSG_REJECT      = 14,   // RejectMsg (nema deo ili nema slobodan upload slot)
};

#pragma pack(push, 1)

// ---------- zaglavlje ----------

struct MsgHeader
{
    uint8_t  type;          // MessageType
    uint32_t length;        // duzina tela poruke u bajtovima (network byte order)
};

// ---------- peer -> tracker ----------

struct RegisterMsg          // posle ide bitfield peer-a (ostatak tela)
{
    uint8_t  infoHash[BT_HASH_SIZE];
    uint8_t  peerId[BT_PEER_ID_SIZE];
    uint32_t ip;            // IPv4, network byte order (kao in_addr.s_addr)
    uint16_t port;          // port na kome peer prima konekcije drugih peer-ova
};

struct TrackerPeerMsg       // telo za ANNOUNCE, GET_PEERS i UNREGISTER
{
    uint8_t infoHash[BT_HASH_SIZE];
    uint8_t peerId[BT_PEER_ID_SIZE];
};

typedef TrackerPeerMsg AnnounceMsg;
typedef TrackerPeerMsg GetPeersMsg;
typedef TrackerPeerMsg UnregisterMsg;

struct HaveMsg              // peer -> tracker
{
    uint8_t  infoHash[BT_HASH_SIZE];
    uint8_t  peerId[BT_PEER_ID_SIZE];
    uint32_t pieceIndex;
};

// ---------- tracker -> peer (REGISTER_OK i PEER_LIST) ----------

struct PeerListHeader       // posle ide count * (PeerInfo + bitfieldLength bajtova bitfield-a)
{
    uint16_t count;             // <= BT_MAX_PEERS_IN_LIST
    uint32_t bitfieldLength;    // isti za sve peer-ove jednog torrenta
};

struct PeerInfo
{
    uint32_t ip;            // IPv4, network byte order
    uint16_t port;          // network byte order
};

// ---------- peer <-> peer ----------

struct HandshakeMsg
{
    uint8_t infoHash[BT_HASH_SIZE];
    uint8_t peerId[BT_PEER_ID_SIZE];
};

// MSG_BITFIELD: bit 7 (MSB) prvog bajta = deo 0. Visak bitova u poslednjem bajtu mora biti 0.

struct RequestMsg
{
    uint32_t pieceIndex;
    uint32_t offset;        // offset unutar dela (0 za ceo deo)
    uint32_t length;        // <= BT_MAX_PIECE_SIZE
};

struct PieceMsgHeader       // posle ide length bajtova podataka
{
    uint32_t pieceIndex;
    uint32_t offset;
    uint32_t length;
};

struct RejectMsg
{
    uint32_t pieceIndex;
};

struct PeerHaveMsg          // peer -> peer
{
    uint32_t pieceIndex;
};

#pragma pack(pop)

// ---------- provere velicina (da se pack ne pokvari slucajno) ----------

static_assert(sizeof(MsgHeader)      == 5,  "MsgHeader size");
static_assert(sizeof(RegisterMsg)    == 46, "RegisterMsg size");
static_assert(sizeof(TrackerPeerMsg) == 40, "TrackerPeerMsg size");
static_assert(sizeof(HaveMsg)        == 44, "HaveMsg size");
static_assert(sizeof(PeerListHeader) == 6,  "PeerListHeader size");
static_assert(sizeof(PeerInfo)       == 6,  "PeerInfo size");
static_assert(sizeof(HandshakeMsg)   == 40, "HandshakeMsg size");
static_assert(sizeof(RequestMsg)     == 12, "RequestMsg size");
static_assert(sizeof(PieceMsgHeader) == 12, "PieceMsgHeader size");
static_assert(sizeof(RejectMsg)      == 4,  "RejectMsg size");
static_assert(sizeof(PeerHaveMsg)    == 4,  "PeerHaveMsg size");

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
