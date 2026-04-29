#include "tb/udp_link.hpp"

#include <cerrno>
#include <cstring>

#include "esp_log.h"
#include "lwip/sockets.h"

namespace tb
{
namespace
{
constexpr const char* TAG = "udp";
}

bool UdpLink::open(uint16_t local_port)
{
    close();
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ < 0) {
        ESP_LOGE(TAG, "socket: errno %d", errno);
        return false;
    }
    int on = 1;
    setsockopt(sock_, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    fcntl(sock_, F_SETFL, fcntl(sock_, F_GETFL, 0) | O_NONBLOCK);

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(local_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ESP_LOGE(TAG, "bind :%u errno %d", local_port, errno);
        close();
        return false;
    }
    ESP_LOGI(TAG, "listening on :%u", local_port);
    return true;
}

void UdpLink::close()
{
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
}

bool UdpLink::sendTo(const UdpPeer& peer, const uint8_t* buf, size_t len)
{
    if (sock_ < 0 || !peer.valid()) return false;
    sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_port = htons(peer.port);
    to.sin_addr.s_addr = peer.ip;
    const int n = sendto(sock_, buf, len, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    if (n != static_cast<int>(len)) {
        // ENOMEM/EAGAIN happen transiently when the Wi-Fi TX queue is full: count, never block.
        ++send_errors_;
        return false;
    }
    return true;
}

bool UdpLink::broadcast(uint16_t port, const uint8_t* buf, size_t len)
{
    UdpPeer bcast;
    bcast.ip = htonl(INADDR_BROADCAST);
    bcast.port = port;
    return sendTo(bcast, buf, len);
}

int UdpLink::receive(uint8_t* buf, size_t cap, UdpPeer& from, uint32_t timeout_ms)
{
    if (sock_ < 0) return -1;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock_, &rfds);
    timeval tv = {};
    tv.tv_sec = static_cast<long>(timeout_ms / 1000);
    tv.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);
    const int ready = select(sock_ + 1, &rfds, nullptr, nullptr, &tv);
    if (ready <= 0) return ready == 0 ? 0 : -1;

    sockaddr_in src = {};
    socklen_t slen = sizeof src;
    // Read one byte more than the largest legal frame so oversize datagrams are detectable.
    const int n = recvfrom(sock_, buf, cap, 0, reinterpret_cast<sockaddr*>(&src), &slen);
    if (n < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    from.ip = src.sin_addr.s_addr;
    from.port = ntohs(src.sin_port);
    return n;
}

}  // namespace tb
