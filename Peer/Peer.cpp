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
#include "file_io.h"
#include "net.h"
#include "upload_server.h"
#include "downloader.h"
#include "tracker_client.h"
#include <conio.h>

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
               "      local test of download workers -> ring buffer -> TW (no network)\n"
               "  Peer.exe run <file.torrent> <file> <listen_port> [--tracker ip:port] [--ip address]\n"
               "               [--linger seconds] [peer_ip:port ...]\n"
               "      seeder (file complete) or leecher\n"
               "      --tracker: find other peers through this tracker\n"
               "      --ip:      our address for other peers (default: the one the tracker sees);\n"
               "                 needed if we run on the same computer as the tracker and\n"
               "                 other peers do not\n"
               "      --linger:  exit N s after the download completes\n"
               "      peer_ip:port: download from these peers, with or without a tracker\n"
               "      stop with q or Ctrl+C\n");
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

            if (!File_ReadAt(source, ctx->torrent->getPieceOffset(index), data, length) ||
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

    // ---------- run: real peer (upload + download over TCP) ----------

    HANDLE g_stopEvent = NULL;

    BOOL WINAPI onConsoleCtrl(DWORD)
    {
        SetEvent(g_stopEvent);              // Ctrl+C: regular shutdown, not process kill
        return TRUE;
    }

    void makePeerId(uint8_t id[BT_PEER_ID_SIZE])
    {
        memcpy(id, "-BT0001-", 8);
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        uint64_t x = (uint64_t)counter.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
        for (int i = 8; i < BT_PEER_ID_SIZE; ++i)
        {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            id[i] = (uint8_t)(x >> 56);
        }
    }

    int cmdRun(int argc, char* argv[])
    {
        if (argc < 5)
        {
            printUsage();
            return 1;
        }

        unsigned long port = 0;
        if (!parseNumber(argv[4], 1, 65535, port))
        {
            printf("Invalid port: %s\n", argv[4]);
            return 1;
        }

        // candidates from the command line; TT adds the ones from the tracker
        PeerInfo* candidates = (PeerInfo*)malloc((argc > 5 ? argc - 5 : 1) * sizeof(PeerInfo));
        int candidateCount = 0;
        long linger = -1;
        PeerInfo tracker = {};
        bool useTracker = false;
        in_addr ownIp = {};                 // 0: the tracker uses the address it sees
        if (candidates == nullptr)
            return 1;
        for (int i = 5; i < argc; ++i)
        {
            unsigned long seconds = 0;
            if (strcmp(argv[i], "--linger") == 0 && i + 1 < argc && parseNumber(argv[i + 1], 0, 86400, seconds))
            {
                linger = (long)seconds;
                ++i;
            }
            else if (strcmp(argv[i], "--tracker") == 0)
            {
                if (i + 1 >= argc || !Net_ParseAddress(argv[i + 1], tracker))
                {
                    printf("--tracker needs an address like 192.168.1.10:%d\n", BT_DEFAULT_TRACKER_PORT);
                    free(candidates);
                    return 1;
                }
                useTracker = true;
                ++i;
            }
            else if (strcmp(argv[i], "--ip") == 0)
            {
                if (i + 1 >= argc || inet_pton(AF_INET, argv[i + 1], &ownIp) != 1)
                {
                    printf("--ip needs an address like 192.168.1.10\n");
                    free(candidates);
                    return 1;
                }
                ++i;
            }
            else if (Net_ParseAddress(argv[i], candidates[candidateCount]))
                ++candidateCount;
            else
            {
                printf("Invalid peer address: %s\n", argv[i]);
                free(candidates);
                return 1;
            }
        }

        // Shuffle the candidates (except the first one, usually the seeder), so that
        // every peer does not connect to the same few leechers from the same list.
        {
            LARGE_INTEGER counter;
            QueryPerformanceCounter(&counter);
            uint64_t x = (uint64_t)counter.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ 0x9E3779B97F4A7C15ull;
            for (int i = candidateCount - 1; i > 1; --i)
            {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                int j = 1 + (int)(x % (uint64_t)i);     // 1..i
                PeerInfo tmp = candidates[i];
                candidates[i] = candidates[j];
                candidates[j] = tmp;
            }
        }

        TorrentInfo torrent;
        if (!torrent.load(argv[2]))
        {
            printf("Load failed: %s\n", torrent.getLastError());
            free(candidates);
            return 1;
        }
        if (!Net_Init())
        {
            printf("WSAStartup failed\n");
            free(candidates);
            return 1;
        }

        int result = 1;
        {
            PieceManager pieces;
            SafeQueue<uint32_t> haves;          // HAVE messages for TT
            PieceWriter writer;
            UploadServer upload;
            Downloader downloader;
            TrackerClient trackerClient;
            uint8_t peerId[BT_PEER_ID_SIZE];
            makePeerId(peerId);

            if (!pieces.initFromFile(torrent, argv[3]))
                printf("Cannot check %s\n", argv[3]);
            else if (!writer.start(torrent, argv[3], pieces, useTracker ? &haves : nullptr))
                printf("Cannot open %s for writing\n", argv[3]);
            else if (!upload.start(torrent, pieces, argv[3], peerId, (uint16_t)port))
                printf("Cannot listen on port %lu\n", port);
            else
            {
                bool seeder = pieces.isComplete();
                if (!seeder)
                {
                    downloader.start(torrent, pieces, writer, peerId);
                    for (int i = 0; i < candidateCount; ++i)
                        downloader.addCandidate(candidates[i]);
                }

                // TT last: the listening socket is open before other peers hear about us
                char trackerText[32] = "none";
                if (useTracker)
                {
                    Net_FormatAddress(tracker, trackerText, sizeof(trackerText));
                    if (!trackerClient.start(torrent, pieces, downloader, haves, peerId, tracker,
                                             (uint16_t)port, ownIp.s_addr))
                    {
                        printf("Cannot start the tracker thread\n");
                        useTracker = false;
                    }
                }

                g_stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
                SetConsoleCtrlHandler(onConsoleCtrl, TRUE);

                printf("%s on port %lu: %u / %u pieces, %d candidates, tracker: %s. Stop with q or Ctrl+C.\n",
                       seeder ? "Seeder" : "Leecher", port, (unsigned)pieces.getHaveCount(),
                       (unsigned)pieces.getPieceCount(), candidateCount, trackerText);

                ULONGLONG startTime = GetTickCount64();
                ULONGLONG completeTime = seeder ? startTime : 0;

                ULONGLONG lastPrint = startTime;
                for (;;)
                {
                    // wake up on Ctrl+C, on download complete (exact time) or every 200 ms
                    HANDLE events[2] = { g_stopEvent, pieces.getCompleteEvent() };
                    DWORD waitResult = WaitForMultipleObjects(completeTime == 0 ? 2 : 1, events, FALSE, 200);
                    if (waitResult == WAIT_OBJECT_0)
                        break;
                    if (_kbhit() && (_getch() == 'q'))
                        break;

                    ULONGLONG now = GetTickCount64();
                    double mb = downloader.getDownloadedBytes() / (1024.0 * 1024.0);

                    if (completeTime == 0 && pieces.isComplete())
                    {
                        completeTime = now;
                        double seconds = (now - startTime) / 1000.0;
                        printf("DOWNLOAD COMPLETE in %.3f s, %.2f MB/s\n", seconds, seconds > 0 ? mb / seconds : 0.0);
                        printf("RESULT time_ms=%llu bytes=%llu hash_failures=%u\n",
                               (unsigned long long)(now - startTime),
                               (unsigned long long)downloader.getDownloadedBytes(),
                               (unsigned)downloader.getHashFailures());
                        fflush(stdout);
                    }

                    if (now - lastPrint >= 1000)
                    {
                        lastPrint = now;
                        printf("[%7.1f s] %u / %u pieces | down %.1f MB (%d conns) | up %u pieces, %u rejects (%d conns)%s\n",
                               (now - startTime) / 1000.0, (unsigned)pieces.getHaveCount(), (unsigned)pieces.getPieceCount(),
                               mb, downloader.getConnections(), (unsigned)upload.getUploadedPieces(),
                               (unsigned)upload.getRejected(), upload.getConnections(),
                               !useTracker ? "" : trackerClient.isRegistered() ? " | tracker OK" : " | NO TRACKER");
                        fflush(stdout);
                    }

                    if (linger >= 0 && completeTime != 0 && now - completeTime >= (ULONGLONG)linger * 1000)
                        break;
                }

                // regular shutdown: TT (UNREGISTER) -> download -> upload -> TW
                // TT adds candidates to the downloader, so it must stop first
                printf("Stopping...\n");
                SetConsoleCtrlHandler(onConsoleCtrl, FALSE);
                trackerClient.stop();
                downloader.stop();
                upload.stop();
                writer.stop();

                printf("Stopped: %u / %u pieces, uploaded %u pieces\n",
                       (unsigned)pieces.getHaveCount(), (unsigned)pieces.getPieceCount(),
                       (unsigned)upload.getUploadedPieces());

                CloseHandle(g_stopEvent);
                g_stopEvent = NULL;
                result = pieces.isComplete() ? 0 : 2;
            }
        }

        Net_Cleanup();
        free(candidates);
        return result;
    }
}

int main(int argc, char* argv[])
{
#ifdef _DEBUG
    // memory leak test: unfreed CRT blocks are printed at exit to the Output window
    // (when started from Visual Studio) and to stderr (for tests\memory_test.ps1)
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG | _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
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
    else if (strcmp(argv[1], "run") == 0)
        result = cmdRun(argc, argv);
    else
        printUsage();

    Sha1::shutdown();
    return result;
}
