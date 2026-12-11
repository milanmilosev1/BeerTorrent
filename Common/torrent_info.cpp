#include "pch.h"
#include "torrent_info.h"
#include "sha1.h"
#include <windows.h>
#include <cstring>
#include <new>

namespace
{
    const uint64_t MAX_TORRENT_FILE_SIZE =
        64 + BT_MAX_HOST_LEN + BT_MAX_NAME_LEN + (uint64_t)BT_MAX_PIECE_COUNT * BT_HASH_SIZE;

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

    bool isValidHost(const char* s, size_t length)
    {
        if (length == 0 || length > BT_MAX_HOST_LEN)
            return false;
        for (size_t i = 0; i < length; ++i)
        {
            unsigned char c = (unsigned char)s[i];
            if (c <= 32 || c >= 127)
                return false;
        }
        return true;
    }

    char* copyString(const char* s, size_t length)
    {
        char* copy = new (std::nothrow) char[length + 1];
        if (copy != nullptr)
        {
            memcpy(copy, s, length);
            copy[length] = '\0';
        }
        return copy;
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
    : name(nullptr), fileSize(0), pieceSize(0), pieceCount(0), pieceHashes(nullptr),
      trackerHost(nullptr), trackerPort(0), lastError("")
{
    memset(infoHash, 0, sizeof(infoHash));
}

TorrentInfo::~TorrentInfo()
{
    clear();
}

void TorrentInfo::clear()
{
    delete[] name;
    delete[] pieceHashes;
    delete[] trackerHost;
    name = nullptr;
    pieceHashes = nullptr;
    trackerHost = nullptr;
    fileSize = 0;
    pieceSize = 0;
    pieceCount = 0;
    trackerPort = 0;
    memset(infoHash, 0, sizeof(infoHash));
}

bool TorrentInfo::fail(const char* message) const
{
    lastError = message;
    return false;
}

// ---------- create ----------

bool TorrentInfo::createFromFile(const char* filePath, const char* host, uint16_t port, uint32_t size)
{
    clear();

    if (filePath == nullptr || host == nullptr)
        return fail("missing argument");
    if (!isValidHost(host, strlen(host)))
        return fail("invalid tracker host");
    if (port == 0)
        return fail("invalid tracker port");
    if (size < BT_MIN_PIECE_SIZE || size > BT_MAX_PIECE_SIZE)
        return fail("piece size out of range");

    const char* fileName = baseName(filePath);
    size_t nameLength = strlen(fileName);
    if (!isValidName(fileName, nameLength))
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

    uint8_t* hashes = new (std::nothrow) uint8_t[(size_t)count * BT_HASH_SIZE];
    uint8_t* buffer = new (std::nothrow) uint8_t[size];
    if (hashes == nullptr || buffer == nullptr)
    {
        delete[] hashes;
        delete[] buffer;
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
        else if (!Sha1::hash(buffer, length, hashes + i * BT_HASH_SIZE))
            ok = fail("SHA-1 failed");
    }

    delete[] buffer;
    CloseHandle(file);

    if (!ok)
    {
        delete[] hashes;
        return false;
    }

    name = copyString(fileName, nameLength);
    trackerHost = copyString(host, strlen(host));
    pieceHashes = hashes;
    fileSize = total;
    pieceSize = size;
    pieceCount = (uint32_t)count;
    trackerPort = port;

    if (name == nullptr || trackerHost == nullptr)
    {
        clear();
        return fail("out of memory");
    }
    if (!computeInfoHash())
    {
        clear();
        return false;
    }
    return true;
}

// ---------- serialization ----------

size_t TorrentInfo::infoOffset() const
{
    return BT_TORRENT_MAGIC_LEN + 4 + 2 + 2 + strlen(trackerHost);
}

size_t TorrentInfo::serializedSize() const
{
    return infoOffset() + 2 + strlen(name) + 8 + 4 + 4 + (size_t)pieceCount * BT_HASH_SIZE;
}

void TorrentInfo::serialize(uint8_t* out) const
{
    size_t hostLength = strlen(trackerHost);
    size_t nameLength = strlen(name);

    uint8_t* p = out;
    p = putBytes(p, BT_TORRENT_MAGIC, BT_TORRENT_MAGIC_LEN);
    p = put32(p, BT_TORRENT_VERSION);
    p = put16(p, trackerPort);
    p = put16(p, (uint16_t)hostLength);
    p = putBytes(p, trackerHost, hostLength);

    p = put16(p, (uint16_t)nameLength);
    p = putBytes(p, name, nameLength);
    p = put64(p, fileSize);
    p = put32(p, pieceSize);
    p = put32(p, pieceCount);
    putBytes(p, pieceHashes, (size_t)pieceCount * BT_HASH_SIZE);
}

bool TorrentInfo::computeInfoHash()
{
    size_t size = serializedSize();
    uint8_t* buffer = new (std::nothrow) uint8_t[size];
    if (buffer == nullptr)
        return fail("out of memory");

    serialize(buffer);
    size_t offset = infoOffset();
    bool ok = Sha1::hash(buffer + offset, size - offset, infoHash);
    delete[] buffer;

    return ok ? true : fail("SHA-1 failed");
}

// ---------- save / load ----------

bool TorrentInfo::save(const char* torrentPath) const
{
    if (!isValid())
        return fail("torrent is empty");

    size_t size = serializedSize();
    uint8_t* buffer = new (std::nothrow) uint8_t[size];
    if (buffer == nullptr)
        return fail("out of memory");
    serialize(buffer);

    HANDLE file = CreateFileA(torrentPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        delete[] buffer;
        return fail("cannot create torrent file");
    }

    bool ok = writeExact(file, buffer, size);
    CloseHandle(file);
    delete[] buffer;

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
    uint8_t* buffer = new (std::nothrow) uint8_t[size];
    if (buffer == nullptr)
    {
        CloseHandle(file);
        return fail("out of memory");
    }

    bool readOk = readExact(file, buffer, size);
    CloseHandle(file);
    if (!readOk)
    {
        delete[] buffer;
        return fail("error while reading torrent file");
    }

    Reader r = { buffer, size };
    char magic[BT_TORRENT_MAGIC_LEN];
    uint32_t version = 0;
    uint16_t port = 0, hostLength = 0, nameLength = 0;
    char host[BT_MAX_HOST_LEN];
    char fileName[BT_MAX_NAME_LEN];
    uint64_t total = 0;
    uint32_t psize = 0, count = 0;
    const char* error = nullptr;
    size_t infoStart = 0;

    if (!r.bytes(magic, sizeof(magic)) || memcmp(magic, BT_TORRENT_MAGIC, BT_TORRENT_MAGIC_LEN) != 0)
        error = "not a BeerTorrent file";
    else if (!r.u32(version) || version != BT_TORRENT_VERSION)
        error = "unsupported torrent version";
    else if (!r.u16(port) || port == 0)
        error = "invalid tracker port";
    else if (!r.u16(hostLength) || hostLength == 0 || hostLength > BT_MAX_HOST_LEN ||
             !r.bytes(host, hostLength) || !isValidHost(host, hostLength))
        error = "invalid tracker host";
    else
    {
        infoStart = size - r.left;

        if (!r.u16(nameLength) || nameLength == 0 || nameLength > BT_MAX_NAME_LEN ||
            !r.bytes(fileName, nameLength) || !isValidName(fileName, nameLength))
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
    }

    if (error != nullptr)
    {
        delete[] buffer;
        return fail(error);
    }

    name = copyString(fileName, nameLength);
    trackerHost = copyString(host, hostLength);
    pieceHashes = new (std::nothrow) uint8_t[(size_t)count * BT_HASH_SIZE];
    if (name == nullptr || trackerHost == nullptr || pieceHashes == nullptr)
    {
        delete[] buffer;
        clear();
        return fail("out of memory");
    }

    memcpy(pieceHashes, r.p, (size_t)count * BT_HASH_SIZE);
    fileSize = total;
    pieceSize = psize;
    pieceCount = count;
    trackerPort = port;

    // hash the info part exactly as it is stored in the file
    bool hashOk = Sha1::hash(buffer + infoStart, size - infoStart, infoHash);
    delete[] buffer;

    if (!hashOk)
    {
        clear();
        return fail("SHA-1 failed");
    }
    return true;
}

// ---------- getters ----------

bool TorrentInfo::isValid() const
{
    return pieceHashes != nullptr;
}

const char* TorrentInfo::getName() const
{
    return name;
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
    return pieceHashes + (size_t)index * BT_HASH_SIZE;
}

const uint8_t* TorrentInfo::getInfoHash() const
{
    return infoHash;
}

const char* TorrentInfo::getTrackerHost() const
{
    return trackerHost;
}

uint16_t TorrentInfo::getTrackerPort() const
{
    return trackerPort;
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
