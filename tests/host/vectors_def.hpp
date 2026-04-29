#pragma once
// Canonical golden vectors. gen_vectors prints them; test_protocol checks the committed file
// still matches; host/tests/test_protocol.py checks the Python codec against the same file.
#include <string>
#include <utility>
#include <vector>

#include "tb/protocol.hpp"

namespace vectors
{

inline std::string toHex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 0xF];
    }
    return s;
}

inline std::string frameHex(const tb::Header& h, const uint8_t* payload, size_t len)
{
    uint8_t buf[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(h, payload, len, buf, sizeof buf);
    return toHex(buf, n);
}

inline tb::Header hdr(tb::MsgType t, uint8_t flags, uint8_t node, uint32_t seq, uint32_t up)
{
    tb::Header h;
    h.type = t;
    h.flags = flags;
    h.node_id = node;
    h.seq = seq;
    h.uptime_ms = up;
    return h;
}

inline std::vector<std::pair<std::string, std::string>> build()
{
    std::vector<std::pair<std::string, std::string>> v;
    uint8_t p[tb::kMaxPayload];
    size_t n = 0;

    tb::Hello hello;
    hello.role = 1;
    hello.fw_major = 1;
    hello.fw_minor = 0;
    hello.caps = 0x03;
    hello.mac = {0x24, 0x58, 0x7c, 0xaa, 0xbb, 0xcc};
    hello.data_port = 47801;
    n = tb::encodeHello(hello, p, sizeof p);
    v.emplace_back("discover", frameHex(hdr(tb::MsgType::Discover, 0, 0x0A, 1, 1234), p, n));

    hello.role = 2;
    hello.caps = 0x04;
    hello.mac = {0x30, 0xae, 0xa4, 0x01, 0x02, 0x03};
    hello.data_port = 47800;
    n = tb::encodeHello(hello, p, sizeof p);
    v.emplace_back("discover_reply", frameHex(hdr(tb::MsgType::DiscoverReply, 0, 0x0B, 7, 99000), p, n));

    tb::Telemetry t;
    t.node_state = static_cast<uint8_t>(tb::LinkState::Linked);
    t.rssi_dbm = -61;
    t.free_heap_kb = 187;
    t.ack_rtt_ms = 14;
    t.lost_total = 2;
    t.sample_count = 4;
    t.samples[0] = {1, tb::sample_flags::kValid, 31250};
    t.samples[1] = {2, tb::sample_flags::kValid, 1650000};
    t.samples[2] = {3, tb::sample_flags::kValid | tb::sample_flags::kSimulated, 420500};
    t.samples[3] = {4, tb::sample_flags::kSimulated, -1};
    n = tb::encodeTelemetry(t, p, sizeof p);
    v.emplace_back("telemetry_4",
                   frameHex(hdr(tb::MsgType::Telemetry, tb::frame_flags::kAckReq, 0x0A, 42, 600123), p, n));

    tb::Telemetry empty;
    empty.node_state = static_cast<uint8_t>(tb::LinkState::Degraded);
    n = tb::encodeTelemetry(empty, p, sizeof p);
    v.emplace_back("telemetry_retx_empty",
                   frameHex(hdr(tb::MsgType::Telemetry, tb::frame_flags::kAckReq | tb::frame_flags::kRetransmit, 0x0A,
                                0xFFFFFFFF, 0xFFFFFFFE),
                            p, n));

    tb::Ack ack;
    ack.acked_seq = 42;
    ack.status = static_cast<uint8_t>(tb::AckStatus::Duplicate);
    ack.rx_window = 17;
    n = tb::encodeAck(ack, p, sizeof p);
    v.emplace_back("ack_dup", frameHex(hdr(tb::MsgType::Ack, 0, 0x0B, 8, 99100), p, n));

    tb::Event ev;
    ev.code = static_cast<uint8_t>(tb::EventCode::Boot);
    ev.arg0 = 3;  // ESP_RST_SW
    ev.arg2 = 12;
    n = tb::encodeEvent(ev, p, sizeof p);
    v.emplace_back("event_boot", frameHex(hdr(tb::MsgType::Event, tb::frame_flags::kAckReq, 0x0A, 0, 310), p, n));

    n = tb::encodeCommand(tb::makeInject(3, -12345, 30), p, sizeof p);
    v.emplace_back("command_inject",
                   frameHex(hdr(tb::MsgType::Command, tb::frame_flags::kAckReq, 0x0B, 9, 99200), p, n));

    n = tb::encodeCommand(tb::makeSimple(tb::CommandId::Reboot), p, sizeof p);
    v.emplace_back("command_reboot",
                   frameHex(hdr(tb::MsgType::Command, tb::frame_flags::kAckReq, 0x0B, 10, 99300), p, n));

    return v;
}

}  // namespace vectors
