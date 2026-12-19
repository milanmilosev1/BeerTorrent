#include "selftest.h"
#include "net.h"
#include "peer_registry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Reports the failed condition and continues, so one run shows every problem.
#define CHECK(condition) check((condition), #condition, __LINE__)

namespace
{
    const uint32_t  BITFIELD_LENGTH = 2;            // torrent with up to 16 pieces
    const ULONGLONG START_TIME = 1000;

    int failures = 0;                               // in the current test

    void check(bool ok, const char* condition, int line)
    {
        if (ok)
            return;
        ++failures;
        printf("    FAILED (selftest.cpp:%d): %s\n", line, condition);
    }

    // infoHash or peerId made from a number
    struct Id
    {
        uint8_t bytes[BT_HASH_SIZE];

        explicit Id(uint32_t number)
        {
            memset(bytes, 0, sizeof(bytes));
            memcpy(bytes, &number, sizeof(number));
        }
    };

    PeerInfo makeAddress(uint16_t port)
    {
        PeerInfo address;
        address.ip = htonl(INADDR_LOOPBACK);
        address.port = htons(port);
        return address;
    }

    // registers a peer without pieces
    bool addPeer(PeerRegistry& registry, const Id& torrent, const Id& peer, uint16_t port,
                 ULONGLONG now = START_TIME)
    {
        uint8_t bitfield[BITFIELD_LENGTH] = {};
        return registry.registerPeer(torrent.bytes, peer.bytes, makeAddress(port),
                                     bitfield, BITFIELD_LENGTH, now);
    }

    // number of peers in the list, -1 if the peer is unknown or the length is wrong
    int readCount(bool ok, uint8_t* body, uint32_t length)
    {
        int count = -1;
        if (ok)
        {
            const PeerListHeader* header = (const PeerListHeader*)body;
            int n = ntohs(header->count);
            if (ntohl(header->bitfieldLength) == BITFIELD_LENGTH &&
                length == sizeof(PeerListHeader) + n * (sizeof(PeerInfo) + BITFIELD_LENGTH))
                count = n;
        }
        free(body);
        return count;
    }

    int getPeersCount(PeerRegistry& registry, const Id& torrent, const Id& peer)
    {
        uint8_t* body;
        uint32_t length;
        bool ok = registry.getPeers(torrent.bytes, peer.bytes, &body, length);
        return readCount(ok, body, length);
    }

    int announceCount(PeerRegistry& registry, const Id& torrent, const Id& peer, ULONGLONG now = START_TIME)
    {
        uint8_t* body;
        uint32_t length;
        bool ok = registry.announce(torrent.bytes, peer.bytes, now, &body, length);
        return readCount(ok, body, length);
    }

    // ---------- tests ----------

    void testRegister()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2);

        CHECK(addPeer(registry, torrent, a, 7001));
        CHECK(addPeer(registry, torrent, a, 7001));         // the same peer again
        CHECK(registry.getPeerCount() == 1);

        CHECK(addPeer(registry, torrent, b, 7001));         // restarted: new peerId, same address
        CHECK(registry.getPeerCount() == 1);
        CHECK(getPeersCount(registry, torrent, a) == -1);
        CHECK(getPeersCount(registry, torrent, b) == 0);
    }

    void testInvalidRegister()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2);
        uint8_t bitfield[BITFIELD_LENGTH + 1] = {};

        CHECK(!addPeer(registry, torrent, a, 0));           // no port
        CHECK(!registry.registerPeer(torrent.bytes, a.bytes, makeAddress(7001), bitfield, 0, START_TIME));
        CHECK(registry.getTorrentCount() == 0);

        // every peer of a torrent must have a bitfield of the same length
        CHECK(addPeer(registry, torrent, a, 7001));
        CHECK(!registry.registerPeer(torrent.bytes, b.bytes, makeAddress(7002), bitfield,
                                     BITFIELD_LENGTH + 1, START_TIME));
        CHECK(registry.getPeerCount() == 1);
    }

    void testHave()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2);
        addPeer(registry, torrent, a, 7001);
        addPeer(registry, torrent, b, 7002);

        CHECK(registry.addPiece(torrent.bytes, b.bytes, 0));
        CHECK(registry.addPiece(torrent.bytes, b.bytes, 9));
        CHECK(!registry.addPiece(torrent.bytes, b.bytes, BITFIELD_LENGTH * 8));     // out of range
        CHECK(!registry.addPiece(torrent.bytes, Id(3).bytes, 0));                   // unknown peer
        CHECK(!registry.addPiece(Id(2).bytes, a.bytes, 0));                         // unknown torrent

        // a must get the address and the pieces of b, exactly as they go over the network
        uint8_t* body;
        uint32_t length;
        bool ok = registry.getPeers(torrent.bytes, a.bytes, &body, length);
        CHECK(ok && length == sizeof(PeerListHeader) + sizeof(PeerInfo) + BITFIELD_LENGTH);
        if (ok && length == sizeof(PeerListHeader) + sizeof(PeerInfo) + BITFIELD_LENGTH)
        {
            const PeerInfo* info = (const PeerInfo*)(body + sizeof(PeerListHeader));
            const uint8_t* bitfield = (const uint8_t*)(info + 1);
            CHECK(ntohl(info->ip) == INADDR_LOOPBACK && ntohs(info->port) == 7002);
            CHECK(bitfield[0] == 0x80 && bitfield[1] == 0x40);
        }
        free(body);
    }

    void testPeerListLimit()
    {
        PeerRegistry registry;
        Id torrent(1), a(1000);
        addPeer(registry, torrent, a, 6999);

        for (uint32_t i = 0; i < BT_MAX_PEERS_IN_LIST; ++i)
            addPeer(registry, torrent, Id(i), (uint16_t)(7000 + i));
        CHECK(getPeersCount(registry, torrent, a) == BT_MAX_PEERS_IN_LIST);

        for (uint32_t i = BT_MAX_PEERS_IN_LIST; i < 200; ++i)
            addPeer(registry, torrent, Id(i), (uint16_t)(7000 + i));
        CHECK(registry.getPeerCount() == 201);

        // the selection has no duplicates and does not contain the requester
        uint8_t* body;
        uint32_t length;
        bool ok = registry.getPeers(torrent.bytes, a.bytes, &body, length);
        bool seen[200] = {};
        bool valid = ok && ntohs(((const PeerListHeader*)body)->count) == BT_MAX_PEERS_IN_LIST;
        for (uint32_t i = 0; valid && i < BT_MAX_PEERS_IN_LIST; ++i)
        {
            const PeerInfo* info = (const PeerInfo*)(body + sizeof(PeerListHeader) +
                                                     i * (sizeof(PeerInfo) + BITFIELD_LENGTH));
            int index = ntohs(info->port) - 7000;
            valid = index >= 0 && index < 200 && !seen[index];
            if (valid)
                seen[index] = true;
        }
        CHECK(valid);
        free(body);
    }

    void testAnnounce()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2), c(3);
        CHECK(announceCount(registry, torrent, a) == -1);   // not registered

        addPeer(registry, torrent, a, 7001);
        addPeer(registry, torrent, b, 7002);
        CHECK(announceCount(registry, torrent, a) == 1);
        CHECK(announceCount(registry, torrent, a) == 0);    // already told about b

        addPeer(registry, torrent, c, 7003);
        CHECK(announceCount(registry, torrent, a) == 1);    // only c
        CHECK(getPeersCount(registry, torrent, a) == 2);    // GET_PEERS: both

        addPeer(registry, torrent, b, 7004);                // b has a new address
        CHECK(announceCount(registry, torrent, a) == 1);
    }

    void testExpiry()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2);
        addPeer(registry, torrent, a, 7001);
        addPeer(registry, torrent, b, 7002);

        ULONGLONG limit = START_TIME + BT_PEER_TIMEOUT_MS;
        CHECK(registry.removeExpired(limit, BT_PEER_TIMEOUT_MS) == 0);

        CHECK(announceCount(registry, torrent, a, limit) == 1);             // a is alive
        CHECK(registry.removeExpired(limit + 1, BT_PEER_TIMEOUT_MS) == 1);  // b is not
        CHECK(getPeersCount(registry, torrent, a) == 0);

        CHECK(registry.removeExpired(START_TIME, BT_PEER_TIMEOUT_MS) == 0); // time before the last announce
        CHECK(registry.removeExpired(limit + BT_PEER_TIMEOUT_MS + 1, BT_PEER_TIMEOUT_MS) == 1);
        CHECK(registry.getTorrentCount() == 0);
    }

    void testUnregister()
    {
        PeerRegistry registry;
        Id torrent1(1), torrent2(2), a(1), b(2);
        addPeer(registry, torrent1, a, 7001);
        addPeer(registry, torrent1, b, 7002);
        addPeer(registry, torrent2, a, 7001);
        CHECK(registry.getTorrentCount() == 2 && registry.getPeerCount() == 3);

        CHECK(registry.unregisterPeer(torrent1.bytes, a.bytes));
        CHECK(!registry.unregisterPeer(torrent1.bytes, a.bytes));       // already removed
        CHECK(registry.getTorrentCount() == 2 && registry.getPeerCount() == 2);

        CHECK(registry.unregisterPeer(torrent1.bytes, b.bytes));        // the last peer
        CHECK(registry.getTorrentCount() == 1);
        CHECK(registry.unregisterPeer(torrent2.bytes, a.bytes));
        CHECK(registry.getTorrentCount() == 0 && registry.getPeerCount() == 0);
    }

    // ---------- several threads at once ----------

    const int THREAD_COUNT = 8;
    const int THREAD_ROUNDS = 5000;

    struct ThreadContext
    {
        PeerRegistry* registry;
        uint32_t      number;
    };

    // Every thread has its own peers, but all threads share the same three torrents.
    DWORD WINAPI registryThread(LPVOID param)
    {
        ThreadContext* ctx = static_cast<ThreadContext*>(param);
        PeerRegistry& registry = *ctx->registry;

        for (uint32_t i = 0; i < THREAD_ROUNDS; ++i)
        {
            Id torrent(i % 3);
            Id peer(ctx->number * 100 + i % 10);
            addPeer(registry, torrent, peer, (uint16_t)(7000 + ctx->number * 100 + i % 10));
            registry.addPiece(torrent.bytes, peer.bytes, i % (BITFIELD_LENGTH * 8));
            getPeersCount(registry, torrent, peer);
            announceCount(registry, torrent, peer);
            if (i % 100 == 0)
                registry.removeExpired(START_TIME + BT_PEER_TIMEOUT_MS + 1, BT_PEER_TIMEOUT_MS);
            registry.unregisterPeer(torrent.bytes, peer.bytes);
        }
        return 0;
    }

    void testThreads()
    {
        PeerRegistry registry;
        ThreadContext contexts[THREAD_COUNT];
        HANDLE threads[THREAD_COUNT];
        DWORD started = 0;

        for (int i = 0; i < THREAD_COUNT; ++i)
        {
            contexts[i].registry = &registry;
            contexts[i].number = (uint32_t)i;
            threads[started] = CreateThread(NULL, 0, registryThread, &contexts[i], 0, NULL);
            if (threads[started] != NULL)
                ++started;
        }
        CHECK(started == THREAD_COUNT);

        if (started > 0)
            WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (DWORD i = 0; i < started; ++i)
            CloseHandle(threads[i]);

        CHECK(registry.getTorrentCount() == 0 && registry.getPeerCount() == 0);
    }

    const uint32_t LAN_PEER_IP = 0xC0A80114;        // 192.168.1.20
    const uint32_t LAN_TRACKER_IP = 0xC0A8010A;     // 192.168.1.10

    // ip (host byte order) of the entry with this port in a peer list, 0 if none
    uint32_t ipOfPort(const uint8_t* body, uint32_t length, uint16_t port)
    {
        const PeerListHeader* header = (const PeerListHeader*)body;
        uint32_t entryLength = (uint32_t)sizeof(PeerInfo) + ntohl(header->bitfieldLength);
        for (uint32_t i = 0, offset = sizeof(PeerListHeader); i < ntohs(header->count) &&
             offset + sizeof(PeerInfo) <= length; ++i, offset += entryLength)
        {
            const PeerInfo* info = (const PeerInfo*)(body + offset);
            if (ntohs(info->port) == port)
                return ntohl(info->ip);
        }
        return 0;
    }

    void testLoopbackReplaced()
    {
        PeerRegistry registry;
        Id torrent(1), a(1), b(2), c(3);
        uint8_t bitfield[BITFIELD_LENGTH] = { 0xA0, 0x00 };
        PeerInfo lan;
        lan.ip = htonl(LAN_PEER_IP);
        lan.port = htons(7002);
        CHECK(registry.registerPeer(torrent.bytes, a.bytes, makeAddress(7001), bitfield,
                                    BITFIELD_LENGTH, START_TIME));       // on the tracker's computer
        CHECK(registry.registerPeer(torrent.bytes, b.bytes, lan, bitfield, BITFIELD_LENGTH, START_TIME));
        CHECK(addPeer(registry, torrent, c, 7003));                      // local requester

        uint8_t* body;
        uint32_t length;
        CHECK(registry.getPeers(torrent.bytes, c.bytes, &body, length));
        if (body == nullptr)
            return;

        // nothing to replace with: unchanged
        ReplaceLoopbackPeers(body, length, 0);
        ReplaceLoopbackPeers(body, length, htonl(INADDR_LOOPBACK));
        CHECK(ipOfPort(body, length, 7001) == INADDR_LOOPBACK);

        // a body cut inside the first entry is not touched (and not read past its end)
        uint8_t* copy = (uint8_t*)malloc(length);
        memcpy(copy, body, length);
        ReplaceLoopbackPeers(copy, (uint32_t)sizeof(PeerListHeader) + 2, htonl(LAN_TRACKER_IP));
        CHECK(memcmp(copy, body, length) == 0);
        free(copy);

        // for a peer on another computer: loopback becomes the tracker's address, the rest stays
        ReplaceLoopbackPeers(body, length, htonl(LAN_TRACKER_IP));
        CHECK(ipOfPort(body, length, 7001) == LAN_TRACKER_IP);
        CHECK(ipOfPort(body, length, 7002) == LAN_PEER_IP);
        CHECK(readCount(true, body, length) == 2);      // frees body

        // the bitfield after a replaced address is unchanged
        CHECK(registry.getPeers(torrent.bytes, b.bytes, &body, length));
        if (body != nullptr)
        {
            ReplaceLoopbackPeers(body, length, htonl(LAN_TRACKER_IP));
            uint32_t entryLength = (uint32_t)sizeof(PeerInfo) + BITFIELD_LENGTH;
            for (uint32_t offset = sizeof(PeerListHeader); offset + entryLength <= length; offset += entryLength)
            {
                const PeerInfo* info = (const PeerInfo*)(body + offset);
                CHECK(!IsLoopbackIp(info->ip));
                if (ntohs(info->port) == 7001)
                    CHECK(memcmp(body + offset + sizeof(PeerInfo), bitfield, BITFIELD_LENGTH) == 0);
            }
            free(body);
        }
    }

    bool runTest(const char* name, void (*test)())
    {
        failures = 0;
        test();
        printf("[%s] %s\n", failures == 0 ? " OK " : "FAIL", name);
        return failures == 0;
    }
}

bool runSelfTest()
{
    struct Test
    {
        const char* name;
        void (*func)();
    };
    const Test tests[] =
    {
        { "REGISTER: same peer again, restarted peer",      testRegister },
        { "REGISTER: bad address and bitfield length",      testInvalidRegister },
        { "HAVE and the contents of a peer list",           testHave },
        { "Peer list limit",                                testPeerListLimit },
        { "ANNOUNCE returns only new peers",                testAnnounce },
        { "Silent peers expire",                            testExpiry },
        { "UNREGISTER leaves the registry empty",           testUnregister },
        { "Several threads at once",                        testThreads },
        { "PEER_LIST: loopback replaced for remote peer",   testLoopbackReplaced },
    };
    const int count = (int)(sizeof(tests) / sizeof(tests[0]));

    int passed = 0;
    for (int i = 0; i < count; ++i)
        if (runTest(tests[i].name, tests[i].func))
            ++passed;

    printf("%d / %d tests passed\n", passed, count);
    return passed == count;
}
