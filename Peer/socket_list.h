#pragma once
#include "net.h"
#include <stdlib.h>

// Sockets currently used by worker threads. On shutdown, shutdownAll() wakes
// every worker that is blocked in recv/send; the worker itself then calls
// closesocket and remove(), so a socket is never closed twice.
class SocketList
{
public:
    explicit SocketList(int capacity)
        : sockets((SOCKET*)malloc(capacity * sizeof(SOCKET))), cap(sockets ? capacity : 0), count(0), stopped(false)
    {
        InitializeCriticalSection(&cs);
    }

    ~SocketList()
    {
        free(sockets);
        DeleteCriticalSection(&cs);
    }

    SocketList(const SocketList&) = delete;
    SocketList& operator=(const SocketList&) = delete;

    // false if the list is full or already shut down (caller closes the socket)
    bool add(SOCKET s)
    {
        EnterCriticalSection(&cs);
        bool ok = !stopped && count < cap;
        if (ok)
            sockets[count++] = s;
        LeaveCriticalSection(&cs);
        return ok;
    }

    void remove(SOCKET s)
    {
        EnterCriticalSection(&cs);
        for (int i = 0; i < count; ++i)
        {
            if (sockets[i] == s)
            {
                sockets[i] = sockets[--count];
                break;
            }
        }
        LeaveCriticalSection(&cs);
    }

    int size() const
    {
        EnterCriticalSection(&cs);
        int n = count;
        LeaveCriticalSection(&cs);
        return n;
    }

    void shutdownAll()
    {
        EnterCriticalSection(&cs);
        stopped = true;
        for (int i = 0; i < count; ++i)
            shutdown(sockets[i], SD_BOTH);
        LeaveCriticalSection(&cs);
    }

private:
    SOCKET* sockets;
    int cap;
    int count;
    bool stopped;
    mutable CRITICAL_SECTION cs;
};
