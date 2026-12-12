#pragma once
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

// =====================================================================
//  .torrent file format (binary, little-endian, version 1)
//
//  --- header ---
//      char[4]   magic            "BTOR"
//      uint32    version          BT_TORRENT_VERSION
//      uint16    trackerPort
//      uint16    trackerHostLen   1..BT_MAX_HOST_LEN
//      char[]    trackerHost      no '\0'
//  --- info (infoHash = SHA-1 of everything from here to end of file) ---
//      uint16    nameLen          1..BT_MAX_NAME_LEN
//      char[]    name             file name only, no path, no '\0'
//      uint64    fileSize         > 0
//      uint32    pieceSize        BT_MIN_PIECE_SIZE..BT_MAX_PIECE_SIZE
//      uint32    pieceCount       ceil(fileSize / pieceSize)
//      uint8[]   pieceHashes      pieceCount * BT_HASH_SIZE
//
//  The tracker address is outside the info part, so changing the tracker
//  does not change the infoHash (same as real BitTorrent).
// =====================================================================

#define BT_TORRENT_MAGIC        "BTOR"
#define BT_TORRENT_MAGIC_LEN    4
#define BT_TORRENT_VERSION      1

#define BT_DEFAULT_PIECE_SIZE   (256 * 1024)
#define BT_MIN_PIECE_SIZE       (16 * 1024)
#define BT_MAX_PIECE_COUNT      (1u << 22)          // 4M pieces -> 80 MB of hashes
#define BT_MAX_NAME_LEN         255
#define BT_MAX_HOST_LEN         255

class TorrentInfo
{
public:
    TorrentInfo();
    ~TorrentInfo();

    TorrentInfo(const TorrentInfo&) = delete;
    TorrentInfo& operator=(const TorrentInfo&) = delete;

    // Reads the whole file, hashes every piece and computes the infoHash.
    bool createFromFile(const char* filePath, const char* trackerHost, uint16_t trackerPort,
                        uint32_t pieceSize = BT_DEFAULT_PIECE_SIZE);

    bool save(const char* torrentPath) const;
    bool load(const char* torrentPath);
    void clear();

    bool isValid() const;

    const char*    getName() const;
    uint64_t       getFileSize() const;
    uint32_t       getPieceSize() const;
    uint32_t       getPieceCount() const;
    uint32_t       getPieceLength(uint32_t index) const;    // last piece can be shorter
    uint64_t       getPieceOffset(uint32_t index) const;    // offset of the piece in the file
    const uint8_t* getPieceHash(uint32_t index) const;      // nullptr if index is out of range
    const uint8_t* getInfoHash() const;
    const char*    getTrackerHost() const;
    uint16_t       getTrackerPort() const;

    // true if data has the right length and its SHA-1 matches the piece hash
    bool verifyPiece(uint32_t index, const void* data, size_t length) const;

    // description of the last error (for printing)
    const char* getLastError() const;

private:
    size_t infoOffset() const;
    size_t serializedSize() const;
    void serialize(uint8_t* out) const;
    bool computeInfoHash();
    bool fail(const char* message) const;

    char*    name;
    uint64_t fileSize;
    uint32_t pieceSize;
    uint32_t pieceCount;
    uint8_t* pieceHashes;
    uint8_t  infoHash[BT_HASH_SIZE];
    char*    trackerHost;
    uint16_t trackerPort;

    mutable const char* lastError;
};
