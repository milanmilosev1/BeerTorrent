#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#include "protocol.h"
#include "net.h"

// Stress test 1: many simulated peers on one tracker.
//
// Every peer is a thread with its own connection:
//     REGISTER -> (ANNOUNCE + GET_PEERS) every interval -> UNREGISTER
// All peers start at the same moment and share one torrent, which gives the
// tracker the longest peer lists and the most threads waiting for the same lock.

namespace
{
    const int      MAX_PEERS = 2000;
    const uint32_t PIECE_COUNT = 2000;              // 500 MB file with 256 KB pieces
    const DWORD    CONNECT_TIMEOUT_MS = 5000;
    const DWORD    REPLY_TIMEOUT_MS = 10000;
    const uint16_t FIRST_PEER_PORT = 20000;         // never opened, only different for every peer
    const SIZE_T   THREAD_STACK_SIZE = 256 * 1024;

    void printUsage()
    {
        printf("Usage:\n"
               "  TrackerStress.exe <tracker_ip:port> <peers> [--seconds N] [--interval MS]\n"
               "      peers:      1..%d simulated peers\n"
               "      --seconds:  how long they send requests (default 10)\n"
               "      --interval: ANNOUNCE and GET_PEERS every MS milliseconds (default 100)\n", MAX_PEERS);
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

    // ---------- shared by all peers ----------

    struct Test
    {
        PeerInfo  tracker;
        uint8_t   infoHash[BT_HASH_SIZE];
        DWORD     durationMs;
        DWORD     intervalMs;
        HANDLE    startEvent;           // manual reset: all peers start together
        ULONGLONG startTime;            // set before startEvent
        double    ticksPerMs;           // QueryPerformanceCounter
    };

    struct PeerResult
    {
        uint32_t requests;              // answered (UNREGISTER: processed by the tracker)
        uint32_t replies;               // measured reply times
        double   replyMsSum;
        double   replyMsMax;
        bool     connectError;
        bool     replyError;            // no reply, or a wrong one; the peer then stops
    };

    struct SimulatedPeer
    {
        const Test* test;
        int         number;
        PeerResult  result;             // written by the peer's thread, read after it ends
    };

    // ---------- one peer ----------

    // Number of peers in the list must fit the length of the message, and the
    // tracker must not send us our own address.
    bool isValidPeerList(const uint8_t* body, uint32_t length, uint16_t ownPort)
    {
        if (length < sizeof(PeerListHeader))
            return false;
        const PeerListHeader* header = (const PeerListHeader*)body;
        uint32_t count = ntohs(header->count);
        uint32_t entrySize = (uint32_t)sizeof(PeerInfo) + BT_BITFIELD_SIZE(PIECE_COUNT);
        if (count > BT_MAX_PEERS_IN_LIST || ntohl(header->bitfieldLength) != BT_BITFIELD_SIZE(PIECE_COUNT) ||
            length != sizeof(PeerListHeader) + count * entrySize)
            return false;

        for (uint32_t i = 0; i < count; ++i)
        {
            const PeerInfo* info = (const PeerInfo*)(body + sizeof(PeerListHeader) + i * entrySize);
            if (ntohs(info->port) == ownPort)
                return false;
        }
        return true;
    }

    // Sends a request, waits for the reply and measures the time between them.
    bool request(const Test& test, SOCKET s, uint8_t type, const void* message, uint32_t length,
                 uint8_t replyType, uint16_t ownPort, PeerResult& result)
    {
        LARGE_INTEGER before, after;
        QueryPerformanceCounter(&before);

        MsgHeader header;
        uint8_t* body = nullptr;
        uint32_t maxBody = (uint32_t)(sizeof(PeerListHeader) +
                           BT_MAX_PEERS_IN_LIST * (sizeof(PeerInfo) + BT_BITFIELD_SIZE(PIECE_COUNT)));
        bool ok = Net_SendMessage(s, type, message, length) &&
                  Net_RecvMessage(s, header, &body, maxBody);
        QueryPerformanceCounter(&after);

        ok = ok && header.type == replyType && isValidPeerList(body, header.length, ownPort);
        free(body);
        if (!ok)
            return false;

        double ms = (double)(after.QuadPart - before.QuadPart) / test.ticksPerMs;
        ++result.requests;
        ++result.replies;
        result.replyMsSum += ms;
        if (ms > result.replyMsMax)
            result.replyMsMax = ms;
        return true;
    }

    // false: the tracker did not answer
    bool talkToTracker(const SimulatedPeer& peer, SOCKET s, PeerResult& result)
    {
        const Test& test = *peer.test;
        uint16_t port = (uint16_t)(FIRST_PEER_PORT + peer.number);

        // ---- REGISTER ----
        uint8_t registerBody[sizeof(RegisterMsg) + (PIECE_COUNT + 7) / 8] = {};     // no pieces
        RegisterMsg* message = (RegisterMsg*)registerBody;
        memcpy(message->infoHash, test.infoHash, BT_HASH_SIZE);
        memcpy(message->peerId, "-ST0001-", 8);
        memcpy(message->peerId + 8, &peer.number, sizeof(peer.number));
        message->ip = 0;                            // the tracker uses the address it sees
        message->port = htons(port);
        if (!request(test, s, MSG_REGISTER, registerBody, sizeof(registerBody), MSG_REGISTER_OK, port, result))
            return false;

        // the same body for ANNOUNCE, GET_PEERS and UNREGISTER
        TrackerPeerMsg id;
        memcpy(id.infoHash, message->infoHash, BT_HASH_SIZE);
        memcpy(id.peerId, message->peerId, BT_PEER_ID_SIZE);

        // ---- ANNOUNCE + GET_PEERS ----
        ULONGLONG next = test.startTime;
        ULONGLONG end = test.startTime + test.durationMs;
        for (;;)
        {
            if (!request(test, s, MSG_ANNOUNCE, &id, sizeof(id), MSG_PEER_LIST, port, result) ||
                !request(test, s, MSG_GET_PEERS, &id, sizeof(id), MSG_PEER_LIST, port, result))
                return false;

            // fixed schedule, so the load does not drop when the replies are slow
            next += test.intervalMs;
            if (next >= end)
                break;
            ULONGLONG now = GetTickCount64();
            if (now < next)
                Sleep((DWORD)(next - now));
        }

        // ---- UNREGISTER ----
        // It has no reply, but the tracker closes the connection only after it has
        // processed everything we sent, so the end of the stream confirms it.
        char unexpected;
        if (!Net_SendMessage(s, MSG_UNREGISTER, &id, sizeof(id)) ||
            shutdown(s, SD_SEND) != 0 || recv(s, &unexpected, 1, 0) != 0)
            return false;
        ++result.requests;
        return true;
    }

    DWORD WINAPI peerThread(LPVOID param)
    {
        SimulatedPeer* peer = static_cast<SimulatedPeer*>(param);
        WaitForSingleObject(peer->test->startEvent, INFINITE);

        SOCKET s = Net_Connect(peer->test->tracker, CONNECT_TIMEOUT_MS);
        if (s == INVALID_SOCKET)
        {
            peer->result.connectError = true;
            return 0;
        }
        DWORD timeout = REPLY_TIMEOUT_MS;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

        peer->result.replyError = !talkToTracker(*peer, s, peer->result);
        closesocket(s);
        return 0;
    }

    // ---------- whole test ----------

    int runTest(Test& test, int peerCount)
    {
        SimulatedPeer* peers = (SimulatedPeer*)calloc(peerCount, sizeof(SimulatedPeer));
        HANDLE* threads = (HANDLE*)calloc(peerCount, sizeof(HANDLE));
        test.startEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
        if (peers == nullptr || threads == nullptr || test.startEvent == NULL)
        {
            printf("Out of resources\n");
            free(peers);
            free(threads);
            if (test.startEvent != NULL)
                CloseHandle(test.startEvent);
            return 1;
        }

        // a new torrent for every run, so it does not see peers of an earlier run
        LARGE_INTEGER counter;
        QueryPerformanceFrequency(&counter);
        test.ticksPerMs = counter.QuadPart / 1000.0;
        QueryPerformanceCounter(&counter);
        DWORD processId = GetCurrentProcessId();
        memset(test.infoHash, 0, BT_HASH_SIZE);
        memcpy(test.infoHash, &counter, sizeof(counter));
        memcpy(test.infoHash + sizeof(counter), &processId, sizeof(processId));

        int started = 0;
        for (int i = 0; i < peerCount; ++i)
        {
            peers[started].test = &test;
            peers[started].number = started;
            threads[started] = CreateThread(NULL, THREAD_STACK_SIZE, peerThread, &peers[started],
                                            STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
            if (threads[started] != NULL)
                ++started;
        }

        test.startTime = GetTickCount64();
        SetEvent(test.startEvent);
        for (int i = 0; i < started; ++i)
        {
            WaitForSingleObject(threads[i], INFINITE);
            CloseHandle(threads[i]);
        }
        double seconds = (GetTickCount64() - test.startTime) / 1000.0;

        uint64_t requests = 0, replies = 0;
        double replyMsSum = 0, replyMsMax = 0;
        uint32_t connectErrors = (uint32_t)(peerCount - started);       // a thread could not be created
        uint32_t replyErrors = 0;
        for (int i = 0; i < started; ++i)
        {
            const PeerResult& r = peers[i].result;
            requests += r.requests;
            replies += r.replies;
            replyMsSum += r.replyMsSum;
            if (r.replyMsMax > replyMsMax)
                replyMsMax = r.replyMsMax;
            connectErrors += r.connectError ? 1 : 0;
            replyErrors += r.replyError ? 1 : 0;
        }
        double requestsPerSecond = seconds > 0 ? requests / seconds : 0.0;
        double replyMsAverage = replies > 0 ? replyMsSum / replies : 0.0;

        printf("Peers:            %d\n", peerCount);
        printf("Time:             %.2f s\n", seconds);
        printf("Requests:         %llu (%.1f per second)\n", (unsigned long long)requests, requestsPerSecond);
        printf("Reply time:       average %.3f ms, longest %.3f ms\n", replyMsAverage, replyMsMax);
        printf("Connect errors:   %u\n", (unsigned)connectErrors);
        printf("Without reply:    %u\n", (unsigned)replyErrors);
        printf("RESULT peers=%d requests=%llu requests_per_s=%.1f avg_ms=%.3f max_ms=%.3f connect_errors=%u reply_errors=%u\n",
               peerCount, (unsigned long long)requests, requestsPerSecond, replyMsAverage, replyMsMax,
               (unsigned)connectErrors, (unsigned)replyErrors);

        CloseHandle(test.startEvent);
        free(threads);
        free(peers);
        return connectErrors + replyErrors == 0 ? 0 : 2;
    }
}

int main(int argc, char* argv[])
{
#ifdef _DEBUG
    // memory leak test: unfreed CRT blocks are printed at exit to the Output window
    // (when started from Visual Studio) and to stderr
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG | _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
#endif

    Test test = {};
    unsigned long peers = 0, seconds = 10, interval = 100;
    bool ok = argc >= 3 && parseNumber(argv[2], 1, MAX_PEERS, peers);
    for (int i = 3; ok && i < argc; i += 2)
    {
        if (i + 1 < argc && strcmp(argv[i], "--seconds") == 0)
            ok = parseNumber(argv[i + 1], 1, 3600, seconds);
        else if (i + 1 < argc && strcmp(argv[i], "--interval") == 0)
            ok = parseNumber(argv[i + 1], 1, 60000, interval);
        else
            ok = false;
    }
    if (!ok)
    {
        printUsage();
        return 1;
    }

    if (!Net_Init())
    {
        printf("WSAStartup failed\n");
        return 1;
    }

    int result = 1;
    if (!Net_ParseAddress(argv[1], test.tracker))
        printf("Invalid tracker address: %s\n", argv[1]);
    else
    {
        test.durationMs = (DWORD)seconds * 1000;
        test.intervalMs = (DWORD)interval;
        result = runTest(test, (int)peers);
    }

    Net_Cleanup();
    return result;
}
