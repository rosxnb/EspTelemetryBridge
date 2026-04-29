#pragma once
// TB wire protocol v1: frame codec, CRC-16 and payload layouts.
//
// Design notes:
//  * Every field is serialized explicitly (ByteWriter/ByteReader), never by memcpy of a struct,
//    so the format does not depend on compiler packing or host endianness.
//  * Decoding never reads outside [buf, buf+len): lengths are validated before the CRC is computed.
//  * No heap allocation, no exceptions: usable from ISR-free FreeRTOS tasks and from host tests.

#include <array>
#include <cstddef>
#include <cstdint>

namespace tb
{

constexpr uint16_t kMagic = 0x4254;  // bytes 54 42
constexpr uint8_t kVersion = 1;
constexpr size_t kHeaderSize = 16;
constexpr size_t kCrcSize = 2;
constexpr size_t kMaxPayload = 200;
constexpr size_t kMinFrame = kHeaderSize + kCrcSize;
constexpr size_t kMaxFrame = kMinFrame + kMaxPayload;
constexpr size_t kMaxSamples = 8;
constexpr size_t kMaxCommandArgs = 32;

enum class MsgType : uint8_t
{
    Discover = 0x01,
    DiscoverReply = 0x02,
    Telemetry = 0x10,
    Ack = 0x11,
    Event = 0x12,
    Command = 0x20,
};

namespace frame_flags
{
constexpr uint8_t kAckReq = 0x01;
constexpr uint8_t kRetransmit = 0x02;
}  // namespace frame_flags

enum class DecodeError : uint8_t
{
    None = 0,
    TooShort,
    BadMagic,
    BadVersion,
    BadLength,
    BadCrc,
    UnknownType,
    BadPayload,
    Count_,  // number of codes, for counter arrays
};

enum class LinkState : uint8_t
{
    Boot = 0,
    Provisioning = 1,
    WifiConnecting = 2,
    Discovering = 3,
    Linked = 4,
    Degraded = 5,
    Error = 6,
};

enum class SensorId : uint8_t
{
    TempChip = 1,
    AdcMv = 2,
    LightLux = 3,
    IrProx = 4,
};

namespace sample_flags
{
constexpr uint8_t kValid = 0x01;
constexpr uint8_t kSimulated = 0x02;
constexpr uint8_t kOverridden = 0x04;
}  // namespace sample_flags

enum class AckStatus : uint8_t
{
    Ok = 0,
    Duplicate = 1,
    Rejected = 2
};

enum class EventCode : uint8_t
{
    Boot = 1,
    StateChange = 2,
    SensorFault = 3,
    WifiLost = 4
};

enum class CommandId : uint8_t
{
    SetPeriod = 1,
    Inject = 2,
    ClearInject = 3,
    SetLed = 4,
    SetProfile = 5,
    Reboot = 6,
    ForgetWifi = 7,
};

struct Header
{
    MsgType type = MsgType::Telemetry;
    uint8_t flags = 0;
    uint8_t node_id = 0;
    uint16_t payload_len = 0;  // filled in by encodeFrame()
    uint32_t seq = 0;
    uint32_t uptime_ms = 0;
};

/// A validated frame. `payload` points into the caller's receive buffer.
struct FrameView
{
    Header hdr;
    const uint8_t* payload = nullptr;
};

// ---------------------------------------------------------------------------------------------
// Payloads
// ---------------------------------------------------------------------------------------------

struct Hello
{
    static constexpr size_t kSize = 12;
    uint8_t role = 0;  // 1 sensor node, 2 gateway
    uint8_t fw_major = 0;
    uint8_t fw_minor = 0;
    uint8_t caps = 0;
    std::array<uint8_t, 6> mac{};
    uint16_t data_port = 0;
};

struct Sample
{
    static constexpr size_t kSize = 6;
    uint8_t sensor_id = 0;
    uint8_t sflags = 0;
    int32_t value_milli = 0;
};

struct Telemetry
{
    static constexpr size_t kFixedSize = 10;
    uint8_t node_state = 0;
    int8_t rssi_dbm = 0;
    uint16_t free_heap_kb = 0;
    uint16_t ack_rtt_ms = 0xFFFF;
    uint16_t lost_total = 0;
    uint8_t sample_count = 0;
    std::array<Sample, kMaxSamples> samples{};
};

struct Ack
{
    static constexpr size_t kSize = 8;
    uint32_t acked_seq = 0;
    uint8_t status = 0;
    uint16_t rx_window = 0;
};

struct Event
{
    static constexpr size_t kSize = 8;
    uint8_t code = 0;
    uint8_t arg0 = 0;
    uint8_t arg1 = 0;
    uint32_t arg2 = 0;
};

struct Command
{
    static constexpr size_t kFixedSize = 4;
    uint8_t cmd_id = 0;
    uint8_t arg_len = 0;
    std::array<uint8_t, kMaxCommandArgs> args{};
};

// Payload codecs. encode*() returns bytes written (0 if `cap` too small or the struct is invalid);
// decode*() returns false on any size/field violation and leaves `out` unspecified.
size_t encodeHello(const Hello& in, uint8_t* out, size_t cap);
bool decodeHello(const uint8_t* buf, size_t len, Hello& out);

size_t encodeTelemetry(const Telemetry& in, uint8_t* out, size_t cap);
bool decodeTelemetry(const uint8_t* buf, size_t len, Telemetry& out);

size_t encodeAck(const Ack& in, uint8_t* out, size_t cap);
bool decodeAck(const uint8_t* buf, size_t len, Ack& out);

size_t encodeEvent(const Event& in, uint8_t* out, size_t cap);
bool decodeEvent(const uint8_t* buf, size_t len, Event& out);

size_t encodeCommand(const Command& in, uint8_t* out, size_t cap);
bool decodeCommand(const uint8_t* buf, size_t len, Command& out);

// Command builders.
Command makeSetPeriod(uint32_t period_ms);
Command makeInject(uint8_t sensor_id, int32_t value_milli, uint16_t hold_s);
Command makeClearInject(uint8_t sensor_id);
Command makeSetLed(uint8_t mode);
Command makeSetProfile(uint8_t profile);
Command makeSimple(CommandId id);

// ---------------------------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------------------------

/// Serialize header + payload + CRC into `out`. `hdr.payload_len` is ignored and taken from
/// `payload_len`. Returns total frame size, or 0 if payload too large or `cap` too small.
size_t encodeFrame(const Header& hdr, const uint8_t* payload, size_t payload_len, uint8_t* out, size_t cap);

/// Validate and parse a received datagram (length before CRC, CRC before type). Never reads outside
/// [buf, buf+len). On success `out.payload` points into `buf`.
DecodeError decodeFrame(const uint8_t* buf, size_t len, FrameView& out);

/// Set the RETRANSMIT flag on an already-encoded frame and recompute its CRC in place.
/// Returns false if `len` is not a plausible frame.
bool markRetransmit(uint8_t* frame, size_t len);

/// Rule 7: is `len` an acceptable payload size for `type`? Also false for unknown types.
bool payloadSizeValid(MsgType type, const uint8_t* payload, size_t len);
bool isKnownMsgType(uint8_t raw);

/// RFC 1982-style comparison: true if `a` is newer than `b`, robust to 32-bit wrap.
constexpr bool seqNewer(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b) > 0;
}

// Human-readable names (static strings, never null).
const char* msgTypeName(MsgType t);
const char* decodeErrorName(DecodeError e);
const char* linkStateName(LinkState s);
const char* sensorName(uint8_t sensor_id);

}  // namespace tb
