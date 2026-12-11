#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include "protocol.h"
#include "sha1.h"
#include "torrent_info.h"

namespace
{
    void printUsage()
    {
        std::cout
            << "Usage:\n"
            << "  Peer.exe create <file> <tracker_host> <tracker_port> [piece_size_KB]\n"
            << "      creates <file>.torrent next to the file\n"
            << "  Peer.exe info <file.torrent>\n"
            << "      prints torrent contents\n"
            << "  Peer.exe verify <file.torrent> <file>\n"
            << "      checks every piece of the file against the torrent\n";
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

        std::cout << "Name:         " << t.getName() << "\n"
                  << "File size:    " << t.getFileSize() << " B\n"
                  << "Piece size:   " << t.getPieceSize() << " B\n"
                  << "Piece count:  " << t.getPieceCount() << "\n"
                  << "Last piece:   " << t.getPieceLength(t.getPieceCount() - 1) << " B\n"
                  << "Tracker:      " << t.getTrackerHost() << ":" << t.getTrackerPort() << "\n"
                  << "Info hash:    " << hex << "\n";

        uint32_t shown = t.getPieceCount() < 3 ? t.getPieceCount() : 3;
        for (uint32_t i = 0; i < shown; ++i)
        {
            Sha1::toHex(t.getPieceHash(i), hex);
            std::cout << "Piece " << i << " hash: " << hex << "\n";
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
            std::cout << "Invalid port: " << argv[4] << "\n";
            return 1;
        }

        unsigned long pieceKB = BT_DEFAULT_PIECE_SIZE / 1024;
        if (argc == 6 && !parseNumber(argv[5], BT_MIN_PIECE_SIZE / 1024, BT_MAX_PIECE_SIZE / 1024, pieceKB))
        {
            std::cout << "Piece size must be between " << BT_MIN_PIECE_SIZE / 1024
                      << " and " << BT_MAX_PIECE_SIZE / 1024 << " KB\n";
            return 1;
        }

        TorrentInfo torrent;
        if (!torrent.createFromFile(argv[2], argv[3], (uint16_t)port, (uint32_t)(pieceKB * 1024)))
        {
            std::cout << "Create failed: " << torrent.getLastError() << "\n";
            return 1;
        }

        size_t pathLength = strlen(argv[2]);
        char* torrentPath = new char[pathLength + sizeof(".torrent")];
        memcpy(torrentPath, argv[2], pathLength);
        memcpy(torrentPath + pathLength, ".torrent", sizeof(".torrent"));

        bool saved = torrent.save(torrentPath);
        if (saved)
        {
            std::cout << "Created " << torrentPath << "\n\n";
            printTorrent(torrent);
        }
        else
        {
            std::cout << "Save failed: " << torrent.getLastError() << "\n";
        }

        delete[] torrentPath;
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
            std::cout << "Load failed: " << torrent.getLastError() << "\n";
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
            std::cout << "Load failed: " << torrent.getLastError() << "\n";
            return 1;
        }

        HANDLE file = CreateFileA(argv[3], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                  FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (file == INVALID_HANDLE_VALUE)
        {
            std::cout << "Cannot open " << argv[3] << "\n";
            return 1;
        }

        LARGE_INTEGER size;
        if (!GetFileSizeEx(file, &size) || (uint64_t)size.QuadPart != torrent.getFileSize())
        {
            std::cout << "File size does not match torrent (" << torrent.getFileSize() << " B)\n";
            CloseHandle(file);
            return 1;
        }

        uint8_t* buffer = new uint8_t[torrent.getPieceSize()];
        uint32_t good = 0;
        uint32_t badShown = 0;

        for (uint32_t i = 0; i < torrent.getPieceCount(); ++i)
        {
            uint32_t length = torrent.getPieceLength(i);
            uint32_t done = 0;
            while (done < length)
            {
                DWORD read = 0;
                if (!ReadFile(file, buffer + done, length - done, &read, NULL) || read == 0)
                    break;
                done += read;
            }

            if (done == length && torrent.verifyPiece(i, buffer, length))
                ++good;
            else if (badShown++ < 10)
                std::cout << "Piece " << i << " is BAD\n";
        }

        delete[] buffer;
        CloseHandle(file);

        std::cout << good << " / " << torrent.getPieceCount() << " pieces OK\n";
        return good == torrent.getPieceCount() ? 0 : 2;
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
