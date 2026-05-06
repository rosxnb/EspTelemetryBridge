#include "gateway.hpp"

#include <cstdio>
#include <cstring>

#include "app_config.hpp"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "serial_link.hpp"
#include "tb/ack_tracker.hpp"
#include "tb/boot_info.hpp"
#include "tb/crash_report.hpp"
#include "tb/fault_injector.hpp"
#include "tb/json_writer.hpp"
#include "tb/nvs_store.hpp"
#include "tb/seq_window.hpp"
#include "tb/task_wdt.hpp"
#include "tb/udp_link.hpp"

namespace
{

constexpr const char* TAG = "gw";
constexpr uint32_t kSelectMs = 20;
constexpr size_t kMaxRxPerLoop = 8;
constexpr size_t kJsonCap = 1000;
constexpr size_t kPendingCmds = 4;

enum class MsgKind : uint8_t
{
    Line,
    Wifi
};

struct GwMsg
{
    MsgKind kind;
    uint8_t wifi_event;
    uint8_t reason;
    char line[201];
};

QueueHandle_t g_q = nullptr;

uint32_t nowMs()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void emit(const tb::JsonWriter& j)
{
    if (j.ok()) {
        SerialLink::instance().writeLine(j.c_str(), j.size());
    }
}

const char* eventCodeName(uint8_t c)
{
    switch (static_cast<tb::EventCode>(c)) {
        case tb::EventCode::Boot: return "BOOT";
        case tb::EventCode::StateChange: return "STATE_CHANGE";
        case tb::EventCode::SensorFault: return "SENSOR_FAULT";
        case tb::EventCode::WifiLost: return "WIFI_LOST";
    }
    return "UNKNOWN";
}

const char* ackStatusName(uint8_t s)
{
    switch (static_cast<tb::AckStatus>(s)) {
        case tb::AckStatus::Ok: return "OK";
        case tb::AckStatus::Duplicate: return "DUPLICATE";
        case tb::AckStatus::Rejected: return "REJECTED";
    }
    return "?";
}

struct Peer
{
    bool known = false;
    bool up = false;
    tb::UdpPeer addr;
    uint8_t node_id = 0;
    uint8_t mac[6] = {};
    uint8_t fw_major = 0;
    uint8_t fw_minor = 0;
    uint32_t last_rx_ms = 0;
    uint32_t frames = 0;
    tb::PeerRx rx;
};

struct Stats
{
    uint32_t rx = 0;
    uint32_t ok = 0;
    uint32_t dup = 0;
    uint32_t stale = 0;
    uint32_t err[static_cast<size_t>(tb::DecodeError::Count_)] = {};
    uint32_t foreign = 0;  // valid frames from an address that is not our peer
    uint32_t acks_sent = 0;
    uint32_t telemetry = 0;
    uint32_t events = 0;
    uint32_t discover_replies = 0;
    uint32_t cmd_sent = 0;
    uint32_t cmd_acked = 0;
    uint32_t cmd_rejected = 0;
    uint32_t cmd_timeout = 0;
    uint32_t host_cmds = 0;
    uint32_t host_errors = 0;
};

struct PendingCmd
{
    bool used = false;
    uint32_t seq = 0;
    int32_t host_id = -1;
    const char* name = "";
};

tb::AckTrackerConfig cmdTrackerConfig()
{
    tb::AckTrackerConfig c;
    c.base_rto_ms = cfg::kCmdAckTimeoutMs;
    c.max_retries = cfg::kCmdMaxRetries;
    c.max_in_flight = kPendingCmds;
    return c;
}

class Gateway
{
public:
    void run();

private:
    // host side
    void onLine(const char* line, uint32_t now);
    void execute(const tb::HostCommand& c, uint32_t now);
    void respond(int32_t id, const char* name, bool ok, const char* err = nullptr);
    void respondStatus(int32_t id, uint32_t now);
    void writeStats(tb::JsonWriter& j, uint32_t now);
    void emitStats(uint32_t now);
    void emitLink(const char* what, uint32_t now);
    void emitBoot();

    // Wi-Fi
    void onWifi(tb::WifiEvent ev, uint8_t reason, uint32_t now);
    void connectWifi();

    // radio side
    void poll(uint32_t now);
    void onDatagram(uint8_t* buf, size_t len, const tb::UdpPeer& from, uint32_t now);
    void onDiscover(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now);
    void onReliable(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now);
    void onAck(const tb::FrameView& f, uint32_t now);
    void forwardTelemetry(const tb::FrameView& f, uint32_t now);
    void forwardEvent(const tb::FrameView& f, uint32_t now);
    void sendFrame(tb::MsgType type, uint8_t flags, const uint8_t* payload, size_t len, const tb::UdpPeer& to,
                   uint32_t now, bool reliable);
    bool sendCommand(const tb::HostCommand& c, uint32_t now);
    void service(uint32_t now);

    tb::UdpLink udp_;
    Peer peer_;
    Stats st_;
    tb::FaultInjector fault_;
    tb::AckTracker cmd_tx_{cmdTrackerConfig()};
    PendingCmd pending_[kPendingCmds];
    uint32_t seq_ = 0;
    uint32_t next_stats_ms_ = 0;
    char ssid_[33] = {};
    char pass_[65] = {};
};

// ------------------------------------------------------------------------------------------------
// Host side
// ------------------------------------------------------------------------------------------------

void Gateway::respond(int32_t id, const char* name, bool ok, const char* err)
{
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "resp").num("id", id).str("cmd", name).boolean("ok", ok);
    if (err != nullptr) {
        j.str("err", err);
    }
    j.endObject();
    emit(j);
}

void Gateway::writeStats(tb::JsonWriter& j, uint32_t now)
{
    j.unum("t", now).unum("rx", st_.rx).unum("ok", st_.ok).unum("dup", st_.dup).unum("stale", st_.stale);
    j.beginObject("err");
    for (size_t i = 1; i < static_cast<size_t>(tb::DecodeError::Count_); ++i) {
        j.unum(tb::decodeErrorName(static_cast<tb::DecodeError>(i)), st_.err[i]);
    }
    j.endObject();
    j.unum("foreign", st_.foreign).unum("acks_sent", st_.acks_sent).unum("telemetry", st_.telemetry);
    j.unum("events", st_.events).unum("discover_replies", st_.discover_replies);

    const tb::FaultInjector::Stats& fs = fault_.stats();
    j.beginObject("fault").str("mode", tb::faultModeName(fault_.mode())).unum("pct", fault_.pct());
    j.unum("blackout_left_ms", fault_.blackoutRemainingMs(now)).unum("dropped_acks", fs.dropped_acks);
    j.unum("dropped_packets", fs.dropped_packets).unum("corrupted", fs.corrupted);
    j.unum("blackout_drops", fs.blackout_drops).endObject();

    j.beginObject("cmd").unum("sent", st_.cmd_sent).unum("acked", st_.cmd_acked);
    j.unum("rejected", st_.cmd_rejected).unum("timeout", st_.cmd_timeout);
    j.unum("retx", cmd_tx_.stats().retransmits).endObject();

    char ip[16] = "";
    tb::WifiSta::formatIp(peer_.addr.ip, ip, sizeof ip);
    j.beginObject("peer").boolean("up", peer_.up).str("ip", peer_.known ? ip : "");
    j.unum("frames", peer_.frames).unum("silent_ms", peer_.known ? now - peer_.last_rx_ms : 0);
    j.unum("reboots", peer_.rx.rebootsDetected()).unum("in_order", peer_.rx.window().inOrderRun()).endObject();

    j.beginObject("serial").unum("dropped", SerialLink::instance().droppedLines());
    j.unum("rx_overflows", SerialLink::instance().rxOverflows()).unum("host_cmds", st_.host_cmds);
    j.unum("host_errors", st_.host_errors).endObject();
    j.unum("heap", esp_get_free_heap_size()).unum("heap_min", esp_get_minimum_free_heap_size());
    j.unum("stack_free", uxTaskGetStackHighWaterMark(nullptr));  // bytes, gateway task (runs here)
}

void Gateway::emitStats(uint32_t now)
{
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "stats");
    writeStats(j, now);
    j.endObject();
    emit(j);
}

void Gateway::respondStatus(int32_t id, uint32_t now)
{
    tb::WifiSta& w = tb::WifiSta::instance();
    char ip[16] = "";
    char peer_ip[16] = "";
    if (w.hasIp()) {
        tb::WifiSta::formatIp(w.ipv4(), ip, sizeof ip);
    }
    if (peer_.known) {
        tb::WifiSta::formatIp(peer_.addr.ip, peer_ip, sizeof peer_ip);
    }
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "resp").num("id", id).str("cmd", "STATUS").boolean("ok", true);
    j.beginObject("data");
    j.str("fw", "1.0").unum("uptime_ms", now).str("ssid", ssid_).boolean("wifi_up", w.hasIp()).str("ip", ip);
    j.num("rssi", w.rssi()).unum("port", cfg::kPort);
    j.boolean("peer_up", peer_.up).str("peer_ip", peer_ip).unum("peer_node", peer_.node_id);
    j.str("fault", tb::faultModeName(fault_.mode())).unum("fault_pct", fault_.pct());
    j.endObject().endObject();
    emit(j);
}

void Gateway::emitLink(const char* what, uint32_t now)
{
    char ip[16] = "";
    tb::WifiSta::formatIp(peer_.addr.ip, ip, sizeof ip);
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "link").unum("t", now).str("event", what).boolean("up", peer_.up);
    j.str("peer", ip).unum("port", peer_.addr.port).unum("node", peer_.node_id);
    j.endObject();
    emit(j);
}

void Gateway::emitBoot()
{
    const tb::BootInfo& b = tb::bootInfo();
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "boot").str("fw", "1.0").str("role", "gateway");
    j.str("reset_reason", tb::resetReasonName(b.reason)).boolean("abnormal", tb::isAbnormalReset(b.reason));
    j.unum("boot_count", b.boot_count);
    const tb::CrashSummary& crash = tb::checkCrash();
    if (crash.present) {
        char pc[11];
        std::snprintf(pc, sizeof pc, "0x%08lx", static_cast<unsigned long>(crash.pc));
        j.beginObject("coredump").str("task", crash.task).str("pc", pc).str("reason", crash.reason).endObject();
    }
    j.endObject();
    emit(j);
}

void Gateway::onLine(const char* line, uint32_t now)
{
    tb::HostCommand c;
    if (!tb::parseHostCommand(line, c)) {
        ++st_.host_errors;
        respond(c.id, "?", false, c.error);
        return;
    }
    ++st_.host_cmds;
    execute(c, now);
}

void Gateway::execute(const tb::HostCommand& c, uint32_t now)
{
    switch (c.type) {
        case tb::HostCmd::Help:
            respond(c.id, c.name, true,
                    "PING|STATUS|STATS [RESET]|WIFI ssid [pass]|FAULT NONE|DROP_ACK p|DROP_PKT p|CORRUPT p|"
                    "BLACKOUT ms|SEED n|INJECT sensor value [hold_s]|CMD PERIOD ms|CLEAR [s]|LED m|PROFILE p|"
                    "REBOOT|FORGET_WIFI|REBOOT");
            break;
        case tb::HostCmd::Ping: respond(c.id, c.name, true); break;
        case tb::HostCmd::Status: respondStatus(c.id, now); break;
        case tb::HostCmd::Stats: {
            char buf[kJsonCap];
            tb::JsonWriter j(buf, sizeof buf);
            j.beginObject().str("type", "resp").num("id", c.id).str("cmd", c.name).boolean("ok", true);
            j.beginObject("data");
            writeStats(j, now);
            j.endObject().endObject();
            emit(j);
            break;
        }
        case tb::HostCmd::StatsReset:
            st_ = Stats{};
            fault_.resetStats();
            respond(c.id, c.name, true);
            break;
        case tb::HostCmd::Wifi: {
            std::memcpy(ssid_, c.ssid, sizeof ssid_);
            std::memcpy(pass_, c.pass, sizeof pass_);
            tb::NvsStore nvs("wifi");
            const bool ok = nvs.setStr("ssid", ssid_) == ESP_OK && nvs.setStr("pass", pass_) == ESP_OK;
            connectWifi();
            respond(c.id, c.name, ok, ok ? nullptr : "NVS write failed");
            break;
        }
        case tb::HostCmd::Fault:
            fault_.set(c.fault, c.pct, now, c.duration_ms);
            ESP_LOGW(TAG, "fault injection: %s %u%s", tb::faultModeName(c.fault),
                     static_cast<unsigned>(c.fault == tb::FaultMode::Blackout ? c.duration_ms : c.pct),
                     c.fault == tb::FaultMode::Blackout ? " ms" : " %");
            respond(c.id, c.name, true);
            break;
        case tb::HostCmd::Seed:
            fault_.reseed(c.seed);
            respond(c.id, c.name, true);
            break;
        case tb::HostCmd::NodeCmd:
            if (!peer_.known) {
                respond(c.id, c.name, false, "sensor node not discovered");
            } else if (!sendCommand(c, now)) {
                respond(c.id, c.name, false, "command window full");
            }
            // success is reported when Node A acknowledges (or after the retries time out)
            break;
        case tb::HostCmd::Reboot: {
            respond(c.id, c.name, true);
            static esp_timer_handle_t t = nullptr;
            esp_timer_create_args_t a = {};
            a.callback = [](void*) { esp_restart(); };
            a.name = "reboot";
            if (t != nullptr || esp_timer_create(&a, &t) == ESP_OK) {
                esp_timer_start_once(t, 300 * 1000);  // let the response drain to the host first
            }
            break;
        }
        case tb::HostCmd::Invalid: break;
    }
}

// ------------------------------------------------------------------------------------------------
// Wi-Fi
// ------------------------------------------------------------------------------------------------

void Gateway::connectWifi()
{
    if (ssid_[0] == '\0') {
        ESP_LOGW(TAG, "no Wi-Fi credentials: send  WIFI <ssid> <password>");
        return;
    }
    tb::WifiSta::instance().connect(ssid_, pass_);
}

void Gateway::onWifi(tb::WifiEvent ev, uint8_t reason, uint32_t now)
{
    tb::WifiSta& w = tb::WifiSta::instance();
    char ip[16] = "";
    if (ev == tb::WifiEvent::GotIp) {
        w.setLowLatency(true);  // the gateway must answer ACKs fast: no modem sleep
        tb::WifiSta::formatIp(w.ipv4(), ip, sizeof ip);
        if (!udp_.isOpen()) {
            udp_.open(cfg::kPort);
        }
    } else {
        udp_.close();
        if (peer_.up) {
            peer_.up = false;
            emitLink("down", now);
        }
    }
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "wifi").unum("t", now).str("event", tb::wifiEventName(ev));
    j.boolean("up", ev == tb::WifiEvent::GotIp).str("ip", ip).unum("reason", reason).str("ssid", ssid_);
    j.endObject();
    emit(j);
}

// ------------------------------------------------------------------------------------------------
// Radio side
// ------------------------------------------------------------------------------------------------

void Gateway::sendFrame(tb::MsgType type, uint8_t flags, const uint8_t* payload, size_t len, const tb::UdpPeer& to,
                        uint32_t now, bool reliable)
{
    tb::Header h;
    h.type = type;
    h.flags = flags;
    h.node_id = cfg::kNodeId;
    h.seq = seq_;
    h.uptime_ms = now;
    uint8_t frame[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(h, payload, len, frame, sizeof frame);
    if (n == 0) {
        return;
    }
    if (reliable) {
        cmd_tx_.track(seq_, frame, n, now);
    }
    ++seq_;
    if (fault_.allowTx(now)) {
        udp_.sendTo(to, frame, n);
    }
}

bool Gateway::sendCommand(const tb::HostCommand& c, uint32_t now)
{
    if (!cmd_tx_.canSend()) {
        return false;
    }
    for (PendingCmd& p : pending_) {
        if (p.used) {
            continue;
        }
        uint8_t payload[tb::Command::kFixedSize + tb::kMaxCommandArgs];
        const size_t n = tb::encodeCommand(c.node_cmd, payload, sizeof payload);
        p = PendingCmd{true, seq_, c.id, c.name};
        sendFrame(tb::MsgType::Command, tb::frame_flags::kAckReq, payload, n, peer_.addr, now, true);
        ++st_.cmd_sent;
        return true;
    }
    return false;
}

void Gateway::onDiscover(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now)
{
    tb::Hello hello;
    if (!tb::decodeHello(f.payload, f.hdr.payload_len, hello) || hello.role != 1) {
        return;
    }
    const tb::UdpPeer addr{from.ip, hello.data_port};
    const bool changed = !peer_.known || addr.ip != peer_.addr.ip || addr.port != peer_.addr.port;
    if (changed) {
        peer_ = Peer{};
        peer_.known = true;
        peer_.addr = addr;
        peer_.node_id = f.hdr.node_id;
        std::memcpy(peer_.mac, hello.mac.data(), sizeof peer_.mac);
        peer_.fw_major = hello.fw_major;
        peer_.fw_minor = hello.fw_minor;
        cmd_tx_.clear();
        for (PendingCmd& p : pending_) {
            p.used = false;
        }
    }
    peer_.last_rx_ms = now;

    tb::Hello reply;
    reply.role = 2;
    reply.fw_major = cfg::kFwMajor;
    reply.fw_minor = cfg::kFwMinor;
    reply.caps = 0x04;  // serial host link
    tb::WifiSta::instance().mac(reply.mac.data());
    reply.data_port = cfg::kPort;
    uint8_t p[tb::Hello::kSize];
    tb::encodeHello(reply, p, sizeof p);
    sendFrame(tb::MsgType::DiscoverReply, 0, p, sizeof p, addr, now, false);
    ++st_.discover_replies;
    emitLink("discover", now);
}

void Gateway::forwardTelemetry(const tb::FrameView& f, uint32_t now)
{
    tb::Telemetry t;
    if (!tb::decodeTelemetry(f.payload, f.hdr.payload_len, t)) {
        return;
    }
    ++st_.telemetry;
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "telemetry").unum("t", now).unum("node", f.hdr.node_id).unum("seq", f.hdr.seq);
    j.unum("up", f.hdr.uptime_ms).boolean("retx", (f.hdr.flags & tb::frame_flags::kRetransmit) != 0);
    j.str("state", tb::linkStateName(static_cast<tb::LinkState>(t.node_state))).num("rssi", t.rssi_dbm);
    j.unum("heap_kb", t.free_heap_kb);
    if (t.ack_rtt_ms == 0xFFFF) {
        j.null("rtt_ms");
    } else {
        j.unum("rtt_ms", t.ack_rtt_ms);
    }
    j.unum("lost", t.lost_total).beginArray("samples");
    for (size_t i = 0; i < t.sample_count; ++i) {
        const tb::Sample& s = t.samples[i];
        j.beginObject().unum("id", s.sensor_id).str("name", tb::sensorName(s.sensor_id)).milli("v", s.value_milli);
        j.boolean("valid", s.sflags & tb::sample_flags::kValid).boolean("sim", s.sflags & tb::sample_flags::kSimulated);
        j.boolean("inj", s.sflags & tb::sample_flags::kOverridden).endObject();
    }
    j.endArray().endObject();
    emit(j);
}

void Gateway::forwardEvent(const tb::FrameView& f, uint32_t now)
{
    tb::Event e;
    if (!tb::decodeEvent(f.payload, f.hdr.payload_len, e)) {
        return;
    }
    ++st_.events;
    char buf[kJsonCap];
    tb::JsonWriter j(buf, sizeof buf);
    j.beginObject().str("type", "event").unum("t", now).unum("node", f.hdr.node_id).unum("seq", f.hdr.seq);
    j.unum("up", f.hdr.uptime_ms).str("code", eventCodeName(e.code));
    switch (static_cast<tb::EventCode>(e.code)) {
        case tb::EventCode::Boot:
            j.str("reset_reason", tb::resetReasonName(static_cast<esp_reset_reason_t>(e.arg0)));
            j.boolean("abnormal", e.arg1 != 0).unum("boot_count", e.arg2);
            break;
        case tb::EventCode::StateChange:
            j.str("from", tb::linkStateName(static_cast<tb::LinkState>(e.arg0)));
            j.str("to", tb::linkStateName(static_cast<tb::LinkState>(e.arg1))).unum("cause", e.arg2);
            break;
        case tb::EventCode::SensorFault: j.str("sensor", tb::sensorName(e.arg1)).boolean("faulted", e.arg0 != 0); break;
        case tb::EventCode::WifiLost: j.unum("outage_ms", e.arg2); break;
    }
    j.endObject();
    emit(j);
}

void Gateway::onReliable(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now)
{
    // A fresh BOOT event means Node A restarted and its seq began again at 0: reset the window
    // before classifying, otherwise the new frames could be mistaken for old duplicates.
    const bool boot_event = f.hdr.type == tb::MsgType::Event && f.hdr.payload_len > 0 &&
                            f.payload[0] == static_cast<uint8_t>(tb::EventCode::Boot) &&
                            !(f.hdr.flags & tb::frame_flags::kRetransmit);
    if (boot_event) {
        peer_.rx.reset();
    }
    const tb::SeqVerdict v = peer_.rx.onFrame(f.hdr.seq, f.hdr.uptime_ms);
    if (v == tb::SeqVerdict::New) {
        ++st_.ok;
        if (f.hdr.type == tb::MsgType::Telemetry) {
            forwardTelemetry(f, now);
        } else {
            forwardEvent(f, now);
        }
    } else if (v == tb::SeqVerdict::Duplicate) {
        ++st_.dup;
    } else {
        ++st_.stale;
    }

    if ((f.hdr.flags & tb::frame_flags::kAckReq) && fault_.allowAck(now)) {
        tb::Ack a;
        a.acked_seq = f.hdr.seq;
        a.status = static_cast<uint8_t>(v == tb::SeqVerdict::New ? tb::AckStatus::Ok : tb::AckStatus::Duplicate);
        a.rx_window = peer_.rx.window().inOrderRun();
        uint8_t p[tb::Ack::kSize];
        tb::encodeAck(a, p, sizeof p);
        sendFrame(tb::MsgType::Ack, 0, p, sizeof p, from, now, false);
        ++st_.acks_sent;
    }
}

void Gateway::onAck(const tb::FrameView& f, uint32_t now)
{
    tb::Ack a;
    if (!tb::decodeAck(f.payload, f.hdr.payload_len, a)) {
        return;
    }
    if (!cmd_tx_.onAck(a.acked_seq, now)) {
        return;  // late duplicate ACK for a command already completed
    }
    for (PendingCmd& p : pending_) {
        if (!p.used || p.seq != a.acked_seq) {
            continue;
        }
        p.used = false;
        const bool ok = a.status != static_cast<uint8_t>(tb::AckStatus::Rejected);
        ok ? ++st_.cmd_acked : ++st_.cmd_rejected;
        char buf[kJsonCap];
        tb::JsonWriter j(buf, sizeof buf);
        j.beginObject().str("type", "resp").num("id", p.host_id).str("cmd", p.name).boolean("ok", ok);
        j.str("node_status", ackStatusName(a.status));
        if (!ok) {
            j.str("err", "rejected by sensor node");
        }
        j.endObject();
        emit(j);
        return;
    }
}

void Gateway::onDatagram(uint8_t* buf, size_t len, const tb::UdpPeer& from, uint32_t now)
{
    ++st_.rx;
    if (!fault_.onRx(buf, len, now)) {
        return;  // injected drop / blackout
    }
    tb::FrameView f;
    const tb::DecodeError err = tb::decodeFrame(buf, len, f);
    if (err != tb::DecodeError::None) {
        ++st_.err[static_cast<size_t>(err)];
        char ip[16];
        tb::WifiSta::formatIp(from.ip, ip, sizeof ip);
        char out[kJsonCap];
        tb::JsonWriter j(out, sizeof out);
        j.beginObject().str("type", "rx_error").unum("t", now).str("err", tb::decodeErrorName(err));
        j.str("from", ip).unum("len", len).endObject();
        emit(j);
        return;
    }

    if (f.hdr.type == tb::MsgType::Discover) {
        onDiscover(f, from, now);
        return;
    }
    if (!peer_.known || from.ip != peer_.addr.ip) {
        ++st_.foreign;  // not our sensor node (or it has not discovered us yet)
        return;
    }
    peer_.last_rx_ms = now;
    ++peer_.frames;
    if (!peer_.up) {
        peer_.up = true;
        emitLink("up", now);
    }
    switch (f.hdr.type) {
        case tb::MsgType::Telemetry:
        case tb::MsgType::Event: onReliable(f, from, now); break;
        case tb::MsgType::Ack: onAck(f, now); break;
        default: break;
    }
}

void Gateway::poll(uint32_t now)
{
    uint8_t buf[tb::kMaxFrame + 1];
    tb::UdpPeer from;
    uint32_t wait = kSelectMs;
    if (auto d = cmd_tx_.nextDeadlineIn(now)) {
        wait = *d < wait ? *d : wait;
    }
    for (size_t i = 0; i < kMaxRxPerLoop; ++i) {
        const int n = udp_.receive(buf, sizeof buf, from, i == 0 ? wait : 0);
        if (n <= 0) {
            break;
        }
        onDatagram(buf, static_cast<size_t>(n), from, nowMs());
    }
}

void Gateway::service(uint32_t now)
{
    cmd_tx_.poll(
        now,
        [&](const uint8_t* frame, size_t len) {
            if (fault_.allowTx(now)) {
                udp_.sendTo(peer_.addr, frame, len);
            }
        },
        [&](uint32_t seq) {
            for (PendingCmd& p : pending_) {
                if (p.used && p.seq == seq) {
                    p.used = false;
                    ++st_.cmd_timeout;
                    respond(p.host_id, p.name, false, "no ACK from sensor node");
                }
            }
        });

    if (peer_.up && now - peer_.last_rx_ms > cfg::kPeerTimeoutMs) {
        peer_.up = false;
        emitLink("timeout", now);
    }
    if (cfg::kStatsPeriodMs > 0 && static_cast<int32_t>(now - next_stats_ms_) >= 0) {
        next_stats_ms_ = now + cfg::kStatsPeriodMs;
        emitStats(now);
    }
}

void Gateway::run()
{
    tb::TaskWdt wdt;
    emitBoot();

    tb::NvsStore nvs("wifi");
    nvs.getStr("ssid", ssid_, sizeof ssid_);
    nvs.getStr("pass", pass_, sizeof pass_);
    if (ssid_[0] == '\0' && CONFIG_TB_GW_DEFAULT_SSID[0] != '\0') {
        std::snprintf(ssid_, sizeof ssid_, "%s", CONFIG_TB_GW_DEFAULT_SSID);
        std::snprintf(pass_, sizeof pass_, "%s", CONFIG_TB_GW_DEFAULT_PASSWORD);
    }
    if (tb::WifiSta::instance().init(gatewayPostWifi, nullptr) == ESP_OK) {
        connectWifi();
    } else {
        ESP_LOGE(TAG, "Wi-Fi init failed: host commands still work");
    }

    GwMsg m;
    while (true) {
        wdt.feed();
        if (udp_.isOpen()) {
            poll(nowMs());
        }
        const TickType_t wait = udp_.isOpen() ? 0 : pdMS_TO_TICKS(kSelectMs);
        while (xQueueReceive(g_q, &m, wait) == pdTRUE) {
            const uint32_t now = nowMs();
            if (m.kind == MsgKind::Line) {
                onLine(m.line, now);
            } else {
                onWifi(static_cast<tb::WifiEvent>(m.wifi_event), m.reason, now);
            }
            if (wait != 0) {
                break;
            }
        }
        service(nowMs());
    }
}

Gateway g_gw;

void gatewayTask(void*)
{
    g_gw.run();
}

}  // namespace

void gatewayPostLine(const char* line, void*)
{
    GwMsg m{};
    m.kind = MsgKind::Line;
    std::snprintf(m.line, sizeof m.line, "%s", line);
    if (g_q == nullptr || xQueueSend(g_q, &m, pdMS_TO_TICKS(10)) != pdTRUE) {
        static const char kBusy[] = R"({"type":"resp","id":-1,"ok":false,"err":"gateway busy"})";
        SerialLink::instance().writeLine(kBusy, sizeof kBusy - 1);
    }
}

void gatewayPostWifi(tb::WifiEvent ev, uint8_t reason, void*)
{
    GwMsg m{};
    m.kind = MsgKind::Wifi;
    m.wifi_event = static_cast<uint8_t>(ev);
    m.reason = reason;
    if (g_q != nullptr) {
        xQueueSend(g_q, &m, 0);
    }
}

void startGateway()
{
    g_q = xQueueCreate(6, sizeof(GwMsg));
    xTaskCreate(gatewayTask, "udp_gw", 8192, nullptr, 6, nullptr);
}
