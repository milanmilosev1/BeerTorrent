#pragma once

typedef void (*TaskFunc)(void* arg);

class ThreadPool
{
public:
    explicit ThreadPool(int threadCount);
    ~ThreadPool();
    void submit(TaskFunc func, void* arg);
    void shutdown();
};