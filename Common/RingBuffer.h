#pragma once
#include <windows.h>

template <typename T>
class RingBuffer
{
public:
    explicit RingBuffer(size_t initialCapacity = 64);
    ~RingBuffer();
    void push(const T& item);
    bool pop(T& out, DWORD timeoutMs = INFINITE);     
    size_t size() const;
};