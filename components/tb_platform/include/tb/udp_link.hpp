#pragma once
// Non-blocking UDP socket wrapper (lwIP BSD sockets). The owning task waits in select() with a
// bounded timeout, so it never blocks indefinitely and can keep feeding the watchdog.

#include <cstddef>
#include <cstdint>

namespace tb {

struct UdpPeer {
    uint32_t ip = 0;  // network byte order
    uint16_t port = 0;
    bool valid() const { return ip != 0 && port != 0; }
};

class UdpLink {
public:
    ~UdpLink() { close(); }

    bool open(uint16_t local_port);
    void close();
    bool isOpen() const { return sock_ >= 0; }

    bool sendTo(const UdpPeer& peer, const uint8_t* buf, size_t len);
    bool broadcast(uint16_t port, const uint8_t* buf, size_t len);

    /// Wait up to `timeout_ms` for a datagram. Returns its length (0 on timeout, -1 on error).
    int receive(uint8_t* buf, size_t cap, UdpPeer& from, uint32_t timeout_ms);

    uint32_t sendErrors() const { return send_errors_; }

private:
    int sock_ = -1;
    uint32_t send_errors_ = 0;
};

}  // namespace tb
