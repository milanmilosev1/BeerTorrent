#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include "RingBuffer.h"
#include "safe_queue.h"

class TorrentInfo;
class PieceManager;

#define BT_WRITE_BUFFER_INITIAL 16      // initial capacity, the buffer grows when needed
#ifndef BT_MAX_PENDING_WRITES
#define BT_MAX_PENDING_WRITES   32      // download workers wait while this many pieces wait for TW
#endif

// Element of the ring buffer towards TW: one verified piece
struct PieceBuffer
{
    uint32_t index;
    uint32_t length;
    uint8_t* data;          // malloc'ed, TW frees it after writing
};

// TW: a single thread that writes verified pieces to the file at the right offset.
//
//   download worker:  verify hash -> writer.submit(index, data, length)
//   TW thread:        write at index * pieceSize -> pieces.markHave(index)
//                     -> push index to the HAVE queue for TT
//
// The file is created (or opened, when resuming) with its final size, so pieces
// can be written in any order.
//
// Shutdown order: stop the download workers first, then call stop(). stop()
// writes everything that is still in the buffer before the thread exits.
class PieceWriter
{
public:
    PieceWriter();
    ~PieceWriter();

    PieceWriter(const PieceWriter&) = delete;
    PieceWriter& operator=(const PieceWriter&) = delete;

    // haveQueue is optional (nullptr = do not report written pieces)
    bool start(const TorrentInfo& torrent, const char* filePath, PieceManager& pieces,
               SafeQueue<uint32_t>* haveQueue = nullptr,
               size_t initialCapacity = BT_WRITE_BUFFER_INITIAL);

    // Hands a verified piece to TW (does not wait, the buffer grows).
    // true:  TW owns data now and will free() it.
    // false: writer is stopped or arguments are wrong; caller still owns data.
    bool submit(uint32_t index, uint8_t* data, uint32_t length);

    // no more submits; writes what is left and waits for the thread
    void stop();

    bool     isRunning() const;
    uint32_t getPendingCount() const;   // verified pieces still waiting to be written
    uint32_t getWrittenCount() const;
    uint32_t getErrorCount() const;

private:
    static DWORD WINAPI threadMain(LPVOID param);
    void run();
    void closeAll();

    RingBuffer<PieceBuffer>* buffer;
    HANDLE file;
    HANDLE thread;

    const TorrentInfo*   torrent;
    PieceManager*        pieces;
    SafeQueue<uint32_t>* haveQueue;

    mutable volatile LONG written;
    mutable volatile LONG errors;
};
