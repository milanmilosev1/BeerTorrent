#include "pch.h"
#include "torrent_info.h"
#include "sha1.h"
#include <windows.h>
#include <string.h>
#include <stdlib.h>

namespace
{
    const size_t HEADER_SIZE = BT_TORRENT_MAGIC_LEN + 4 + BT_HASH_SIZE;

    const uint64_t MAX_TORRENT_FILE_SIZE =
        HEADER_SIZE + 2 + BT_MAX_NAME_LEN + 16 + (uint64_t)BT_MAX_PIECE_COUNT * BT_HASH_SIZE;

    // ---------- little-endian writing ----------

    uint8_t* put16(uint8_t* p, uint16_t v)
    {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        return p + 2;
    }

    uint8_t* put32(uint8_t* p, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            p[i] = (uint8_t)(v >> (8 * i));
        return p + 4;
    }

    uint8_t* put64(uint8_t* p, uint64_t v)
    {
        for (int i = 0; i < 8; ++i)
            p[i] = (uint8_t)(v >> (8 * i));
        return p + 8;
    }

    uint8_t* putBytes(uint8_t* p, const void* data, size_t length)
    {
        memcpy(p, data, length);
        return p + length;
    }

    // ---------- little-endian reading with bounds checks ----------

    struct Reader
    {
        const uint8_t* p;
        size_t left;

        bool bytes(void* out, size_t length)
        {
            if (length > left)
                return false;
            memcpy(out, p, length);
            p += length;
            left -= length;
            return true;
        }

        bool u16(uint16_t& v)
        {
            uint8_t b[2];
            if (!bytes(b, 2))
                return false;
            v = (uint16_t)(b[0] | (b[1] << 8));
            return true;
        }

        bool u32(uint32_t& v)
        {
            uint8_t b[4];
            if (!bytes(b, 4))
                return false;
            v = 0;
            for (int i = 3; i >= 0; --i)
                v = (v << 8) | b[i];
            return true;
        }

        bool u64(uint64_t& v)
        {
            uint8_t b[8];
            if (!bytes(b, 8))
                return false;
            v = 0;
            for (int i = 7; i >= 0; --i)
                v = (v << 8) | b[i];
            return true;
        }
    };

    // ---------- file helpers ----------

    bool readExact(HANDLE file, void* buffer, size_t length)
    {
        uint8_t* p = static_cast<uint8_t*>(buffer);
        while (length > 0)
        {
            DWORD chunk = length > 0x10000000 ? 0x10000000 : (DWORD)length;
            DWORD read = 0;
            if (!ReadFile(file, p, chunk, &read, NULL) || read == 0)
                return false;
            p += read;
            length -= read;
        }
        return true;
    }

    bool writeExact(HANDLE file, const void* buffer, size_t length)
    {
        const uint8_t* p = static_cast<const uint8_t*>(buffer);
        while (length > 0)
        {
            DWORD chunk = length > 0x10000000 ? 0x10000000 : (DWORD)length;
            DWORD written = 0;
            if (!WriteFile(file, p, chunk, &written, NULL) || written == 0)
                return false;
            p += written;
            length -= written;
        }
        return true;
    }

    // ---------- validation ----------

    bool isValidName(const char* s, size_t length)
    {
        if (length == 0 || length > BT_MAX_NAME_LEN)
            return false;
        if ((length == 1 && s[0] == '.') || (length == 2 && s[0] == '.' && s[1] == '.'))
            return false;
        for (size_t i = 0; i < length; ++i)
        {
            unsigned char c = (unsigned char)s[i];
            if (c < 32 || strchr("\\/:*?\"<>|", c) != nullptr)
                return false;
        }
        return true;
    }

    const char* baseName(const char* path)
    {
        const char* name = path;
        for (const char* p = path; *p != '\0'; ++p)
            if (*p == '\\' || *p == '/')
                name = p + 1;
        return name;
    }
}

// ---------- construction ----------

TorrentInfo::TorrentInfo()
    : fileSize(0), pieceSize(0), pieceCount(0), pieceHash(nullptr), lastError("")
{
    memset(infoHash, 0, sizeof(infoHash));
    fileName[0] = '\0';
}

TorrentInfo::~TorrentInfo()
{
    clear();
}

void TorrentInfo::clear()
{
    free(pieceHash);
    pieceHash = nullptr;
    fileName[0] = '\0';
    fileSize = 0;
    pieceSize = 0;
    pieceCount = 0;
    memset(infoHash, 0, sizeof(infoHash));
}

bool TorrentInfo::fail(const char* message) const
{
    lastError = message;
    return false;
}

// ---------- create ----------

bool TorrentInfo::createFromFile(const char* filePath, uint32_t size)
{
    clear();

    if (filePath == nullptr)
        return fail("missing argument");
    if (size < BT_MIN_PIECE_SIZE || size > BT_MAX_PIECE_SIZE)
        return fail("piece size out of range");

    const char* name = baseName(filePath);
    size_t nameLength = strlen(name);
    if (!isValidName(name, nameLength))
        return fail("invalid file name");

    HANDLE file = CreateFileA(filePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return fail("cannot open file");

    LARGE_INTEGER fileLength;
    if (!GetFileSizeEx(file, &fileLength))
    {
        CloseHandle(file);
        return fail("cannot read file size");
    }
    if (fileLength.QuadPart <= 0)
    {
        CloseHandle(file);
        return fail("file is empty");
    }

    uint64_t total = (uint64_t)fileLength.QuadPart;
    uint64_t count = (total + size - 1) / size;
    if (count > BT_MAX_PIECE_COUNT)
    {
        CloseHandle(file);
        return fail("too many pieces, use a bigger piece size");
    }

    uint8_t (*hashes)[BT_HASH_SIZE] = (uint8_t (*)[BT_HASH_SIZE])malloc((size_t)count * BT_HASH_SIZE);
    uint8_t* buffer = (uint8_t*)malloc(size);
    if (hashes == nullptr || buffer == nullptr)
    {
        free(hashes);
        free(buffer);
        CloseHandle(file);
        return fail("out of memory");
    }

    bool ok = true;
    for (uint64_t i = 0; i < count && ok; ++i)
    {
        uint64_t remaining = total - i * size;
        size_t length = remaining < size ? (size_t)remaining : size;

        if (!readExact(file, buffer, length))
            ok = fail("error while reading file");
        else if (!Sha1::hash(buffer, length, hashes[i]))
            ok = fail("SHA-1 failed");
    }

    free(buffer);
    CloseHandle(file);

    if (!ok)
    {
        free(hashes);
        return false;
    }

    memcpy(fileName, name, nameLength);
    fileName[nameLength] = '\0';
    pieceHash = hashes;
    fileSize = total;
    pieceSize = size;
    pieceCount = (uint32_t)count;

    if (!computeInfoHash(infoHash))
    {
        clear();
        return fail("SHA-1 failed");
    }
    return true;
}

// ---------- serialization ----------

size_t TorrentInfo::infoSize() const
{
    return 2 + strlen(fileName) + 8 + 4 + 4 + (size_t)pieceCount * BT_HASH_SIZE;
}

void TorrentInfo::serializeInfo(uint8_t* out) const
{
    size_t nameLength = strlen(fileName);

    uint8_t* p = out;
    p = put16(p, (uint16_t)nameLength);
    p = putBytes(p, fileName, nameLength);
    p = put64(p, fileSize);
    p = put32(p, pieceSize);
    p = put32(p, pieceCount);
    putBytes(p, pieceHash, (size_t)pieceCount * BT_HASH_SIZE);
}

bool TorrentInfo::computeInfoHash(uint8_t out[BT_HASH_SIZE]) const
{
    size_t size = infoSize();
    uint8_t* buffer = (uint8_t*)malloc(size);
    if (buffer == nullptr)
        return false;

    serializeInfo(buffer);
    bool ok = Sha1::hash(buffer, size, out);
    free(buffer);
    return ok;
}

// ---------- save / load ----------

bool TorrentInfo::save(const char* torrentPath) const
{
    if (!isValid())
        return fail("torrent is empty");

    size_t size = HEADER_SIZE + infoSize();
    uint8_t* buffer = (uint8_t*)malloc(size);
    if (buffer == nullptr)
        return fail("out of memory");

    uint8_t* p = buffer;
    p = putBytes(p, BT_TORRENT_MAGIC, BT_TORRENT_MAGIC_LEN);
    p = put32(p, BT_TORRENT_VERSION);
    p = putBytes(p, infoHash, BT_HASH_SIZE);
    serializeInfo(p);

    HANDLE file = CreateFileA(torrentPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        free(buffer);
        return fail("cannot create torrent file");
    }

    bool ok = writeExact(file, buffer, size);
    CloseHandle(file);
    free(buffer);

    return ok ? true : fail("error while writing torrent file");
}

bool TorrentInfo::load(const char* torrentPath)
{
    clear();

    HANDLE file = CreateFileA(torrentPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return fail("cannot open torrent file");

    LARGE_INTEGER fileLength;
    if (!GetFileSizeEx(file, &fileLength))
    {
        CloseHandle(file);
        return fail("cannot read torrent file size");
    }
    if (fileLength.QuadPart <= 0 || (uint64_t)fileLength.QuadPart > MAX_TORRENT_FILE_SIZE)
    {
        CloseHandle(file);
        return fail("torrent file has invalid size");
    }

    size_t size = (size_t)fileLength.QuadPart;
    uint8_t* buffer = (uint8_t*)malloc(size);
    if (buffer == nullptr)
    {
        CloseHandle(file);
        return fail("out of memory");
    }

    bool readOk = readExact(file, buffer, size);
    CloseHandle(file);
    if (!readOk)
    {
        free(buffer);
        return fail("error while reading torrent file");
    }

    Reader r = { buffer, size };
    char magic[BT_TORRENT_MAGIC_LEN];
    uint32_t version = 0;
    uint8_t storedHash[BT_HASH_SIZE];
    uint16_t nameLength = 0;
    char name[BT_MAX_NAME_LEN];
    uint64_t total = 0;
    uint32_t psize = 0, count = 0;
    const char* error = nullptr;

    if (!r.bytes(magic, sizeof(magic)) || memcmp(magic, BT_TORRENT_MAGIC, BT_TORRENT_MAGIC_LEN) != 0)
        error = "not a BeerTorrent file";
    else if (!r.u32(version) || version != BT_TORRENT_VERSION)
        error = "unsupported torrent version";
    else if (!r.bytes(storedHash, BT_HASH_SIZE))
        error = "torrent file is truncated";
    else if (!r.u16(nameLength) || nameLength == 0 || nameLength > BT_MAX_NAME_LEN ||
             !r.bytes(name, nameLength) || !isValidName(name, nameLength))
        error = "invalid file name";
    else if (!r.u64(total) || total == 0)
        error = "invalid file size";
    else if (!r.u32(psize) || psize < BT_MIN_PIECE_SIZE || psize > BT_MAX_PIECE_SIZE)
        error = "invalid piece size";
    else if (!r.u32(count) || count == 0 || count > BT_MAX_PIECE_COUNT ||
             count != (total + psize - 1) / psize)
        error = "invalid piece count";
    else if (r.left != (size_t)count * BT_HASH_SIZE)
        error = "piece hashes have wrong length";

    if (error != nullptr)
    {
        free(buffer);
        return fail(error);
    }

    pieceHash = (uint8_t (*)[BT_HASH_SIZE])malloc((size_t)count * BT_HASH_SIZE);
    if (pieceHash == nullptr)
    {
        free(buffer);
        return fail("out of memory");
    }

    memcpy(pieceHash, r.p, (size_t)count * BT_HASH_SIZE);
    memcpy(fileName, name, nameLength);
    fileName[nameLength] = '\0';
    fileSize = total;
    pieceSize = psize;
    pieceCount = count;
    free(buffer);

    // the stored infoHash must match the info part, otherwise the file was changed
    if (!computeInfoHash(infoHash))
    {
        clear();
        return fail("SHA-1 failed");
    }
    if (!Sha1::equal(infoHash, storedHash))
    {
        clear();
        return fail("infoHash does not match, torrent file is corrupted");
    }
    return true;
}

// ---------- getters ----------

bool TorrentInfo::isValid() const
{
    return pieceHash != nullptr;
}

const char* TorrentInfo::getName() const
{
    return fileName;
}

uint64_t TorrentInfo::getFileSize() const
{
    return fileSize;
}

uint32_t TorrentInfo::getPieceSize() const
{
    return pieceSize;
}

uint32_t TorrentInfo::getPieceCount() const
{
    return pieceCount;
}

uint32_t TorrentInfo::getPieceLength(uint32_t index) const
{
    if (index >= pieceCount)
        return 0;
    if (index < pieceCount - 1)
        return pieceSize;
    return (uint32_t)(fileSize - (uint64_t)pieceSize * (pieceCount - 1));
}

uint64_t TorrentInfo::getPieceOffset(uint32_t index) const
{
    return (uint64_t)index * pieceSize;
}

const uint8_t* TorrentInfo::getPieceHash(uint32_t index) const
{
    if (index >= pieceCount)
        return nullptr;
    return pieceHash[index];
}

const uint8_t* TorrentInfo::getInfoHash() const
{
    return infoHash;
}

bool TorrentInfo::verifyPiece(uint32_t index, const void* data, size_t length) const
{
    const uint8_t* expected = getPieceHash(index);
    if (expected == nullptr || length != getPieceLength(index))
        return false;

    uint8_t actual[BT_HASH_SIZE];
    return Sha1::hash(data, length, actual) && Sha1::equal(actual, expected);
}

const char* TorrentInfo::getLastError() const
{
    return lastError;
}
