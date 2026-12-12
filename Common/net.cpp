#include "pch.h"
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

bool Net_Init()
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void Net_Cleanup()
{
    WSACleanup();
}

bool Net_SendAll(SOCKET s, const void* data, size_t length)
{
    const char* p = static_cast<const char*>(data);
    while (length > 0)
    {
        int chunk = length > 0x40000000 ? 0x40000000 : (int)length;
        int sent = send(s, p, chunk, 0);
        if (sent == SOCKET_ERROR || sent == 0)
            return false;
        p += sent;
        length -= (size_t)sent;
    }
    return true;
}

bool Net_RecvAll(SOCKET s, void* data, size_t length)
{
    char* p = static_cast<char*>(data);
    while (length > 0)
    {
        int chunk = length > 0x40000000 ? 0x40000000 : (int)length;
        int got = recv(s, p, chunk, 0);
        if (got == SOCKET_ERROR || got == 0)        // error or connection closed
            return false;
        p += got;
        length -= (size_t)got;
    }
    return true;
}

bool Net_SendMessage(SOCKET s, uint8_t type, const void* part1, uint32_t length1,
                     const void* part2, uint32_t length2)
{
    size_t total = sizeof(MsgHeader) + (size_t)length1 + length2;
    uint8_t* buffer = (uint8_t*)malloc(total);
    if (buffer == nullptr)
        return false;

    MsgHeader header;
    header.type = type;
    header.length = htonl(length1 + length2);

    memcpy(buffer, &header, sizeof(header));
    if (length1 > 0)
        memcpy(buffer + sizeof(header), part1, length1);
    if (length2 > 0)
        memcpy(buffer + sizeof(header) + length1, part2, length2);

    bool ok = Net_SendAll(s, buffer, total);
    free(buffer);
    return ok;
}

bool Net_RecvMessage(SOCKET s, MsgHeader& header, uint8_t** body, uint32_t maxBody)
{
    *body = nullptr;
    if (!Net_RecvAll(s, &header, sizeof(header)))
        return false;

    header.length = ntohl(header.length);
    if (header.length > maxBody)
        return false;
    if (header.length == 0)
        return true;

    uint8_t* buffer = (uint8_t*)malloc(header.length);
    if (buffer == nullptr)
        return false;
    if (!Net_RecvAll(s, buffer, header.length))
    {
        free(buffer);
        return false;
    }
    *body = buffer;
    return true;
}

int Net_WaitReadable(SOCKET s, DWORD timeoutMs)
{
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(s, &readSet);

    timeval timeout;
    timeout.tv_sec = (long)(timeoutMs / 1000);
    timeout.tv_usec = (long)((timeoutMs % 1000) * 1000);

    int result = select((int)s + 1, &readSet, nullptr, nullptr, &timeout);
    if (result == SOCKET_ERROR)
        return -1;
    return result > 0 ? 1 : 0;
}

SOCKET Net_Listen(uint16_t port, int backlog)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return INVALID_SOCKET;

    sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);

    if (bind(s, (sockaddr*)&address, sizeof(address)) == SOCKET_ERROR ||
        listen(s, backlog) == SOCKET_ERROR)
    {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

SOCKET Net_Connect(const PeerInfo& peer, DWORD timeoutMs)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return INVALID_SOCKET;

    sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = peer.ip;
    address.sin_port = peer.port;

    // non-blocking connect + select, so a dead peer does not block for ~20 s
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    bool connected = connect(s, (sockaddr*)&address, sizeof(address)) == 0;
    if (!connected)
    {
        fd_set writeSet, errorSet;
        FD_ZERO(&writeSet);
        FD_ZERO(&errorSet);
        FD_SET(s, &writeSet);
        FD_SET(s, &errorSet);

        timeval timeout;
        timeout.tv_sec = (long)(timeoutMs / 1000);
        timeout.tv_usec = (long)((timeoutMs % 1000) * 1000);

        if (select((int)s + 1, nullptr, &writeSet, &errorSet, &timeout) > 0 && FD_ISSET(s, &writeSet))
        {
            int error = 0;
            socklen_t errorLength = sizeof(error);
            connected = getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&error, &errorLength) == 0 && error == 0;
        }
    }

    if (!connected)
    {
        closesocket(s);
        return INVALID_SOCKET;
    }

    u_long blocking = 0;
    ioctlsocket(s, FIONBIO, &blocking);
    Net_SetNoDelay(s);
    return s;
}

void Net_SetNoDelay(SOCKET s)
{
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
}

bool Net_ParseAddress(const char* text, PeerInfo& out)
{
    const char* colon = strrchr(text, ':');
    if (colon == nullptr || colon == text || colon - text >= 64)
        return false;

    char host[64];
    memcpy(host, text, (size_t)(colon - text));
    host[colon - text] = '\0';

    char* end = nullptr;
    unsigned long port = strtoul(colon + 1, &end, 10);
    if (*(colon + 1) == '\0' || *end != '\0' || port == 0 || port > 65535)
        return false;

    in_addr ip;
    if (inet_pton(AF_INET, host, &ip) != 1)
        return false;

    out.ip = ip.s_addr;
    out.port = htons((uint16_t)port);
    return true;
}

void Net_FormatAddress(const PeerInfo& address, char* out, size_t outSize)
{
    in_addr ip;
    ip.s_addr = address.ip;
    char host[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &ip, host, sizeof(host));
    snprintf(out, outSize, "%s:%u", host, (unsigned)ntohs(address.port));
}
