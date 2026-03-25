#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>

#include "tb/byte_io.hpp"
#include "tb/crc16.hpp"
#include "tb/protocol.hpp"
#include "tiny_test.hpp"
#include "vectors_def.hpp"

using namespace tb;

namespace {

size_t buildTelemetryFrame(uint8_t* out, size_t cap, uint8_t samples = 3) {
    Telemetry t;
    t.node_state = static_cast<uint8_t>(LinkState::Linked);
    t.rssi_dbm = -50;
    t.sample_count = samples;
    for (uint8_t i = 0; i < samples; ++i) t.samples[i] = {static_cast<uint8_t>(i + 1), sample_flags::kValid, i * 1000};
    uint8_t p[kMaxPayload];
    const size_t n = encodeTelemetry(t, p, sizeof p);
    Header h;
    h.type = MsgType::Telemetry;
    h.flags = frame_flags::kAckReq;
    h.node_id = 0x0A;
    h.seq = 100;
    h.uptime_ms = 5000;
    return encodeFrame(h, p, n, out, cap);
}

// Recompute and patch the CRC after deliberately editing header bytes, so a test can reach the
// validation rule that comes after the CRC check.
void fixCrc(uint8_t* buf, size_t len) {
    const uint16_t c = crc16Ccitt(buf, len - 2);
    buf[len - 2] = static_cast<uint8_t>(c);
    buf[len - 1] = static_cast<uint8_t>(c >> 8);
}

std::map<std::string, std::string> loadVectorsFile() {
    std::map<std::string, std::string> m;
    std::ifstream f(TB_VECTORS_FILE);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string name, hex;
        ss >> name >> hex;
        m[name] = hex;
    }
    return m;
}

}  // namespace

TEST_CASE("crc16 ccitt-false check value") {
    const char* s = "123456789";
    CHECK_EQ(crc16Ccitt(reinterpret_cast<const uint8_t*>(s), 9), 0x29B1);
    CHECK_EQ(crc16Ccitt(nullptr, 0), 0xFFFF);
}

TEST_CASE("crc16 incremental equals one-shot") {
    const char* s = "123456789";
    const auto* p = reinterpret_cast<const uint8_t*>(s);
    CHECK_EQ(crc16Ccitt(p + 4, 5, crc16Ccitt(p, 4)), 0x29B1);
}

TEST_CASE("byte writer/reader little endian and overflow") {
    uint8_t b[7];
    ByteWriter w(b, sizeof b);
    w.u16(0x1234);
    w.u32(0xA1B2C3D4);
    CHECK(w.ok());
    CHECK_EQ(b[0], 0x34);
    CHECK_EQ(b[2], 0xD4);
    CHECK_EQ(b[5], 0xA1);
    w.u16(1);  // 6 + 2 > 7
    CHECK(!w.ok());
    w.u8(1);  // stays failed even though 1 byte would fit
    CHECK(!w.ok());

    ByteReader r(b, 6);
    CHECK_EQ(r.u16(), 0x1234);
    CHECK_EQ(r.u32(), 0xA1B2C3D4u);
    CHECK(r.ok());
    CHECK_EQ(r.u8(), 0);
    CHECK(!r.ok());
}

TEST_CASE("frame roundtrip telemetry") {
    uint8_t buf[kMaxFrame];
    const size_t n = buildTelemetryFrame(buf, sizeof buf, 3);
    CHECK_EQ(n, kMinFrame + Telemetry::kFixedSize + 3 * Sample::kSize);

    FrameView fv;
    CHECK(decodeFrame(buf, n, fv) == DecodeError::None);
    CHECK(fv.hdr.type == MsgType::Telemetry);
    CHECK_EQ(fv.hdr.seq, 100u);
    CHECK_EQ(fv.hdr.flags, frame_flags::kAckReq);

    Telemetry t;
    CHECK(decodeTelemetry(fv.payload, fv.hdr.payload_len, t));
    CHECK_EQ(t.sample_count, 3);
    CHECK_EQ(t.rssi_dbm, -50);
    CHECK_EQ(t.samples[2].value_milli, 2000);
}

TEST_CASE("every payload type roundtrips") {
    uint8_t p[kMaxPayload];
    Hello h;
    h.role = 2;
    h.mac = {1, 2, 3, 4, 5, 6};
    h.data_port = 47800;
    Hello h2;
    CHECK(decodeHello(p, encodeHello(h, p, sizeof p), h2));
    CHECK_EQ(h2.mac[5], 6);
    CHECK_EQ(h2.data_port, 47800);

    Ack a;
    a.acked_seq = 0xDEADBEEF;
    a.status = 1;
    a.rx_window = 9;
    Ack a2;
    CHECK(decodeAck(p, encodeAck(a, p, sizeof p), a2));
    CHECK_EQ(a2.acked_seq, 0xDEADBEEFu);
    CHECK_EQ(a2.rx_window, 9);

    Event e;
    e.code = 2;
    e.arg0 = 4;
    e.arg1 = 5;
    e.arg2 = 77;
    Event e2;
    CHECK(decodeEvent(p, encodeEvent(e, p, sizeof p), e2));
    CHECK_EQ(e2.arg1, 5);
    CHECK_EQ(e2.arg2, 77u);

    Command c = makeInject(3, -5, 10);
    Command c2;
    CHECK_EQ(encodeCommand(c, p, sizeof p), 4u + 7u);
    CHECK(decodeCommand(p, 11, c2));
    CHECK_EQ(c2.cmd_id, static_cast<uint8_t>(CommandId::Inject));
    ByteReader r(c2.args.data(), c2.arg_len);
    CHECK_EQ(r.u8(), 3);
    CHECK_EQ(r.i32(), -5);
    CHECK_EQ(r.u16(), 10);
}

TEST_CASE("encode rejects oversize input") {
    uint8_t big[kMaxPayload + 1] = {};
    uint8_t out[kMaxFrame + 10];
    Header h;
    CHECK_EQ(encodeFrame(h, big, sizeof big, out, sizeof out), 0u);
    CHECK_EQ(encodeFrame(h, big, 10, out, 20), 0u);  // cap too small for 28 bytes

    Telemetry t;
    t.sample_count = kMaxSamples + 1;
    CHECK_EQ(encodeTelemetry(t, out, sizeof out), 0u);
    Command c;
    c.arg_len = kMaxCommandArgs + 1;
    CHECK_EQ(encodeCommand(c, out, sizeof out), 0u);
}

TEST_CASE("decode rejects each malformed class with the right code") {
    uint8_t good[kMaxFrame];
    const size_t n = buildTelemetryFrame(good, sizeof good, 2);
    FrameView fv;
    uint8_t b[kMaxFrame];

    CHECK(decodeFrame(good, 5, fv) == DecodeError::TooShort);
    CHECK(decodeFrame(nullptr, 40, fv) == DecodeError::TooShort);

    std::memcpy(b, good, n);
    b[0] ^= 0xFF;
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadMagic);

    std::memcpy(b, good, n);
    b[2] = 2;
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadVersion);

    std::memcpy(b, good, n);
    CHECK(decodeFrame(b, n - 1, fv) == DecodeError::BadLength);  // truncated datagram

    std::memcpy(b, good, n);
    b[6] = 0xFF;  // payload_len claims 255+ bytes: must be caught before any read past n
    b[7] = 0xFF;
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadLength);

    std::memcpy(b, good, n);
    b[kHeaderSize + 3] ^= 0x01;  // single bit flip in payload
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadCrc);

    std::memcpy(b, good, n);
    b[3] = 0x7E;
    fixCrc(b, n);
    CHECK(decodeFrame(b, n, fv) == DecodeError::UnknownType);

    std::memcpy(b, good, n);
    b[kHeaderSize + 8] = 3;  // sample_count says 3 but only 2 present
    fixCrc(b, n);
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadPayload);

    std::memcpy(b, good, n);
    b[3] = static_cast<uint8_t>(MsgType::Ack);  // telemetry-sized payload labelled ACK
    fixCrc(b, n);
    CHECK(decodeFrame(b, n, fv) == DecodeError::BadPayload);
}

TEST_CASE("single-bit corruption anywhere is always detected") {
    uint8_t good[kMaxFrame];
    const size_t n = buildTelemetryFrame(good, sizeof good, 8);
    uint8_t b[kMaxFrame];
    FrameView fv;
    int accepted = 0;
    for (size_t byte = 0; byte < n; ++byte) {
        for (int bit = 0; bit < 8; ++bit) {
            std::memcpy(b, good, n);
            b[byte] ^= static_cast<uint8_t>(1u << bit);
            if (decodeFrame(b, n, fv) == DecodeError::None) ++accepted;
        }
    }
    CHECK_EQ(accepted, 0);
}

TEST_CASE("fuzz: random datagrams never crash or validate") {
    // Under ASan/UBSan any out-of-bounds read aborts the test binary.
    std::mt19937 rng(1234);
    uint8_t buf[300];
    FrameView fv;
    int accepted = 0;
    for (int i = 0; i < 200000; ++i) {
        const size_t len = rng() % sizeof buf;
        for (size_t j = 0; j < len; ++j) buf[j] = static_cast<uint8_t>(rng());
        if (i % 2 == 0 && len >= 4) {  // half the cases get a valid magic+version to go deeper
            buf[0] = 0x42;
            buf[1] = 0x54;
            buf[2] = 1;
        }
        if (decodeFrame(buf, len, fv) == DecodeError::None) ++accepted;
    }
    CHECK(accepted <= 5);  // a random 16-bit CRC match is possible but should be ~never
}

TEST_CASE("seq serial arithmetic handles wrap") {
    CHECK(seqNewer(2, 1));
    CHECK(!seqNewer(1, 2));
    CHECK(!seqNewer(5, 5));
    CHECK(seqNewer(0, 0xFFFFFFFF));
    CHECK(seqNewer(3, 0xFFFFFFF0));
    CHECK(!seqNewer(0xFFFFFFF0, 3));
}

TEST_CASE("committed golden vectors match the encoder") {
    const auto file = loadVectorsFile();
    const auto built = vectors::build();
    CHECK_EQ(file.size(), built.size());
    for (const auto& [name, hex] : built) {
        auto it = file.find(name);
        CHECK(it != file.end());
        if (it != file.end() && it->second != hex) {
            std::printf("  vector %s differs\n    file:  %s\n    built: %s\n", name.c_str(), it->second.c_str(),
                        hex.c_str());
            CHECK(false);
        }
    }
}

TEST_CASE("names are never null") {
    CHECK(std::strcmp(msgTypeName(static_cast<MsgType>(0x99)), "UNKNOWN") == 0);
    CHECK(std::strcmp(linkStateName(LinkState::Degraded), "DEGRADED") == 0);
    CHECK(std::strcmp(sensorName(200), "unknown") == 0);
    CHECK(std::strcmp(decodeErrorName(DecodeError::BadCrc), "bad_crc") == 0);
}

TT_MAIN()
