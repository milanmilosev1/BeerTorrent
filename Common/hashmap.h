#pragma once
#include <cstdint>
#include <cstring>

template <typename T>
class HashMap
{
private:
    static constexpr auto FNV_1A_OFFSET_BASIS = 2166136261U;
    static constexpr auto FNV_1A_PRIME_MULTIPLICATOR = 16777619u;
    static constexpr auto DEFAULT_BUCKET_COUNT = 16;

public:
    static constexpr auto MAX_KEY_LENGTH = 20;

private:
    struct Record
    {
        uint8_t key[MAX_KEY_LENGTH];
        T value;
        Record* next;

        Record(const uint8_t* k, const T& v) : value(v), next(nullptr)
        {
            memcpy(key, k, MAX_KEY_LENGTH);
        }
    };

    Record** buckets;
    size_t bucketCount;
    size_t count;

public:
    HashMap(size_t);

    ~HashMap();
    HashMap(const HashMap&);
    HashMap& operator=(const HashMap&);

    bool put(const uint8_t*, const T&);
    bool get(const uint8_t*, T&);
    T* find(const uint8_t*);
    bool remove(const uint8_t*);
    void clear();

    template <typename F>
    void for_each(F);

    size_t size() const;
    bool empty() const;

private:
    static uint32_t hash(const uint8_t*);     // FNV-1a hash function
    size_t indexOf(const uint8_t*) const;
    void rehash(size_t);    // we need this method for adding more buckets to keep chains small (load factor > 0.75)
};

template <typename T>
HashMap<T>::HashMap(size_t initialBuckets)
    : buckets(nullptr), bucketCount(initialBuckets > 0 ? initialBuckets : DEFAULT_BUCKET_COUNT), count(0)
{
    buckets = new Record * [bucketCount]();
}

template <typename T>
HashMap<T>::~HashMap()
{
    clear();
    delete[] buckets;
}

// ---------- copy constructor/operator ----------

template <typename T>
HashMap<T>::HashMap(const HashMap& other)
    : buckets(new Record* [other.bucketCount]()), bucketCount(other.bucketCount), count(other.count)
{
    for (size_t i = 0; i < bucketCount; ++i)
    {
        Record* tail = nullptr;
        for (Record* r = other.buckets[i]; r != nullptr; r = r->next)
        {
            Record* copy = new Record(r->key, r->value);
            if (tail == nullptr) 
                buckets[i] = copy;
            else                 
                tail->next = copy;
            
            tail = copy;
        }
    }
}

template <typename T>
HashMap<T>& HashMap<T>::operator=(const HashMap& other)
{
    if (this != &other)
    {
        HashMap tmp(other);

        Record** b = buckets;
        buckets = tmp.buckets;
        tmp.buckets = b;

        size_t bc = bucketCount;
        bucketCount = tmp.bucketCount;
        tmp.bucketCount = bc;

        size_t c = count;
        count = tmp.count;
        tmp.count = c;
    }
    return *this;
}

// ---------- operations ----------

template <typename T>
bool HashMap<T>::put(const uint8_t* key, const T& value)
{
    if (find(key) != nullptr)
        return false;

    if ((count + 1) * 4 > bucketCount * 3)     // load factor > 0.75
        rehash(bucketCount * 2);

    size_t i = indexOf(key);
    Record* r = new Record(key, value);
    r->next = buckets[i];
    buckets[i] = r;
    ++count;
    return true;
}

template <typename T>
T* HashMap<T>::find(const uint8_t* key)
{
    for (Record* r = buckets[indexOf(key)]; r != nullptr; r = r->next)
    {
        if (memcmp(r->key, key, MAX_KEY_LENGTH) == 0)
            return &r->value;
    }
    return nullptr;
}

template <typename T>
bool HashMap<T>::get(const uint8_t* key, T& out)
{
    T* v = find(key);
    if (v == nullptr)
        return false;
    out = *v;
    return true;
}

template <typename T>
bool HashMap<T>::remove(const uint8_t* key)
{
    size_t i = indexOf(key);
    Record* prev = nullptr;
    Record* curr = buckets[i];

    while (curr != nullptr)
    {
        if (memcmp(curr->key, key, MAX_KEY_LENGTH) == 0)
        {
            if (prev == nullptr) buckets[i] = curr->next;
            else                 prev->next = curr->next;
            delete curr;
            --count;
            return true;
        }
        prev = curr;
        curr = curr->next;
    }
    return false;
}

template <typename T>
void HashMap<T>::clear()
{
    for (size_t i = 0; i < bucketCount; ++i)
    {
        Record* r = buckets[i];
        while (r != nullptr)
        {
            Record* next = r->next;
            delete r;
            r = next;
        }
        buckets[i] = nullptr;
    }
    count = 0;
}

template <typename T>
template <typename F>
void HashMap<T>::for_each(F func)              // func(const uint8_t* key, T& value)
{
    for (size_t i = 0; i < bucketCount; ++i)
        for (Record* r = buckets[i]; r != nullptr; r = r->next)
            func(r->key, r->value);
}

template <typename T>
size_t HashMap<T>::size() const { return count; }

template <typename T>
bool HashMap<T>::empty() const { return count == 0; }

// ---------- private methods ----------

template <typename T>
uint32_t HashMap<T>::hash(const uint8_t* key)
{
    uint32_t h = FNV_1A_OFFSET_BASIS;
    for (int i = 0; i < MAX_KEY_LENGTH; ++i)
    {
        h ^= key[i];
        h *= FNV_1A_PRIME_MULTIPLICATOR;
    }
    return h;
}

template <typename T>
size_t HashMap<T>::indexOf(const uint8_t* key) const
{ 
    return hash(key) % bucketCount; 
}

template <typename T>
void HashMap<T>::rehash(size_t newBucketCount)
{
    Record** oldBuckets = buckets;
    size_t oldCount = bucketCount;

    buckets = new Record * [newBucketCount]();
    bucketCount = newBucketCount;

    for (size_t i = 0; i < oldCount; ++i)
    {
        Record* r = oldBuckets[i];
        while (r != nullptr)
        {
            Record* next = r->next;
            size_t j = indexOf(r->key);
            r->next = buckets[j];
            buckets[j] = r;
            r = next;
        }
    }
    delete[] oldBuckets;
}
