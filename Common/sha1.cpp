#include "pch.h"
#include "sha1.h"
#include <string.h>

#pragma comment(lib, "bcrypt.lib")

namespace
{
    // Opened once and shared by all threads (algorithm handles are thread safe).
    // InitOnceExecuteOnce guarantees that only one thread opens it.
    // Closed by Sha1::shutdown() at program exit.
    INIT_ONCE providerOnce = INIT_ONCE_STATIC_INIT;
    BCRYPT_ALG_HANDLE providerHandle = NULL;

    BOOL CALLBACK openProvider(PINIT_ONCE, PVOID, PVOID*)
    {
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&providerHandle, BCRYPT_SHA1_ALGORITHM, NULL, 0)))
            providerHandle = NULL;
        return TRUE;
    }

    BCRYPT_ALG_HANDLE provider()
    {
        InitOnceExecuteOnce(&providerOnce, openProvider, NULL, NULL);
        return providerHandle;
    }
}

Sha1::Sha1()
    : handle(NULL), finished(false)
{
    BCRYPT_ALG_HANDLE alg = provider();
    if (alg == NULL)
        return;

    // NULL hash object buffer: BCrypt allocates and frees it itself
    if (!BCRYPT_SUCCESS(BCryptCreateHash(alg, &handle, NULL, 0, NULL, 0, 0)))
        handle = NULL;
}

Sha1::~Sha1()
{
    if (handle != NULL)
        BCryptDestroyHash(handle);
}

bool Sha1::isValid() const
{
    return handle != NULL && !finished;
}

bool Sha1::update(const void* data, size_t length)
{
    if (!isValid())
        return false;

    const uint8_t* p = static_cast<const uint8_t*>(data);

    // BCryptHashData takes a ULONG length, so feed very large buffers in chunks
    while (length > 0)
    {
        ULONG chunk = length > 0x40000000 ? 0x40000000 : static_cast<ULONG>(length);
        if (!BCRYPT_SUCCESS(BCryptHashData(handle, const_cast<PUCHAR>(p), chunk, 0)))
            return false;
        p += chunk;
        length -= chunk;
    }
    return true;
}

bool Sha1::finish(uint8_t out[BT_HASH_SIZE])
{
    if (!isValid())
        return false;

    finished = true;
    return BCRYPT_SUCCESS(BCryptFinishHash(handle, out, BT_HASH_SIZE, 0));
}

bool Sha1::hash(const void* data, size_t length, uint8_t out[BT_HASH_SIZE])
{
    Sha1 sha;
    return sha.update(data, length) && sha.finish(out);
}

bool Sha1::equal(const uint8_t* a, const uint8_t* b)
{
    return memcmp(a, b, BT_HASH_SIZE) == 0;
}

void Sha1::toHex(const uint8_t* hash, char out[BT_HASH_SIZE * 2 + 1])
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < BT_HASH_SIZE; ++i)
    {
        out[i * 2] = digits[hash[i] >> 4];
        out[i * 2 + 1] = digits[hash[i] & 0x0F];
    }
    out[BT_HASH_SIZE * 2] = '\0';
}

void Sha1::shutdown()
{
    if (providerHandle != NULL)
    {
        BCryptCloseAlgorithmProvider(providerHandle, 0);
        providerHandle = NULL;
    }
}
