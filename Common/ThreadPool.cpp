#include "pch.h"
#include "ThreadPool.h"
#include <stdlib.h>

ThreadPool::ThreadPool(int count)
    : tasks(64), threads(nullptr), threadCount(0)
{
    if (count < 1)
        count = 1;

    threads = (HANDLE*)malloc(count * sizeof(HANDLE));
    if (threads == nullptr)
        return;

    for (int i = 0; i < count; ++i)
    {
        HANDLE h = CreateThread(NULL, 0, threadMain, this, 0, NULL);
        if (h != NULL)
            threads[threadCount++] = h;
    }
}

ThreadPool::~ThreadPool()
{
    shutdown();
    free(threads);
}

bool ThreadPool::submit(TaskFunc func, void* arg)
{
    if (func == nullptr || threadCount == 0)
        return false;

    Task task;
    task.func = func;
    task.arg = arg;
    return tasks.push(task);
}

void ThreadPool::shutdown()
{
    if (threadCount == 0)
        return;

    tasks.close();      // threads finish the queued tasks, then pop() returns false

    // WaitForMultipleObjects waits for at most MAXIMUM_WAIT_OBJECTS (64) handles at a time
    for (int start = 0; start < threadCount; start += MAXIMUM_WAIT_OBJECTS)
    {
        int n = threadCount - start;
        if (n > MAXIMUM_WAIT_OBJECTS)
            n = MAXIMUM_WAIT_OBJECTS;
        WaitForMultipleObjects((DWORD)n, threads + start, TRUE, INFINITE);
    }

    for (int i = 0; i < threadCount; ++i)
        CloseHandle(threads[i]);
    threadCount = 0;
}

int ThreadPool::getThreadCount() const
{
    return threadCount;
}

DWORD WINAPI ThreadPool::threadMain(LPVOID param)
{
    ThreadPool* pool = static_cast<ThreadPool*>(param);

    Task task;
    while (pool->tasks.pop(task))
        task.func(task.arg);
    return 0;
}
