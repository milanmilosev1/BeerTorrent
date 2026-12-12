#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

// SHA-1 over Windows CNG (BCrypt).
//
// One-shot:
//     uint8_t h[BT_HASH_SIZE];
//     Sha1::hash(data, length, h);
//
// Incremental:
//     Sha1 sha;
//     sha.update(part1, n1);
//     sha.update(part2, n2);
//     sha.finish(h);
//
// A Sha1 object must not be shared between threads; create one per thread.
// Sha1::hash() is safe to call from any thread.
class Sha1
{
public:
    Sha1();
    ~Sha1();

    Sha1(const Sha1&) = delete;
    Sha1& operator=(const Sha1&) = delete;

    bool isValid() const;                               // false if BCrypt failed to initialize
    bool update(const void* data, size_t length);
    bool finish(uint8_t out[BT_HASH_SIZE]);             // object cannot be used after finish

    static bool hash(const void* data, size_t length, uint8_t out[BT_HASH_SIZE]);
    static bool equal(const uint8_t* a, const uint8_t* b);
    static void toHex(const uint8_t* hash, char out[BT_HASH_SIZE * 2 + 1]);

    // Closes the shared BCrypt provider. Call once, at the very end of main,
    // after all threads are stopped; SHA-1 cannot be used after that.
    static void shutdown();

private:
    BCRYPT_HASH_HANDLE handle;
    bool finished;
};
