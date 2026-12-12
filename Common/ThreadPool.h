#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "RingBuffer.h"

typedef void (*TaskFunc)(void* arg);

// Fixed number of threads that take tasks from a shared queue
// (tracker request handling, download workers, upload workers).
//
// shutdown(): no new tasks are accepted, tasks already in the queue are still
// executed, then every thread is waited for (WaitForMultipleObjects) and closed.
// A task that runs for a long time must watch its own stop signal, shutdown()
// waits for it.
class ThreadPool
{
public:
    explicit ThreadPool(int threadCount);
    ~ThreadPool();                          // calls shutdown()

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    bool submit(TaskFunc func, void* arg);  // false after shutdown()
    void shutdown();

    int getThreadCount() const;

private:
    struct Task
    {
        TaskFunc func;
        void*    arg;
    };

    static DWORD WINAPI threadMain(LPVOID param);

    RingBuffer<Task> tasks;
    HANDLE* threads;
    int threadCount;
};
