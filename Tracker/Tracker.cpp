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
#include "peer_registry.h"
#include "selftest.h"
#include "tracker_server.h"
#include <conio.h>

namespace
{
    void printUsage()
    {
        printf("Usage:\n"
               "  Tracker.exe run [port] [--seconds N] [--timeout N]\n"
               "      starts the tracker (default port %d)\n"
               "      --seconds: exit after N seconds (for test scripts)\n"
               "      --timeout: remove peers that are silent for N seconds (default %d)\n"
               "      stop with q or Ctrl+C\n"
               "  Tracker.exe selftest\n"
               "      local test of the peer registry (no network)\n",
               BT_DEFAULT_TRACKER_PORT, BT_PEER_TIMEOUT_MS / 1000);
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

    HANDLE g_stopEvent = NULL;

    BOOL WINAPI onConsoleCtrl(DWORD)
    {
        SetEvent(g_stopEvent);              // Ctrl+C: regular shutdown, not process kill
        return TRUE;
    }

    // Runs until q, Ctrl+C or the time limit, prints statistics every second.
    void waitForStop(const PeerRegistry& registry, const TrackerServer& server, unsigned long seconds)
    {
        ULONGLONG startTime = GetTickCount64();
        ULONGLONG lastPrint = startTime;

        while (WaitForSingleObject(g_stopEvent, 100) == WAIT_TIMEOUT)
        {
            if (_kbhit() && _getch() == 'q')
                break;

            ULONGLONG now = GetTickCount64();
            if (seconds != 0 && now - startTime >= (ULONGLONG)seconds * 1000)
                break;

            if (now - lastPrint >= 1000)
            {
                lastPrint = now;
                printf("[%7.1f s] %u torrents | %u peers | %u connections | %u requests | %u errors\n",
                       (now - startTime) / 1000.0,
                       (unsigned)registry.getTorrentCount(), (unsigned)registry.getPeerCount(),
                       (unsigned)server.getConnectionCount(), (unsigned)server.getRequestCount(),
                       (unsigned)server.getErrorCount());
                fflush(stdout);
            }
        }
    }

    int cmdRun(int argc, char* argv[])
    {
        unsigned long port = BT_DEFAULT_TRACKER_PORT;
        unsigned long seconds = 0;          // 0 = run until stopped
        unsigned long timeout = BT_PEER_TIMEOUT_MS / 1000;
        bool portGiven = false;

        for (int i = 2; i < argc; ++i)
        {
            if (strcmp(argv[i], "--seconds") == 0)
            {
                if (i + 1 >= argc || !parseNumber(argv[i + 1], 1, 86400, seconds))
                {
                    printf("--seconds needs a number between 1 and 86400\n");
                    return 1;
                }
                ++i;
            }
            else if (strcmp(argv[i], "--timeout") == 0)
            {
                if (i + 1 >= argc || !parseNumber(argv[i + 1], 1, 3600, timeout))
                {
                    printf("--timeout needs a number between 1 and 3600\n");
                    return 1;
                }
                ++i;
            }
            else if (!portGiven && parseNumber(argv[i], 1, 65535, port))
                portGiven = true;
            else
            {
                printf("Invalid argument: %s\n", argv[i]);
                return 1;
            }
        }

        if (!Net_Init())
        {
            printf("WSAStartup failed\n");
            return 1;
        }

        int result = 1;
        g_stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
        {
            PeerRegistry registry;              // must outlive the server
            TrackerServer server;
            if (g_stopEvent == NULL)
                printf("CreateEvent failed\n");
            else if (!server.start(registry, (uint16_t)port, BT_TRACKER_WORKERS, (DWORD)timeout * 1000))
                printf("Cannot listen on port %lu\n", port);
            else
            {
                SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
                printf("Tracker on port %lu. Stop with q or Ctrl+C.\n", port);
                fflush(stdout);

                waitForStop(registry, server, seconds);

                printf("Stopping...\n");
                fflush(stdout);
                server.stop();
                SetConsoleCtrlHandler(onConsoleCtrl, FALSE);

                // every request is processed now; peers that did not send UNREGISTER are still here
                printf("RESULT torrents=%u peers=%u requests=%u errors=%u\n",
                       (unsigned)registry.getTorrentCount(), (unsigned)registry.getPeerCount(),
                       (unsigned)server.getRequestCount(), (unsigned)server.getErrorCount());
                result = 0;
            }
        }

        if (g_stopEvent != NULL)
        {
            CloseHandle(g_stopEvent);
            g_stopEvent = NULL;
        }
        Net_Cleanup();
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

    if (argc >= 2 && strcmp(argv[1], "run") == 0)
        return cmdRun(argc, argv);
    if (argc == 2 && strcmp(argv[1], "selftest") == 0)
        return runSelfTest() ? 0 : 1;

    printUsage();
    return 1;
}
