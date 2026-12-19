#pragma once
#include "net.h"
#include <stdint.h>

#define BT_TRACKER_SEND_TIMEOUT_MS  5000    // a client that does not read cannot hold a worker longer

// One accepted TCP connection, shared by TL (receives) and the pool workers (reply).
//
// Reference counting: the object is created with one reference, for TL. Every
// request that is waiting or being processed holds one more. The last release()
// closes the socket and deletes the object, so a worker can never reply to a
// closed socket (or to another client that got the same socket number).
//
// Receiving: TL serves all clients, so it must not wait for the rest of a message
// (Net_RecvMessage would). receive() takes only what has already arrived and
// remembers how far it got.
class ClientConnection
{
public:
    enum ReceiveResult
    {
        RECEIVE_PARTIAL,        // message is not complete yet
        RECEIVE_MESSAGE,        // complete: take it with takeMessage()
        RECEIVE_CLOSED,         // closed, error or invalid message: drop the connection
    };

    // takes ownership of the socket; remote is the address from accept, local is
    // the tracker's own address on this connection (getsockname, ip 0 if unknown)
    ClientConnection(SOCKET s, const PeerInfo& remote, const PeerInfo& local);

    ClientConnection(const ClientConnection&) = delete;
    ClientConnection& operator=(const ClientConnection&) = delete;

    void addRef();
    void release();

    // ---------- only TL ----------

    // Call when the socket is readable. One recv, so it does not block. Never reads
    // past the end of the current message; the socket stays readable if there is more.
    ReceiveResult receive();

    // After RECEIVE_MESSAGE. The caller owns the body and frees it with free.
    // length is in host byte order.
    void takeMessage(uint8_t& type, uint8_t** body, uint32_t& length);

    // GetTickCount64 when something last arrived (or when the client connected)
    ULONGLONG getLastReceiveTime() const;

    // ---------- any thread ----------

    // One message at a time (sendCs). If it fails, the connection is also
    // disconnected, because part of the message may have been sent.
    bool send(uint8_t type, const void* body, uint32_t length);

    // Ends the communication. The socket itself is closed by the last release().
    // shutdown() on our side is not reported by select / WSAPoll, so TL must also
    // check isDisconnected() regularly and drop the connection.
    void disconnect();
    bool isDisconnected() const;

    SOCKET getSocket() const;
    const PeerInfo& getRemoteAddress() const;
    const PeerInfo& getLocalAddress() const;

private:
    ~ClientConnection();        // only through release()

    static bool isValidLength(uint8_t type, uint32_t length);

    SOCKET           socket;
    PeerInfo         remoteAddress;
    PeerInfo         localAddress;
    CRITICAL_SECTION sendCs;
    volatile LONG    references;
    mutable volatile LONG disconnected;

    // message that is being received
    MsgHeader header;           // length is in host byte order once the header is complete
    uint32_t  headerReceived;
    uint8_t*  body;
    uint32_t  bodyReceived;
    ULONGLONG lastReceive;
};
