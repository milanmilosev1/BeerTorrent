#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

class TorrentInfo;

enum PieceState : uint8_t
{
    NEMA   = 0,     // nobody is downloading it
    U_TOKU = 1,     // a download worker took it
    IMA    = 2,     // verified and written to disk
};

// Keeps the state of every piece, how many peers have each piece
// (availability: known peers, from tracker lists and BITFIELD/HAVE messages)
// and picks the next piece to download (rarest first).
//
// All public methods are thread safe.
//
// Typical flow for a download worker:
//     uint32_t index;
//     if (pm.pickRarest(peerBitfield, bitfieldSize, index))     // NEMA -> U_TOKU
//     {
//         ... REQUEST, receive PIECE, verify hash ...
//         ok  -> hand it to TW; TW calls pm.markHave(index) after writing it
//         bad -> pm.markFailed(index)                            // U_TOKU -> NEMA
//     }
//
// markHave() should be called only after the piece is on disk, because upload
// workers read pieces from the file as soon as hasPiece() returns true.
class PieceManager
{
public:
    PieceManager();
    ~PieceManager();

    PieceManager(const PieceManager&) = delete;
    PieceManager& operator=(const PieceManager&) = delete;

    // all pieces NEMA, availability 0
    bool init(uint32_t pieceCount);

    // init + checks pieces that already exist in the file (seeder, or resuming leecher).
    // A missing file is not an error (nothing is marked). Pieces that verify become IMA.
    bool initFromFile(const TorrentInfo& torrent, const char* filePath);

    // ---------- availability (from other peers' bitfields) ----------

    // peer connected / sent its bitfield; false if the bitfield is malformed
    bool addPeerBitfield(const uint8_t* bitfield, size_t length);
    // peer disconnected; pass the same bitfield that was added
    bool removePeerBitfield(const uint8_t* bitfield, size_t length);
    // a known peer got one more piece (HAVE)
    bool addPeerPiece(uint32_t index);

    // ---------- selection ----------

    // Picks the NEMA piece with the lowest availability that the given peer has,
    // and marks it U_TOKU. Ties are broken randomly so that leechers spread out.
    // Returns false if this peer has nothing we need right now.
    bool pickRarest(const uint8_t* peerBitfield, size_t length, uint32_t& outIndex);

    // U_TOKU -> NEMA (hash mismatch, REJECT, peer disconnected...)
    bool markFailed(uint32_t index);

    // -> IMA (call after the piece is written to disk)
    bool markHave(uint32_t index);

    // ---------- queries ----------

    uint32_t   getPieceCount() const;
    uint32_t   getHaveCount() const;
    bool       isComplete() const;
    PieceState getState(uint32_t index) const;
    bool       hasPiece(uint32_t index) const;
    uint16_t   getAvailability(uint32_t index) const;

    // own bitfield, for BITFIELD and REGISTER
    size_t getBitfieldSize() const;
    bool   copyBitfield(uint8_t* out, size_t length) const;

    // signaled (manual reset) when every piece is IMA; wait on it with WaitForSingleObject
    HANDLE getCompleteEvent() const;

private:
    void clear();
    bool isValidBitfield(const uint8_t* bitfield, size_t length) const;
    void setHave(uint32_t index);
    uint32_t nextRandom();

    mutable CRITICAL_SECTION cs;
    HANDLE completeEvent;

    uint32_t  pieceCount;
    uint32_t  haveCount;
    uint8_t*  states;           // PieceState per piece
    uint16_t* availability;     // how many known peers have the piece (rarest first)
    uint8_t*  bitfield;         // own bitfield (bit = IMA)
    uint32_t  randomState;
};
