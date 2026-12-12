#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocol.h"
#include "sha1.h"
#include "torrent_info.h"
#include "piece_manager.h"

namespace
{
    void printUsage()
    {
        printf("Usage:\n"
               "  Peer.exe create <file> <tracker_host> <tracker_port> [piece_size_KB]\n"
               "      creates <file>.torrent next to the file\n"
               "  Peer.exe info <file.torrent>\n"
               "      prints torrent contents\n"
               "  Peer.exe verify <file.torrent> <file>\n"
               "      checks every piece of the file against the torrent\n");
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
        printf("Tracker:      %s:%u\n", t.getTrackerHost(), (unsigned)t.getTrackerPort());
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
        if (argc != 5 && argc != 6)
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

        unsigned long pieceKB = BT_DEFAULT_PIECE_SIZE / 1024;
        if (argc == 6 && !parseNumber(argv[5], BT_MIN_PIECE_SIZE / 1024, BT_MAX_PIECE_SIZE / 1024, pieceKB))
        {
            printf("Piece size must be between %d and %d KB\n", BT_MIN_PIECE_SIZE / 1024, BT_MAX_PIECE_SIZE / 1024);
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.createFromFile(argv[2], argv[3], (uint16_t)port, (uint32_t)(pieceKB * 1024)))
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
}

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        printUsage();
        return 1;
    }

    if (strcmp(argv[1], "create") == 0)
        return cmdCreate(argc, argv);
    if (strcmp(argv[1], "info") == 0)
        return cmdInfo(argc, argv);
    if (strcmp(argv[1], "verify") == 0)
        return cmdVerify(argc, argv);

    printUsage();
    return 1;
}
