#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

// WinSock helpers shared by the peer and the tracker.
//
// TCP is a stream, so a message is never read with a single recv:
// Net_RecvMessage reads exactly sizeof(MsgHeader) bytes, then exactly
// header.length bytes of the body (Net_RecvAll loops until it has them).

bool Net_Init();                // WSAStartup
void Net_Cleanup();             // WSACleanup

bool Net_SendAll(SOCKET s, const void* data, size_t length);
bool Net_RecvAll(SOCKET s, void* data, size_t length);

// Sends MsgHeader + part1 + part2 in one send (parts can be nullptr / 0).
bool Net_SendMessage(SOCKET s, uint8_t type,
                     const void* part1, uint32_t length1,
                     const void* part2 = nullptr, uint32_t length2 = 0);

// Reads one message. header.length is returned in host byte order.
// The body is malloc'ed (caller frees it with free), nullptr if length is 0.
// Fails if the body is longer than maxBody.
bool Net_RecvMessage(SOCKET s, MsgHeader& header, uint8_t** body, uint32_t maxBody);

// 1 = data (or EOF) can be read, 0 = timeout, -1 = error
int Net_WaitReadable(SOCKET s, DWORD timeoutMs);

// Listening socket on all interfaces, INVALID_SOCKET on error
SOCKET Net_Listen(uint16_t port, int backlog = SOMAXCONN);

// Connects with a timeout, INVALID_SOCKET on error. Address is in network byte order.
SOCKET Net_Connect(const PeerInfo& address, DWORD timeoutMs);

// Disables Nagle (small messages like REQUEST go out immediately)
void Net_SetNoDelay(SOCKET s);

// "127.0.0.1:6001" <-> PeerInfo (network byte order)
bool Net_ParseAddress(const char* text, PeerInfo& out);
void Net_FormatAddress(const PeerInfo& address, char* out, size_t outSize);
