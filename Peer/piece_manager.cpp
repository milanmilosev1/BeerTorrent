#include "piece_manager.h"
#include "protocol.h"
#include "torrent_info.h"
#include <string.h>
#include <stdlib.h>

namespace
{
    // Locks the critical section for the lifetime of the object
    class Lock
    {
    public:
        explicit Lock(CRITICAL_SECTION& c) : cs(c) { EnterCriticalSection(&cs); }
        ~Lock() { LeaveCriticalSection(&cs); }
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
    private:
        CRITICAL_SECTION& cs;
    };
}

PieceManager::PieceManager()
    : completeEvent(NULL), pieceCount(0), haveCount(0),
      states(nullptr), availability(nullptr), bitfield(nullptr), randomState(0)
{
    InitializeCriticalSection(&cs);
    completeEvent = CreateEvent(NULL, TRUE, FALSE, NULL);     // manual reset, not signaled

    // seed: time, process id and a per-process counter, mixed so that close values differ a lot
    static volatile LONG instanceCounter = 0;
    uint32_t seed = GetTickCount() ^ (GetCurrentProcessId() << 16)
                  ^ ((uint32_t)InterlockedIncrement(&instanceCounter) * 0x9E3779B9u);
    seed ^= seed >> 16;
    seed *= 0x85EBCA6Bu;
    seed ^= seed >> 13;
    seed *= 0xC2B2AE35u;
    seed ^= seed >> 16;
    randomState = seed != 0 ? seed : 0x12345678u;
}

PieceManager::~PieceManager()
{
    clear();
    if (completeEvent != NULL)
        CloseHandle(completeEvent);
    DeleteCriticalSection(&cs);
}

void PieceManager::clear()
{
    free(states);
    free(availability);
    free(bitfield);
    states = nullptr;
    availability = nullptr;
    bitfield = nullptr;
    pieceCount = 0;
    haveCount = 0;
    if (completeEvent != NULL)
        ResetEvent(completeEvent);
}

bool PieceManager::init(uint32_t count)
{
    Lock lock(cs);
    clear();

    if (count == 0 || completeEvent == NULL)
        return false;

    states = (uint8_t*)malloc(count);
    availability = (uint32_t*)malloc(count * sizeof(uint32_t));
    bitfield = (uint8_t*)malloc(BT_BITFIELD_SIZE(count));
    if (states == nullptr || availability == nullptr || bitfield == nullptr)
    {
        clear();
        return false;
    }

    memset(states, PIECE_MISSING, count);
    memset(availability, 0, count * sizeof(uint32_t));
    memset(bitfield, 0, BT_BITFIELD_SIZE(count));
    pieceCount = count;
    return true;
}

bool PieceManager::initFromFile(const TorrentInfo& torrent, const char* filePath)
{
    if (!torrent.isValid() || !init(torrent.getPieceCount()))
        return false;

    HANDLE file = CreateFileA(filePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return true;                        // no file yet: we have nothing

    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size))
    {
        CloseHandle(file);
        return false;
    }

    uint8_t* buffer = (uint8_t*)malloc(torrent.getPieceSize());
    if (buffer == nullptr)
    {
        CloseHandle(file);
        return false;
    }

    // check only pieces that are completely inside the file
    for (uint32_t i = 0; i < torrent.getPieceCount(); ++i)
    {
        uint32_t length = torrent.getPieceLength(i);
        if (torrent.getPieceOffset(i) + length > (uint64_t)size.QuadPart)
            break;

        uint32_t done = 0;
        while (done < length)
        {
            DWORD read = 0;
            if (!ReadFile(file, buffer + done, length - done, &read, NULL) || read == 0)
                break;
            done += read;
        }
        if (done != length)
            break;

        if (torrent.verifyPiece(i, buffer, length))
            markHave(i);
    }

    free(buffer);
    CloseHandle(file);
    return true;
}

// ---------- availability ----------

bool PieceManager::isValidBitfield(const uint8_t* bf, size_t length) const
{
    if (bf == nullptr || pieceCount == 0 || length != BT_BITFIELD_SIZE(pieceCount))
        return false;

    // spare bits in the last byte must be 0
    uint32_t spare = (uint32_t)length * 8 - pieceCount;
    uint8_t mask = (uint8_t)((1u << spare) - 1);
    return (bf[length - 1] & mask) == 0;
}

bool PieceManager::addPeerBitfield(const uint8_t* bf, size_t length)
{
    Lock lock(cs);
    if (!isValidBitfield(bf, length))
        return false;

    for (uint32_t i = 0; i < pieceCount; ++i)
        if (BT_BitfieldGet(bf, i))
            ++availability[i];
    return true;
}

bool PieceManager::removePeerBitfield(const uint8_t* bf, size_t length)
{
    Lock lock(cs);
    if (!isValidBitfield(bf, length))
        return false;

    for (uint32_t i = 0; i < pieceCount; ++i)
        if (BT_BitfieldGet(bf, i) && availability[i] > 0)
            --availability[i];
    return true;
}

bool PieceManager::addPeerPiece(uint32_t index)
{
    Lock lock(cs);
    if (index >= pieceCount)
        return false;
    ++availability[index];
    return true;
}

// ---------- selection ----------

uint32_t PieceManager::nextRandom()
{
    // xorshift32, called under lock
    uint32_t x = randomState;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    randomState = x;
    return x;
}

bool PieceManager::pickRarest(const uint8_t* peerBitfield, size_t length, uint32_t& outIndex)
{
    Lock lock(cs);
    if (!isValidBitfield(peerBitfield, length))
        return false;

    // start from a random piece so that ties go to different pieces for different leechers
    uint32_t start = nextRandom() % pieceCount;
    bool found = false;
    uint32_t best = 0;
    uint32_t bestAvailability = 0;

    for (uint32_t n = 0; n < pieceCount; ++n)
    {
        uint32_t i = start + n;
        if (i >= pieceCount)
            i -= pieceCount;

        if (states[i] != PIECE_MISSING || !BT_BitfieldGet(peerBitfield, i))
            continue;

        if (!found || availability[i] < bestAvailability)
        {
            found = true;
            best = i;
            bestAvailability = availability[i];
            if (bestAvailability <= 1)
                break;                      // cannot get any rarer than this peer only
        }
    }

    if (!found)
        return false;

    states[best] = PIECE_IN_PROGRESS;
    outIndex = best;
    return true;
}

bool PieceManager::markFailed(uint32_t index)
{
    Lock lock(cs);
    if (index >= pieceCount || states[index] != PIECE_IN_PROGRESS)
        return false;
    states[index] = PIECE_MISSING;
    return true;
}

void PieceManager::setHave(uint32_t index)
{
    // called under lock
    if (states[index] == PIECE_HAVE)
        return;

    states[index] = PIECE_HAVE;
    BT_BitfieldSet(bitfield, index);
    ++haveCount;
    if (haveCount == pieceCount)
        SetEvent(completeEvent);
}

bool PieceManager::markHave(uint32_t index)
{
    Lock lock(cs);
    if (index >= pieceCount)
        return false;
    setHave(index);
    return true;
}

// ---------- queries ----------

uint32_t PieceManager::getPieceCount() const
{
    Lock lock(cs);
    return pieceCount;
}

uint32_t PieceManager::getHaveCount() const
{
    Lock lock(cs);
    return haveCount;
}

bool PieceManager::isComplete() const
{
    Lock lock(cs);
    return pieceCount > 0 && haveCount == pieceCount;
}

PieceState PieceManager::getState(uint32_t index) const
{
    Lock lock(cs);
    if (index >= pieceCount)
        return PIECE_MISSING;
    return (PieceState)states[index];
}

bool PieceManager::hasPiece(uint32_t index) const
{
    return getState(index) == PIECE_HAVE;
}

uint32_t PieceManager::getAvailability(uint32_t index) const
{
    Lock lock(cs);
    if (index >= pieceCount)
        return 0;
    return availability[index];
}

size_t PieceManager::getBitfieldSize() const
{
    Lock lock(cs);
    return pieceCount == 0 ? 0 : BT_BITFIELD_SIZE(pieceCount);
}

bool PieceManager::copyBitfield(uint8_t* out, size_t length) const
{
    Lock lock(cs);
    if (out == nullptr || pieceCount == 0 || length != BT_BITFIELD_SIZE(pieceCount))
        return false;
    memcpy(out, bitfield, length);
    return true;
}

HANDLE PieceManager::getCompleteEvent() const
{
    return completeEvent;
}
