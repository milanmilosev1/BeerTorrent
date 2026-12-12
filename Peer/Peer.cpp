#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#include "protocol.h"
#include "sha1.h"
#include "torrent_info.h"
#include "piece_manager.h"
#include "piece_writer.h"

namespace
{
    void printUsage()
    {
        printf("Usage:\n"
               "  Peer.exe create <file> [piece_size_KB]\n"
               "      creates <file>.torrent next to the file\n"
               "  Peer.exe info <file.torrent>\n"
               "      prints torrent contents\n"
               "  Peer.exe verify <file.torrent> <file>\n"
               "      checks every piece of the file against the torrent\n"
               "  Peer.exe localcopy <file.torrent> <source> <destination> [workers]\n"
               "      local test of download workers -> ring buffer -> TW (no network)\n");
    }

    bool parseNumber(const char* text, unsigned long minValue, unsigned long maxValue, unsigned long& out)
    {
        char* end = nullptr;
        unsigned long value = strtoul(text, &end, 10);
        if (end == text || *end != '\0' || value < minValue || value > maxValue)
            return false;
        out = value;
        return true;
    }

    void printTorrent(const TorrentInfo& t)
    {
        char hex[BT_HASH_SIZE * 2 + 1];
        Sha1::toHex(t.getInfoHash(), hex);

        printf("Name:         %s\n", t.getName());
        printf("File size:    %llu B\n", (unsigned long long)t.getFileSize());
        printf("Piece size:   %u B\n", (unsigned)t.getPieceSize());
        printf("Piece count:  %u\n", (unsigned)t.getPieceCount());
        printf("Last piece:   %u B\n", (unsigned)t.getPieceLength(t.getPieceCount() - 1));
        printf("Info hash:    %s\n", hex);

        uint32_t shown = t.getPieceCount() < 3 ? t.getPieceCount() : 3;
        for (uint32_t i = 0; i < shown; ++i)
        {
            Sha1::toHex(t.getPieceHash(i), hex);
            printf("Piece %u hash: %s\n", (unsigned)i, hex);
        }
    }

    int cmdCreate(int argc, char* argv[])
    {
        if (argc != 3 && argc != 4)
        {
            printUsage();
            return 1;
        }

        unsigned long pieceKB = BT_DEFAULT_PIECE_SIZE / 1024;
        if (argc == 4 && !parseNumber(argv[3], BT_MIN_PIECE_SIZE / 1024, BT_MAX_PIECE_SIZE / 1024, pieceKB))
        {
            printf("Piece size must be between %d and %d KB\n", BT_MIN_PIECE_SIZE / 1024, BT_MAX_PIECE_SIZE / 1024);
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.createFromFile(argv[2], (uint32_t)(pieceKB * 1024)))
        {
            printf("Create failed: %s\n", torrent.getLastError());
            return 1;
        }

        size_t pathLength = strlen(argv[2]);
        char* torrentPath = (char*)malloc(pathLength + sizeof(".torrent"));
        if (torrentPath == nullptr)
        {
            printf("Out of memory\n");
            return 1;
        }
        memcpy(torrentPath, argv[2], pathLength);
        memcpy(torrentPath + pathLength, ".torrent", sizeof(".torrent"));

        bool saved = torrent.save(torrentPath);
        if (saved)
        {
            printf("Created %s\n\n", torrentPath);
            printTorrent(torrent);
        }
        else
        {
            printf("Save failed: %s\n", torrent.getLastError());
        }

        free(torrentPath);
        return saved ? 0 : 1;
    }

    int cmdInfo(int argc, char* argv[])
    {
        if (argc != 3)
        {
            printUsage();
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.load(argv[2]))
        {
            printf("Load failed: %s\n", torrent.getLastError());
            return 1;
        }
        printTorrent(torrent);
        return 0;
    }

    int cmdVerify(int argc, char* argv[])
    {
        if (argc != 4)
        {
            printUsage();
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.load(argv[2]))
        {
            printf("Load failed: %s\n", torrent.getLastError());
            return 1;
        }

        PieceManager pieces;
        if (!pieces.initFromFile(torrent, argv[3]))
        {
            printf("Cannot check %s\n", argv[3]);
            return 1;
        }

        uint32_t shown = 0;
        for (uint32_t i = 0; i < pieces.getPieceCount() && shown < 10; ++i)
        {
            if (!pieces.hasPiece(i))
            {
                printf("Piece %u is missing or BAD\n", (unsigned)i);
                ++shown;
            }
        }

        printf("%u / %u pieces OK\n", (unsigned)pieces.getHaveCount(), (unsigned)pieces.getPieceCount());
        return pieces.isComplete() ? 0 : 2;
    }

    // ---------- localcopy: simulated download workers, real PieceManager + TW ----------

    struct CopyContext
    {
        const TorrentInfo* torrent;
        PieceManager*      pieces;
        PieceWriter*       writer;
        const char*        sourcePath;
        const uint8_t*     seederBitfield;      // the "remote peer" has every piece
        size_t             bitfieldSize;
        volatile LONG      downloaded;
        volatile LONG      hashFailures;
    };

    bool readAt(HANDLE file, uint64_t offset, uint8_t* buffer, uint32_t length)
    {
        while (length > 0)
        {
            OVERLAPPED position;
            memset(&position, 0, sizeof(position));
            position.Offset = (DWORD)(offset & 0xFFFFFFFF);
            position.OffsetHigh = (DWORD)(offset >> 32);

            DWORD done = 0;
            if (!ReadFile(file, buffer, length, &done, &position) || done == 0)
                return false;
            offset += done;
            buffer += done;
            length -= done;
        }
        return true;
    }

    // Plays the role of a download worker: instead of REQUEST/PIECE over a socket
    // it reads the piece from the source file.
    DWORD WINAPI copyWorker(LPVOID param)
    {
        CopyContext* ctx = static_cast<CopyContext*>(param);

        HANDLE source = CreateFileA(ctx->sourcePath, GENERIC_READ, FILE_SHARE_READ, NULL,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (source == INVALID_HANDLE_VALUE)
            return 1;

        uint32_t index;
        while (ctx->pieces->pickRarest(ctx->seederBitfield, ctx->bitfieldSize, index))
        {
            uint32_t length = ctx->torrent->getPieceLength(index);
            uint8_t* data = (uint8_t*)malloc(length);
            if (data == nullptr)
            {
                ctx->pieces->markFailed(index);
                break;
            }

            if (!readAt(source, ctx->torrent->getPieceOffset(index), data, length) ||
                !ctx->torrent->verifyPiece(index, data, length))
            {
                InterlockedIncrement(&ctx->hashFailures);
                ctx->pieces->markFailed(index);
                free(data);
                break;              // the source is broken, stop this worker
            }

            if (ctx->writer->submit(index, data, length))
                InterlockedIncrement(&ctx->downloaded);
            else
            {
                ctx->pieces->markFailed(index);
                free(data);
            }
        }

        CloseHandle(source);
        return 0;
    }

    int cmdLocalCopy(int argc, char* argv[])
    {
        if (argc != 5 && argc != 6)
        {
            printUsage();
            return 1;
        }

        unsigned long workerCount = 4;
        if (argc == 6 && !parseNumber(argv[5], 1, 64, workerCount))
        {
            printf("Workers must be between 1 and 64\n");
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.load(argv[2]))
        {
            printf("Load failed: %s\n", torrent.getLastError());
            return 1;
        }

        // pieces already in the destination are kept (resume)
        PieceManager pieces;
        if (!pieces.initFromFile(torrent, argv[4]))
        {
            printf("Cannot check %s\n", argv[4]);
            return 1;
        }
        uint32_t alreadyHad = pieces.getHaveCount();

        size_t bitfieldSize = pieces.getBitfieldSize();
        uint8_t* seeder = (uint8_t*)malloc(bitfieldSize);
        if (seeder == nullptr)
            return 1;
        memset(seeder, 0, bitfieldSize);
        for (uint32_t i = 0; i < torrent.getPieceCount(); ++i)
            BT_BitfieldSet(seeder, i);
        pieces.addPeerBitfield(seeder, bitfieldSize);

        SafeQueue<uint32_t> haves;
        PieceWriter writer;
        if (!writer.start(torrent, argv[4], pieces, &haves))
        {
            printf("Cannot open %s for writing\n", argv[4]);
            free(seeder);
            return 1;
        }

        CopyContext ctx;
        ctx.torrent = &torrent;
        ctx.pieces = &pieces;
        ctx.writer = &writer;
        ctx.sourcePath = argv[3];
        ctx.seederBitfield = seeder;
        ctx.bitfieldSize = bitfieldSize;
        ctx.downloaded = 0;
        ctx.hashFailures = 0;

        ULONGLONG startTime = GetTickCount64();

        HANDLE* threads = (HANDLE*)malloc(workerCount * sizeof(HANDLE));
        uint32_t started = 0;
        for (uint32_t i = 0; threads != nullptr && i < workerCount; ++i)
        {
            threads[started] = CreateThread(NULL, 0, copyWorker, &ctx, 0, NULL);
            if (threads[started] != NULL)
                ++started;
        }
        for (uint32_t i = 0; i < started; ++i)
        {
            WaitForSingleObject(threads[i], INFINITE);
            CloseHandle(threads[i]);
        }
        free(threads);

        writer.stop();                  // writes whatever is still in the ring buffer
        ULONGLONG elapsed = GetTickCount64() - startTime;

        uint32_t haveMessages = 0;
        uint32_t index;
        while (haves.tryDequeue(index))
            ++haveMessages;

        printf("Workers:          %u\n", (unsigned)started);
        printf("Already had:      %u\n", (unsigned)alreadyHad);
        printf("Downloaded:       %ld\n", (long)ctx.downloaded);
        printf("Written by TW:    %u (errors %u)\n", (unsigned)writer.getWrittenCount(), (unsigned)writer.getErrorCount());
        printf("HAVE for TT:      %u\n", (unsigned)haveMessages);
        printf("Hash failures:    %ld\n", (long)ctx.hashFailures);
        printf("Time:             %llu ms\n", (unsigned long long)elapsed);
        printf("Result:           %u / %u pieces\n", (unsigned)pieces.getHaveCount(), (unsigned)pieces.getPieceCount());

        free(seeder);
        return pieces.isComplete() ? 0 : 2;
    }
}

int main(int argc, char* argv[])
{
#ifdef _DEBUG
    // memory leak test: unfreed CRT blocks are printed to the Output window at exit
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif

    int result = 1;
    if (argc < 2)
        printUsage();
    else if (strcmp(argv[1], "create") == 0)
        result = cmdCreate(argc, argv);
    else if (strcmp(argv[1], "info") == 0)
        result = cmdInfo(argc, argv);
    else if (strcmp(argv[1], "verify") == 0)
        result = cmdVerify(argc, argv);
    else if (strcmp(argv[1], "localcopy") == 0)
        result = cmdLocalCopy(argc, argv);
    else
        printUsage();

    Sha1::shutdown();
    return result;
}
