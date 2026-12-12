#pragma once
#include <windows.h>
#include <stddef.h>
#include <limits.h>

// Expandable circular buffer for passing items between threads
// (tracker: received requests; peer: verified pieces -> TW).
//
// - push() never waits: when the buffer is full it doubles its capacity.
// - pop() waits on a semaphore that counts the items in the buffer.
// - close() signals an event: push() starts returning false, pop() still
//   returns the remaining items and returns false once the buffer is empty.
//   This is how the consumer thread knows it should finish.
//
// T must be default constructible and copyable (use small structs or pointers).
template <typename T>
class RingBuffer
{
public:
    explicit RingBuffer(size_t initialCapacity = 64);
    ~RingBuffer();

    RingBuffer(const RingBuffer&) = delete;
    RingBuffer& operator=(const RingBuffer&) = delete;

    bool push(const T& item);                               // false: closed
    bool pop(T& out, DWORD timeoutMs = INFINITE);           // false: timeout, or closed and empty
    bool tryPop(T& out);                                    // without waiting

    void close();
    bool isClosed() const;

    size_t size() const;
    size_t capacity() const;

private:
    void grow();            // called under lock

    T* items;
    size_t cap;
    size_t head;            // index of the oldest item
    size_t count;
    bool closed;

    mutable CRITICAL_SECTION cs;
    HANDLE itemsSemaphore;  // counts items that can be popped
    HANDLE closedEvent;     // manual reset, set by close()
};

// ---------- constructor / destructor ----------

template <typename T>
RingBuffer<T>::RingBuffer(size_t initialCapacity)
    : items(nullptr), cap(initialCapacity > 0 ? initialCapacity : 1), head(0), count(0), closed(false)
{
    InitializeCriticalSection(&cs);
    itemsSemaphore = CreateSemaphore(NULL, 0, LONG_MAX, NULL);
    closedEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    items = new T[cap];
}

template <typename T>
RingBuffer<T>::~RingBuffer()
{
    delete[] items;
    CloseHandle(closedEvent);
    CloseHandle(itemsSemaphore);
    DeleteCriticalSection(&cs);
}

// ---------- growing ----------

template <typename T>
void RingBuffer<T>::grow()
{
    size_t newCap = cap * 2;
    T* bigger = new T[newCap];

    // copy in order, so the oldest item ends up at index 0
    for (size_t i = 0; i < count; ++i)
        bigger[i] = items[(head + i) % cap];

    delete[] items;
    items = bigger;
    cap = newCap;
    head = 0;
}

// ---------- push / pop ----------

template <typename T>
bool RingBuffer<T>::push(const T& item)
{
    EnterCriticalSection(&cs);
    if (closed)
    {
        LeaveCriticalSection(&cs);
        return false;
    }

    if (count == cap)
        grow();

    items[(head + count) % cap] = item;
    ++count;
    LeaveCriticalSection(&cs);

    ReleaseSemaphore(itemsSemaphore, 1, NULL);      // one more item to pop
    return true;
}

template <typename T>
bool RingBuffer<T>::pop(T& out, DWORD timeoutMs)
{
    // semaphore first: when both are signaled, WaitForMultipleObjects returns
    // the lowest index, so remaining items are still taken after close()
    HANDLE handles[2] = { itemsSemaphore, closedEvent };

    DWORD result = WaitForMultipleObjects(2, handles, FALSE, timeoutMs);
    if (result != WAIT_OBJECT_0)
        return false;                               // closed and empty, or timeout

    EnterCriticalSection(&cs);
    out = items[head];
    head = (head + 1) % cap;
    --count;
    LeaveCriticalSection(&cs);
    return true;
}

template <typename T>
bool RingBuffer<T>::tryPop(T& out)
{
    return pop(out, 0);
}

// ---------- closing ----------

template <typename T>
void RingBuffer<T>::close()
{
    EnterCriticalSection(&cs);
    closed = true;
    LeaveCriticalSection(&cs);

    SetEvent(closedEvent);
}

template <typename T>
bool RingBuffer<T>::isClosed() const
{
    EnterCriticalSection(&cs);
    bool c = closed;
    LeaveCriticalSection(&cs);
    return c;
}

// ---------- state ----------

template <typename T>
size_t RingBuffer<T>::size() const
{
    EnterCriticalSection(&cs);
    size_t s = count;
    LeaveCriticalSection(&cs);
    return s;
}

template <typename T>
size_t RingBuffer<T>::capacity() const
{
    EnterCriticalSection(&cs);
    size_t c = cap;
    LeaveCriticalSection(&cs);
    return c;
}
