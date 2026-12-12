#pragma once
#include <windows.h>
#include <limits.h>
#include "queue.h"

template <typename T>
class SafeQueue
{
public:
    SafeQueue();
    ~SafeQueue();

    SafeQueue(const SafeQueue&) = delete;
    SafeQueue& operator=(const SafeQueue&) = delete;
    SafeQueue(SafeQueue&&) = delete;
    SafeQueue& operator=(SafeQueue&&) = delete;

    bool enqueue(const T&);                       // false if the queue is closed
    bool dequeue(T&, DWORD timeoutMs = INFINITE);   // false: timeout or queue is closed
    bool tryDequeue(T&);                            // without waiting

    template <typename F>
    void drain(F func);                                 // drain the remaining and call func(item)

    void close();                                       // wake up all waiting in dequeue
    bool isClosed() const;

    size_t size() const;
    bool empty() const;

private:
    Queue<T> queue;
    mutable CRITICAL_SECTION cs;
    HANDLE itemsSemaphore;      // queue num of elements
    HANDLE closedEvent;         // manual-reset event
    bool closed;
};

// ---------- constructor / destructor ----------

template <typename T>
SafeQueue<T>::SafeQueue()
    : itemsSemaphore(NULL), closedEvent(NULL), closed(false)
{
    InitializeCriticalSection(&cs);
    itemsSemaphore = CreateSemaphore(NULL, 0, LONG_MAX, NULL);
    closedEvent = CreateEvent(NULL, TRUE, FALSE, NULL);    // TRUE = all threads
}

template <typename T>
SafeQueue<T>::~SafeQueue()
{
    CloseHandle(closedEvent);
    CloseHandle(itemsSemaphore);
    DeleteCriticalSection(&cs);
}

// ---------- enqueue / dequeue ----------

template <typename T>
bool SafeQueue<T>::enqueue(const T& value)
{
    EnterCriticalSection(&cs);
    if (closed)
    {
        LeaveCriticalSection(&cs);
        return false;
    }
    queue.enqueue(value);
    LeaveCriticalSection(&cs);

    ReleaseSemaphore(itemsSemaphore, 1, NULL);
    return true;
}

template <typename T>
bool SafeQueue<T>::dequeue(T& out, DWORD timeoutMs)
{
    HANDLE handles[2] = { closedEvent, itemsSemaphore };

    DWORD result = WaitForMultipleObjects(2, handles, FALSE, timeoutMs);
    if (result != WAIT_OBJECT_0 + 1)
        return false;

    EnterCriticalSection(&cs);
    bool ok = queue.dequeue(out);
    LeaveCriticalSection(&cs);
    return ok;
}

template <typename T>
bool SafeQueue<T>::tryDequeue(T& out)
{
    return dequeue(out, 0);
}

// ---------- draining ----------

template <typename T>
template <typename F>
void SafeQueue<T>::drain(F func)
{
    EnterCriticalSection(&cs);
    T item;
    while (queue.dequeue(item))
    {
        WaitForSingleObject(itemsSemaphore, 0);
        func(item);
    }
    LeaveCriticalSection(&cs);
}

template <typename T>
void SafeQueue<T>::close()
{
    EnterCriticalSection(&cs);
    closed = true;
    LeaveCriticalSection(&cs);

    SetEvent(closedEvent);
}

template <typename T>
bool SafeQueue<T>::isClosed() const
{
    EnterCriticalSection(&cs);
    bool c = closed;
    LeaveCriticalSection(&cs);
    return c;
}

// ---------- state ----------

template <typename T>
size_t SafeQueue<T>::size() const
{
    EnterCriticalSection(&cs);
    size_t s = queue.size();
    LeaveCriticalSection(&cs);
    return s;
}

template <typename T>
bool SafeQueue<T>::empty() const
{
    EnterCriticalSection(&cs);
    bool e = queue.empty();
    LeaveCriticalSection(&cs);
    return e;
}