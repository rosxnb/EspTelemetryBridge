#include "tb/protocol.hpp"

#include "tb/byte_io.hpp"
#include "tb/crc16.hpp"

namespace tb {

// ---------------------------------------------------------------------------------------------
// Payload codecs
// ---------------------------------------------------------------------------------------------

size_t encodeHello(const Hello& in, uint8_t* out, size_t cap) {
    ByteWriter w(out, cap);
    w.u8(in.role);
    w.u8(in.fw_major);
    w.u8(in.fw_minor);
    w.u8(in.caps);
    w.bytes(in.mac.data(), in.mac.size());
    w.u16(in.data_port);
    return w.ok() ? w.size() : 0;
}

bool decodeHello(const uint8_t* buf, size_t len, Hello& out) {
    if (len != Hello::kSize) return false;
    ByteReader r(buf, len);
    out.role = r.u8();
    out.fw_major = r.u8();
    out.fw_minor = r.u8();
    out.caps = r.u8();
    r.bytes(out.mac.data(), out.mac.size());
    out.data_port = r.u16();
    return r.ok();
}

size_t encodeTelemetry(const Telemetry& in, uint8_t* out, size_t cap) {
    if (in.sample_count > kMaxSamples) return 0;
    ByteWriter w(out, cap);
    w.u8(in.node_state);
    w.i8(in.rssi_dbm);
    w.u16(in.free_heap_kb);
    w.u16(in.ack_rtt_ms);
    w.u16(in.lost_total);
    w.u8(in.sample_count);
    w.u8(0);  // reserved
    for (size_t i = 0; i < in.sample_count; ++i) {
        const Sample& s = in.samples[i];
        w.u8(s.sensor_id);
        w.u8(s.sflags);
        w.i32(s.value_milli);
    }
    return w.ok() ? w.size() : 0;
}

bool decodeTelemetry(const uint8_t* buf, size_t len, Telemetry& out) {
    if (len < Telemetry::kFixedSize) return false;
    ByteReader r(buf, len);
    out.node_state = r.u8();
    out.rssi_dbm = r.i8();
    out.free_heap_kb = r.u16();
    out.ack_rtt_ms = r.u16();
    out.lost_total = r.u16();
    out.sample_count = r.u8();
    (void)r.u8();  // reserved, ignored on receive
    if (out.sample_count > kMaxSamples) return false;
    if (len != Telemetry::kFixedSize + out.sample_count * Sample::kSize) return false;
    for (size_t i = 0; i < out.sample_count; ++i) {
        Sample& s = out.samples[i];
        s.sensor_id = r.u8();
        s.sflags = r.u8();
        s.value_milli = r.i32();
    }
    return r.ok();
}

size_t encodeAck(const Ack& in, uint8_t* out, size_t cap) {
    ByteWriter w(out, cap);
    w.u32(in.acked_seq);
    w.u8(in.status);
    w.u8(0);
    w.u16(in.rx_window);
    return w.ok() ? w.size() : 0;
}

bool decodeAck(const uint8_t* buf, size_t len, Ack& out) {
    if (len != Ack::kSize) return false;
    ByteReader r(buf, len);
    out.acked_seq = r.u32();
    out.status = r.u8();
    (void)r.u8();
    out.rx_window = r.u16();
    return r.ok() && out.status <= static_cast<uint8_t>(AckStatus::Rejected);
}

size_t encodeEvent(const Event& in, uint8_t* out, size_t cap) {
    ByteWriter w(out, cap);
    w.u8(in.code);
    w.u8(in.arg0);
    w.u8(in.arg1);
    w.u8(0);
    w.u32(in.arg2);
    return w.ok() ? w.size() : 0;
}

bool decodeEvent(const uint8_t* buf, size_t len, Event& out) {
    if (len != Event::kSize) return false;
    ByteReader r(buf, len);
    out.code = r.u8();
    out.arg0 = r.u8();
    out.arg1 = r.u8();
    (void)r.u8();
    out.arg2 = r.u32();
    return r.ok();
}

size_t encodeCommand(const Command& in, uint8_t* out, size_t cap) {
    if (in.arg_len > kMaxCommandArgs) return 0;
    ByteWriter w(out, cap);
    w.u8(in.cmd_id);
    w.u8(in.arg_len);
    w.u16(0);
    w.bytes(in.args.data(), in.arg_len);
    return w.ok() ? w.size() : 0;
}

bool decodeCommand(const uint8_t* buf, size_t len, Command& out) {
    if (len < Command::kFixedSize) return false;
    ByteReader r(buf, len);
    out.cmd_id = r.u8();
    out.arg_len = r.u8();
    (void)r.u16();
    if (out.arg_len > kMaxCommandArgs) return false;
    if (len != Command::kFixedSize + out.arg_len) return false;
    r.bytes(out.args.data(), out.arg_len);
    return r.ok();
}

// ---------------------------------------------------------------------------------------------
// Command builders
// ---------------------------------------------------------------------------------------------

namespace {
// Start a command; the caller appends args through the returned writer, then calls finish().
struct CommandBuilder {
    Command cmd;
    ByteWriter w;
    explicit CommandBuilder(CommandId id) : w(cmd.args.data(), cmd.args.size()) {
        cmd.cmd_id = static_cast<uint8_t>(id);
    }
    Command finish() {
        cmd.arg_len = static_cast<uint8_t>(w.size());
        return cmd;
    }
};
}  // namespace

Command makeSetPeriod(uint32_t period_ms) {
    CommandBuilder b(CommandId::SetPeriod);
    b.w.u32(period_ms);
    return b.finish();
}

Command makeInject(uint8_t sensor_id, int32_t value_milli, uint16_t hold_s) {
    CommandBuilder b(CommandId::Inject);
    b.w.u8(sensor_id);
    b.w.i32(value_milli);
    b.w.u16(hold_s);
    return b.finish();
}

Command makeClearInject(uint8_t sensor_id) {
    CommandBuilder b(CommandId::ClearInject);
    b.w.u8(sensor_id);
    return b.finish();
}

Command makeSetLed(uint8_t mode) {
    CommandBuilder b(CommandId::SetLed);
    b.w.u8(mode);
    return b.finish();
}

Command makeSetProfile(uint8_t profile) {
    CommandBuilder b(CommandId::SetProfile);
    b.w.u8(profile);
    return b.finish();
}

Command makeSimple(CommandId id) {
    return CommandBuilder(id).finish();
}

// ---------------------------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------------------------

size_t encodeFrame(const Header& hdr, const uint8_t* payload, size_t payload_len, uint8_t* out,
                   size_t cap) {
    if (payload_len > kMaxPayload || (payload_len > 0 && payload == nullptr)) return 0;
    ByteWriter w(out, cap);
    w.u16(kMagic);
    w.u8(kVersion);
    w.u8(static_cast<uint8_t>(hdr.type));
    w.u8(hdr.flags);
    w.u8(hdr.node_id);
    w.u16(static_cast<uint16_t>(payload_len));
    w.u32(hdr.seq);
    w.u32(hdr.uptime_ms);
    w.bytes(payload, payload_len);
    if (!w.ok()) return 0;
    const uint16_t crc = crc16Ccitt(out, w.size());
    w.u16(crc);
    return w.ok() ? w.size() : 0;
}

bool markRetransmit(uint8_t* frame, size_t len) {
    if (frame == nullptr || len < kMinFrame || len > kMaxFrame) return false;
    frame[4] = static_cast<uint8_t>(frame[4] | frame_flags::kRetransmit);
    const uint16_t crc = crc16Ccitt(frame, len - kCrcSize);
    frame[len - 2] = static_cast<uint8_t>(crc);
    frame[len - 1] = static_cast<uint8_t>(crc >> 8);
    return true;
}

bool isKnownMsgType(uint8_t raw) {
    switch (static_cast<MsgType>(raw)) {
        case MsgType::Discover:
        case MsgType::DiscoverReply:
        case MsgType::Telemetry:
        case MsgType::Ack:
        case MsgType::Event:
        case MsgType::Command:
            return true;
    }
    return false;
}

bool payloadSizeValid(MsgType type, const uint8_t* payload, size_t len) {
    switch (type) {
        case MsgType::Discover:
        case MsgType::DiscoverReply:
            return len == Hello::kSize;
        case MsgType::Ack:
            return len == Ack::kSize;
        case MsgType::Event:
            return len == Event::kSize;
        case MsgType::Telemetry: {
            if (len < Telemetry::kFixedSize) return false;
            const size_t n = payload[8];
            return n <= kMaxSamples && len == Telemetry::kFixedSize + n * Sample::kSize;
        }
        case MsgType::Command: {
            if (len < Command::kFixedSize) return false;
            const size_t n = payload[1];
            return n <= kMaxCommandArgs && len == Command::kFixedSize + n;
        }
    }
    return false;
}

DecodeError decodeFrame(const uint8_t* buf, size_t len, FrameView& out) {
    if (buf == nullptr || len < kMinFrame) return DecodeError::TooShort;

    ByteReader r(buf, kHeaderSize);
    const uint16_t magic = r.u16();
    const uint8_t version = r.u8();
    const uint8_t type = r.u8();
    const uint8_t flags = r.u8();
    const uint8_t node_id = r.u8();
    const uint16_t payload_len = r.u16();
    const uint32_t seq = r.u32();
    const uint32_t uptime = r.u32();

    if (magic != kMagic) return DecodeError::BadMagic;
    if (version != kVersion) return DecodeError::BadVersion;
    // Length check strictly before touching the CRC or payload.
    if (payload_len > kMaxPayload || len != kMinFrame + payload_len) return DecodeError::BadLength;

    const size_t crc_off = kHeaderSize + payload_len;
    const uint16_t wire_crc = static_cast<uint16_t>(buf[crc_off] | (buf[crc_off + 1] << 8));
    if (crc16Ccitt(buf, crc_off) != wire_crc) return DecodeError::BadCrc;

    if (!isKnownMsgType(type)) return DecodeError::UnknownType;
    const uint8_t* payload = buf + kHeaderSize;
    if (!payloadSizeValid(static_cast<MsgType>(type), payload, payload_len)) return DecodeError::BadPayload;

    out.hdr.type = static_cast<MsgType>(type);
    out.hdr.flags = flags;
    out.hdr.node_id = node_id;
    out.hdr.payload_len = payload_len;
    out.hdr.seq = seq;
    out.hdr.uptime_ms = uptime;
    out.payload = payload;
    return DecodeError::None;
}

// ---------------------------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------------------------

const char* msgTypeName(MsgType t) {
    switch (t) {
        case MsgType::Discover: return "DISCOVER";
        case MsgType::DiscoverReply: return "DISCOVER_REPLY";
        case MsgType::Telemetry: return "TELEMETRY";
        case MsgType::Ack: return "ACK";
        case MsgType::Event: return "EVENT";
        case MsgType::Command: return "COMMAND";
    }
    return "UNKNOWN";
}

const char* decodeErrorName(DecodeError e) {
    switch (e) {
        case DecodeError::None: return "none";
        case DecodeError::TooShort: return "too_short";
        case DecodeError::BadMagic: return "bad_magic";
        case DecodeError::BadVersion: return "bad_version";
        case DecodeError::BadLength: return "bad_length";
        case DecodeError::BadCrc: return "bad_crc";
        case DecodeError::UnknownType: return "unknown_type";
        case DecodeError::BadPayload: return "bad_payload";
        case DecodeError::Count_: break;
    }
    return "unknown";
}

const char* linkStateName(LinkState s) {
    switch (s) {
        case LinkState::Boot: return "BOOT";
        case LinkState::Provisioning: return "PROVISIONING";
        case LinkState::WifiConnecting: return "WIFI_CONNECTING";
        case LinkState::Discovering: return "DISCOVERING";
        case LinkState::Linked: return "LINKED";
        case LinkState::Degraded: return "DEGRADED";
        case LinkState::Error: return "ERROR";
    }
    return "UNKNOWN";
}

const char* sensorName(uint8_t sensor_id) {
    switch (static_cast<SensorId>(sensor_id)) {
        case SensorId::TempChip: return "temp_chip";
        case SensorId::AdcMv: return "adc_mv";
        case SensorId::LightLux: return "light_lux";
        case SensorId::IrProx: return "ir_prox";
    }
    return "unknown";
}

}  // namespace tb
