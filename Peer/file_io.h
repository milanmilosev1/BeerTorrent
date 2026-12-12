#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <string.h>

// Read / write at an absolute offset. OVERLAPPED on a normal (synchronous)
// handle only carries the position, so several threads can use their own
// handles on the same file without seeking.

inline bool File_ReadAt(HANDLE file, uint64_t offset, void* buffer, uint32_t length)
{
    uint8_t* p = static_cast<uint8_t*>(buffer);
    while (length > 0)
    {
        OVERLAPPED position;
        memset(&position, 0, sizeof(position));
        position.Offset = (DWORD)(offset & 0xFFFFFFFF);
        position.OffsetHigh = (DWORD)(offset >> 32);

        DWORD done = 0;
        if (!ReadFile(file, p, length, &done, &position) || done == 0)
            return false;
        offset += done;
        p += done;
        length -= done;
    }
    return true;
}

inline bool File_WriteAt(HANDLE file, uint64_t offset, const void* buffer, uint32_t length)
{
    const uint8_t* p = static_cast<const uint8_t*>(buffer);
    while (length > 0)
    {
        OVERLAPPED position;
        memset(&position, 0, sizeof(position));
        position.Offset = (DWORD)(offset & 0xFFFFFFFF);
        position.OffsetHigh = (DWORD)(offset >> 32);

        DWORD done = 0;
        if (!WriteFile(file, p, length, &done, &position) || done == 0)
            return false;
        offset += done;
        p += done;
        length -= done;
    }
    return true;
}
