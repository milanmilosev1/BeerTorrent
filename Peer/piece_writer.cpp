#include "piece_writer.h"
#include "piece_manager.h"
#include "torrent_info.h"
#include <stdlib.h>
#include <string.h>

PieceWriter::PieceWriter()
    : buffer(nullptr), file(INVALID_HANDLE_VALUE), thread(NULL),
      torrent(nullptr), pieces(nullptr), haveQueue(nullptr), written(0), errors(0)
{
}

PieceWriter::~PieceWriter()
{
    stop();

    // pieces that were never written (normally none, stop() writes everything)
    if (buffer != nullptr)
    {
        PieceBuffer left;
        while (buffer->tryPop(left))
            free(left.data);
        delete buffer;
    }
}

void PieceWriter::closeAll()
{
    if (file != INVALID_HANDLE_VALUE)
    {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
}

bool PieceWriter::start(const TorrentInfo& t, const char* filePath, PieceManager& pm,
                        SafeQueue<uint32_t>* haves, size_t initialCapacity)
{
    if (thread != NULL || !t.isValid() || filePath == nullptr)
        return false;

    // opened for writing only; FILE_SHARE_READ lets upload workers read the same file
    file = CreateFileA(filePath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    // give the file its final size so pieces can be written in any order
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size))
    {
        closeAll();
        return false;
    }
    if ((uint64_t)size.QuadPart != t.getFileSize())
    {
        LARGE_INTEGER target;
        target.QuadPart = (LONGLONG)t.getFileSize();
        if (!SetFilePointerEx(file, target, NULL, FILE_BEGIN) || !SetEndOfFile(file))
        {
            closeAll();
            return false;
        }
    }

    delete buffer;              // from a previous start/stop, if any
    buffer = new RingBuffer<PieceBuffer>(initialCapacity);

    torrent = &t;
    pieces = &pm;
    haveQueue = haves;
    written = 0;
    errors = 0;

    thread = CreateThread(NULL, 0, threadMain, this, 0, NULL);
    if (thread == NULL)
    {
        closeAll();
        return false;
    }
    return true;
}

bool PieceWriter::submit(uint32_t index, uint8_t* data, uint32_t length)
{
    if (buffer == nullptr || data == nullptr || torrent == nullptr)
        return false;
    if (index >= torrent->getPieceCount() || length != torrent->getPieceLength(index))
        return false;

    PieceBuffer piece;
    piece.index = index;
    piece.length = length;
    piece.data = data;
    return buffer->push(piece);           // false once the writer is stopped
}

void PieceWriter::stop()
{
    if (thread == NULL)
        return;

    buffer->close();                    // TW finishes what is left, then exits
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    thread = NULL;
    closeAll();
}

DWORD WINAPI PieceWriter::threadMain(LPVOID param)
{
    static_cast<PieceWriter*>(param)->run();
    return 0;
}

void PieceWriter::run()
{
    PieceBuffer job;
    while (buffer->pop(job))            // false: closed and empty
    {
        bool ok = writeAt(torrent->getPieceOffset(job.index), job.data, job.length);
        free(job.data);

        if (ok)
        {
            // only now upload workers may serve it and the tracker may hear about it
            pieces->markHave(job.index);
            InterlockedIncrement(&written);
            if (haveQueue != nullptr)
                haveQueue->enqueue(job.index);
        }
        else
        {
            pieces->markFailed(job.index);      // will be downloaded again
            InterlockedIncrement(&errors);
        }
    }
}

bool PieceWriter::writeAt(uint64_t offset, const uint8_t* data, uint32_t length)
{
    while (length > 0)
    {
        // OVERLAPPED on a normal (synchronous) handle = write at this offset
        OVERLAPPED position;
        memset(&position, 0, sizeof(position));
        position.Offset = (DWORD)(offset & 0xFFFFFFFF);
        position.OffsetHigh = (DWORD)(offset >> 32);

        DWORD done = 0;
        if (!WriteFile(file, data, length, &done, &position) || done == 0)
            return false;

        offset += done;
        data += done;
        length -= done;
    }
    return true;
}

bool PieceWriter::isRunning() const
{
    return thread != NULL;
}

uint32_t PieceWriter::getWrittenCount() const
{
    return (uint32_t)written;
}

uint32_t PieceWriter::getErrorCount() const
{
    return (uint32_t)errors;
}
