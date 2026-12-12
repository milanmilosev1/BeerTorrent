#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

class TorrentInfo;

// NEMA / U_TOKU / IMA
enum PieceState : uint8_t
{
    PIECE_MISSING     = 0,      // NEMA:   nobody is downloading it
    PIECE_IN_PROGRESS = 1,      // U_TOKU: a download worker took it
    PIECE_HAVE        = 2,      // IMA:    verified and written to disk
};

// Keeps the state of every piece, how many connected peers have each piece
// (availability) and picks the next piece to download (rarest first).
//
// All public methods are thread safe.
//
// Typical flow for a download worker:
//     uint32_t index;
//     if (pm.pickRarest(peerBitfield, bitfieldSize, index))     // MISSING -> IN_PROGRESS
//     {
//         ... REQUEST, receive PIECE, verify hash ...
//         ok  -> hand it to TW; TW calls pm.markHave(index) after writing it
//         bad -> pm.markFailed(index)                            // IN_PROGRESS -> MISSING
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

    // all pieces MISSING, availability 0
    bool init(uint32_t pieceCount);

    // init + checks pieces that already exist in the file (seeder, or resuming leecher).
    // A missing file is not an error (nothing is marked). Pieces that verify become HAVE.
    bool initFromFile(const TorrentInfo& torrent, const char* filePath);

    // ---------- availability (from other peers' bitfields) ----------

    // peer connected / sent its bitfield; false if the bitfield is malformed
    bool addPeerBitfield(const uint8_t* bitfield, size_t length);
    // peer disconnected; pass the same bitfield that was added
    bool removePeerBitfield(const uint8_t* bitfield, size_t length);
    // a connected peer got one more piece (if the protocol ever sends that)
    bool addPeerPiece(uint32_t index);

    // ---------- selection ----------

    // Picks the MISSING piece with the lowest availability that the given peer has,
    // and marks it IN_PROGRESS. Ties are broken randomly so that leechers spread out.
    // Returns false if this peer has nothing we need right now.
    bool pickRarest(const uint8_t* peerBitfield, size_t length, uint32_t& outIndex);

    // IN_PROGRESS -> MISSING (hash mismatch, REJECT, peer disconnected...)
    bool markFailed(uint32_t index);

    // -> HAVE (call after the piece is written to disk)
    bool markHave(uint32_t index);

    // ---------- queries ----------

    uint32_t   getPieceCount() const;
    uint32_t   getHaveCount() const;
    bool       isComplete() const;
    PieceState getState(uint32_t index) const;
    bool       hasPiece(uint32_t index) const;
    uint32_t   getAvailability(uint32_t index) const;

    // own bitfield, for the BITFIELD message
    size_t getBitfieldSize() const;
    bool   copyBitfield(uint8_t* out, size_t length) const;

    // signaled (manual reset) when every piece is HAVE; wait on it with WaitForSingleObject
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
    uint32_t* availability;     // number of connected peers that have the piece
    uint8_t*  bitfield;         // own bitfield (bit = HAVE)
    uint32_t  randomState;
};
