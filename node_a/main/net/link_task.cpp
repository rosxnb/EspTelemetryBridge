// Link task: owns tb::LinkFsm, the Wi-Fi station, BLE provisioning and the UDP socket.
//
// Single-threaded by design: every radio-facing decision happens here, so the protocol state
// (sequence numbers, in-flight frames, peer address) needs no locking. Other tasks reach it only
// through a FreeRTOS queue. The loop waits in select() for at most 20 ms, then services timers;
// nothing in it blocks without a bound.
#include "net/link_task.hpp"

#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "app_config.hpp"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "net/ble_prov.hpp"
#include "tb/ack_tracker.hpp"
#include "tb/boot_info.hpp"
#include "tb/byte_io.hpp"
#include "tb/fault_injector.hpp"
#include "tb/nvs_store.hpp"
#include "tb/seq_window.hpp"
#include "tb/task_wdt.hpp"
#include "tb/udp_link.hpp"
#include "tb/wifi_sta.hpp"

namespace {

constexpr const char* TAG = "link";
constexpr const char* kNvsNs = "wifi";
constexpr uint32_t kSelectMs = 20;
constexpr size_t kMaxRxPerLoop = 8;
constexpr size_t kEventRing = 8;

enum class EvType : uint8_t { Wifi, Creds, Forget, SensorFault };

struct Ev {
    EvType type;
    uint8_t a;  // Wifi: tb::WifiEvent, SensorFault: sensor id
    uint8_t b;  // Wifi: reason, SensorFault: faulted
    char ssid[33];
    char pass[65];
};

QueueHandle_t g_q = nullptr;

void postEv(const Ev& ev) {
    if (g_q == nullptr || xQueueSend(g_q, &ev, 0) != pdTRUE) ESP_LOGW(TAG, "event queue full, dropped");
}

void scheduleReboot(uint32_t delay_ms) {
    ESP_LOGW(TAG, "rebooting in %lu ms", static_cast<unsigned long>(delay_ms));
    static esp_timer_handle_t timer = nullptr;
    if (timer == nullptr) {
        esp_timer_create_args_t a = {};
        a.callback = [](void*) { esp_restart(); };
        a.name = "reboot";
        if (esp_timer_create(&a, &timer) != ESP_OK) esp_restart();
    }
    esp_timer_stop(timer);
    esp_timer_start_once(timer, static_cast<uint64_t>(delay_ms) * 1000);
}

void onWifi(tb::WifiEvent e, uint8_t reason, void*) {
    Ev ev{};
    ev.type = EvType::Wifi;
    ev.a = static_cast<uint8_t>(e);
    ev.b = reason;
    postEv(ev);
}

void onBleCreds(const char* ssid, const char* pass, void*) {
    Ev ev{};
    ev.type = EvType::Creds;
    std::snprintf(ev.ssid, sizeof ev.ssid, "%s", ssid);
    std::snprintf(ev.pass, sizeof ev.pass, "%s", pass);
    postEv(ev);
}

void onBleForget(void*) {
    linkPostForget();
}

struct Creds {
    char ssid[33] = {};
    char pass[65] = {};
    bool valid() const { return ssid[0] != '\0'; }
};

tb::AckTrackerConfig trackerConfig() {
    tb::AckTrackerConfig c;
    c.base_rto_ms = cfg::kAckTimeoutMs;
    c.max_retries = cfg::kMaxRetries;
    c.max_in_flight = cfg::kMaxInFlight;
    return c;
}

class Link {
public:
    void run();

private:
    // --- state machine plumbing
    bool feed(tb::LinkEvent ev, uint32_t now);
    void enter(const tb::LinkTransition& t, uint32_t now);
    void handle(const Ev& ev, uint32_t now);

    // --- provisioning
    void startProvisioning();
    void bleStatus(ProvState st, uint8_t reason = 0);

    // --- network
    void openSocket();
    void closeSocket();
    void pollNetwork(uint32_t now);
    void onDatagram(uint8_t* buf, size_t len, const tb::UdpPeer& from, uint32_t now);
    void onCommand(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now);
    tb::AckStatus execute(const tb::Command& c, uint32_t now);
    bool sendReliable(tb::MsgType type, const uint8_t* payload, size_t len, uint32_t now);
    void sendAck(const tb::UdpPeer& to, uint32_t seq, tb::AckStatus st, uint32_t now);
    void sendDiscover(uint32_t now);
    void sendTelemetry(uint32_t now);
    void queueEvent(tb::EventCode code, uint8_t a0, uint8_t a1, uint32_t a2);
    void flushEvents(uint32_t now);
    void serviceTimers(uint32_t now);
    void publishStats();
    void refreshShared();

    tb::LinkFsm fsm_;
    Creds creds_;
    bool provisioned_this_boot_ = false;

    tb::UdpLink udp_;
    tb::UdpPeer gateway_;
    tb::UdpPeer static_gateway_;
    tb::AckTracker tracker_{trackerConfig()};
    tb::Backoff disc_backoff_{1000, 8000};
    tb::SeqWindow cmd_window_;
    uint32_t seq_ = 0;
    uint32_t period_ms_ = cfg::kTelemetryPeriodMs;
    uint32_t next_discover_ms_ = 0;
    uint32_t next_telemetry_ms_ = 0;
    uint32_t last_refresh_ms_ = 0;
    uint32_t wifi_lost_at_ms_ = 0;
    bool boot_event_queued_ = false;

    tb::Event events_[kEventRing];
    size_t ev_head_ = 0;
    size_t ev_count_ = 0;
    uint32_t events_dropped_ = 0;

    uint32_t rx_bad_ = 0;
    uint32_t cmds_ = 0;
    uint32_t tx_skipped_ = 0;
    uint32_t lost_ = 0;
};

// ------------------------------------------------------------------------------------------------
// State machine
// ------------------------------------------------------------------------------------------------

bool Link::feed(tb::LinkEvent ev, uint32_t now) {
    if (auto t = fsm_.onEvent(ev, now)) {
        enter(*t, now);
        return true;
    }
    return false;
}

void Link::enter(const tb::LinkTransition& t, uint32_t now) {
    publishTransition(t, now);
    queueEvent(tb::EventCode::StateChange, static_cast<uint8_t>(t.from), static_cast<uint8_t>(t.to),
               static_cast<uint32_t>(t.cause));
    tb::WifiSta& wifi = tb::WifiSta::instance();

    // Leaving the online states: the socket and in-flight frames belong to a dead path.
    const bool online = t.to == tb::LinkState::Discovering || t.to == tb::LinkState::Linked ||
                        t.to == tb::LinkState::Degraded;
    if (!online) {
        closeSocket();
        tracker_.clear();
        gateway_ = tb::UdpPeer{};
    }

    switch (t.to) {
        case tb::LinkState::Provisioning:
            if (!fsm_.hasCreds()) wifi.disconnect();
            startProvisioning();
            break;

        case tb::LinkState::WifiConnecting:
            if (t.cause == tb::LinkEvent::CredsPresent || t.cause == tb::LinkEvent::CredsReceived) {
                wifi.connect(creds_.ssid, creds_.pass);
            }
            if (t.cause == tb::LinkEvent::WifiDisconnected) wifi_lost_at_ms_ = now;
            bleStatus(ProvState::Connecting);
            break;

        case tb::LinkState::Discovering:
            if (BleProv::instance().advertising() || provisioned_this_boot_) {
                bleStatus(ProvState::Connected);
                BleProv::instance().stop();
#if CONFIG_TB_PROV_REBOOT_AFTER
                if (provisioned_this_boot_) {
                    scheduleReboot(3000);  // let the client read the final status first
                    break;
                }
#endif
            }
            openSocket();
            tracker_.clear();
            gateway_ = tb::UdpPeer{};
            disc_backoff_.reset();
            next_discover_ms_ = now;
            break;

        case tb::LinkState::Linked:
            if (t.from == tb::LinkState::Discovering) {
                next_telemetry_ms_ = now;
                if (!boot_event_queued_) {
                    const tb::BootInfo& b = tb::bootInfo();
                    queueEvent(tb::EventCode::Boot, static_cast<uint8_t>(b.reason),
                               tb::isAbnormalReset(b.reason) ? 1 : 0, b.boot_count);
                    boot_event_queued_ = true;
                }
                if (wifi_lost_at_ms_ != 0) {
                    queueEvent(tb::EventCode::WifiLost, 0, 0, now - wifi_lost_at_ms_);  // outage duration
                    wifi_lost_at_ms_ = 0;
                }
            }
            break;

        default:
            break;
    }
    refreshShared();
}

void Link::handle(const Ev& ev, uint32_t now) {
    switch (ev.type) {
        case EvType::Wifi: {
            const auto we = static_cast<tb::WifiEvent>(ev.a);
            ESP_LOGI(TAG, "wifi %s (reason %u)", tb::wifiEventName(we), ev.b);
            if (we == tb::WifiEvent::GotIp) {
                if (!BleProv::instance().initialised() && CONFIG_TB_WIFI_LOW_LATENCY) {
                    tb::WifiSta::instance().setLowLatency(true);
                }
                feed(tb::LinkEvent::WifiConnected, now);
            } else if (we == tb::WifiEvent::Disconnected) {
                feed(tb::LinkEvent::WifiDisconnected, now);
            } else {
                bleStatus(ProvState::Failed, ev.b);
                feed(tb::LinkEvent::WifiConnectFailed, now);
            }
            break;
        }
        case EvType::Creds: {
            std::snprintf(creds_.ssid, sizeof creds_.ssid, "%s", ev.ssid);
            std::snprintf(creds_.pass, sizeof creds_.pass, "%s", ev.pass);
            tb::NvsStore nvs(kNvsNs);
            const esp_err_t e1 = nvs.setStr("ssid", creds_.ssid);
            const esp_err_t e2 = nvs.setStr("pass", creds_.pass);
            ESP_LOGI(TAG, "credentials for \"%s\" stored (%s)", creds_.ssid,
                     (e1 == ESP_OK && e2 == ESP_OK) ? "ok" : "NVS error");
            provisioned_this_boot_ = true;
            bleStatus(ProvState::Applying);
            // Already in WifiConnecting (with old creds) means no transition: reconnect explicitly.
            if (!feed(tb::LinkEvent::CredsReceived, now)) tb::WifiSta::instance().connect(creds_.ssid, creds_.pass);
            break;
        }
        case EvType::Forget:
            ESP_LOGW(TAG, "forgetting Wi-Fi credentials");
            tb::NvsStore(kNvsNs).eraseAll();
            creds_ = Creds{};
            feed(tb::LinkEvent::ForgetCreds, now);
            break;
        case EvType::SensorFault:
            queueEvent(tb::EventCode::SensorFault, ev.b, ev.a, 0);
            break;
    }
}

// ------------------------------------------------------------------------------------------------
// Provisioning
// ------------------------------------------------------------------------------------------------

void Link::bleStatus(ProvState st, uint8_t reason) {
    BleProv& ble = BleProv::instance();
    if (!ble.initialised()) return;
    tb::WifiSta& w = tb::WifiSta::instance();
    ble.setStatus(st, static_cast<uint8_t>(fsm_.state()), reason, w.rssi(), w.ipv4());
}

void Link::startProvisioning() {
    BleProv& ble = BleProv::instance();
    if (!ble.initialised()) tb::WifiSta::instance().setLowLatency(false);  // coexistence needs modem sleep
    uint8_t mac[6];
    tb::WifiSta::instance().mac(mac);
    char name[24];
    std::snprintf(name, sizeof name, "TB-NodeA-%02X%02X", mac[4], mac[5]);
    if (ble.start(name, onBleCreds, onBleForget, nullptr) != ESP_OK) {
        ESP_LOGE(TAG, "BLE provisioning unavailable");
        return;
    }
    bleStatus(ProvState::WaitingCreds);
}

// ------------------------------------------------------------------------------------------------
// Network
// ------------------------------------------------------------------------------------------------

void Link::openSocket() {
    if (!udp_.isOpen() && !udp_.open(cfg::kDataPort)) ESP_LOGE(TAG, "UDP socket unavailable");
}

void Link::closeSocket() {
    udp_.close();
}

void Link::queueEvent(tb::EventCode code, uint8_t a0, uint8_t a1, uint32_t a2) {
    if (ev_count_ == kEventRing) {  // drop the oldest: recent history is more useful
        ev_head_ = (ev_head_ + 1) % kEventRing;
        --ev_count_;
        ++events_dropped_;
    }
    tb::Event& e = events_[(ev_head_ + ev_count_) % kEventRing];
    e.code = static_cast<uint8_t>(code);
    e.arg0 = a0;
    e.arg1 = a1;
    e.arg2 = a2;
    ++ev_count_;
}

void Link::flushEvents(uint32_t now) {
    while (ev_count_ > 0 && fsm_.linkUsable() && tracker_.canSend()) {
        uint8_t p[tb::Event::kSize];
        const size_t n = tb::encodeEvent(events_[ev_head_], p, sizeof p);
        if (!sendReliable(tb::MsgType::Event, p, n, now)) break;
        ev_head_ = (ev_head_ + 1) % kEventRing;
        --ev_count_;
    }
}

bool Link::sendReliable(tb::MsgType type, const uint8_t* payload, size_t len, uint32_t now) {
    tb::Header h;
    h.type = type;
    h.flags = tb::frame_flags::kAckReq;
    h.node_id = cfg::kNodeId;
    h.seq = seq_;
    h.uptime_ms = now;
    uint8_t frame[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(h, payload, len, frame, sizeof frame);
    if (n == 0 || !tracker_.track(seq_, frame, n, now)) return false;
    ++seq_;
    // Even if sendto() fails transiently the frame stays tracked and will be retransmitted.
    udp_.sendTo(gateway_, frame, n);
    return true;
}

void Link::sendAck(const tb::UdpPeer& to, uint32_t seq, tb::AckStatus st, uint32_t now) {
    tb::Ack a;
    a.acked_seq = seq;
    a.status = static_cast<uint8_t>(st);
    a.rx_window = cmd_window_.inOrderRun();
    uint8_t p[tb::Ack::kSize];
    tb::encodeAck(a, p, sizeof p);
    tb::Header h;
    h.type = tb::MsgType::Ack;
    h.node_id = cfg::kNodeId;
    h.seq = seq_;  // unreliable frames still consume a seq so the gateway's diagnostics see a timeline
    h.uptime_ms = now;
    uint8_t frame[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(h, p, sizeof p, frame, sizeof frame);
    ++seq_;
    udp_.sendTo(to, frame, n);
}

void Link::sendDiscover(uint32_t now) {
    tb::Hello hello;
    hello.role = 1;
    hello.fw_major = cfg::kFwMajor;
    hello.fw_minor = cfg::kFwMinor;
    hello.caps = 0x01 | (app().oled.ready() ? 0x02 : 0);
    tb::WifiSta::instance().mac(hello.mac.data());
    hello.data_port = cfg::kDataPort;
    uint8_t p[tb::Hello::kSize];
    tb::encodeHello(hello, p, sizeof p);
    tb::Header h;
    h.type = tb::MsgType::Discover;
    h.node_id = cfg::kNodeId;
    h.seq = seq_++;
    h.uptime_ms = now;
    uint8_t frame[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(h, p, sizeof p, frame, sizeof frame);
    udp_.broadcast(cfg::kGatewayPort, frame, n);
    if (static_gateway_.valid()) udp_.sendTo(static_gateway_, frame, n);  // routers that filter broadcast
    ESP_LOGI(TAG, "DISCOVER sent (next in %lu ms)", static_cast<unsigned long>(disc_backoff_.peek()));
}

void Link::sendTelemetry(uint32_t now) {
    if (!tracker_.canSend()) {
        ++tx_skipped_;  // window full: the oldest frames will time out and free slots
        return;
    }
    tb::Telemetry t;
    t.node_state = static_cast<uint8_t>(fsm_.state());
    t.rssi_dbm = tb::WifiSta::instance().rssi();
    const uint32_t heap_kb = esp_get_free_heap_size() / 1024;
    t.free_heap_kb = static_cast<uint16_t>(heap_kb > 0xFFFF ? 0xFFFF : heap_kb);
    t.ack_rtt_ms = tracker_.srttMs();
    t.lost_total = static_cast<uint16_t>(lost_ > 0xFFFF ? 0xFFFF : lost_);
    t.sample_count = static_cast<uint8_t>(app().sensors.snapshot(t.samples.data(), t.samples.size()));
    uint8_t p[tb::kMaxPayload];
    const size_t n = tb::encodeTelemetry(t, p, sizeof p);
    if (n > 0) sendReliable(tb::MsgType::Telemetry, p, n, now);
}

void Link::onDatagram(uint8_t* buf, size_t len, const tb::UdpPeer& from, uint32_t now) {
    tb::FrameView f;
    const tb::DecodeError err = tb::decodeFrame(buf, len, f);
    if (err != tb::DecodeError::None) {
        ++rx_bad_;
        ESP_LOGW(TAG, "rejected %u-byte datagram: %s", static_cast<unsigned>(len), tb::decodeErrorName(err));
        return;
    }

    switch (f.hdr.type) {
        case tb::MsgType::DiscoverReply: {
            tb::Hello hello;
            if (fsm_.state() != tb::LinkState::Discovering || !tb::decodeHello(f.payload, f.hdr.payload_len, hello) ||
                hello.role != 2) {
                return;
            }
            gateway_.ip = from.ip;
            gateway_.port = hello.data_port;
            cmd_window_.reset();
            char ip[16];
            tb::WifiSta::formatIp(gateway_.ip, ip, sizeof ip);
            ESP_LOGI(TAG, "gateway found at %s:%u (fw %u.%u)", ip, gateway_.port, hello.fw_major, hello.fw_minor);
            app().state.update([&](NodeSnapshot& s) { std::snprintf(s.gw_ip, sizeof s.gw_ip, "%s", ip); });
            feed(tb::LinkEvent::PeerFound, now);
            break;
        }
        case tb::MsgType::Ack: {
            if (from.ip != gateway_.ip) return;  // only our gateway may acknowledge
            tb::Ack a;
            if (!tb::decodeAck(f.payload, f.hdr.payload_len, a)) return;
            if (tracker_.onAck(a.acked_seq, now)) feed(tb::LinkEvent::FrameAcked, now);
            break;
        }
        case tb::MsgType::Command:
            if (from.ip != gateway_.ip) return;
            onCommand(f, from, now);
            break;
        default:
            break;  // DISCOVER from other sensor nodes, etc.: not for us
    }
}

void Link::onCommand(const tb::FrameView& f, const tb::UdpPeer& from, uint32_t now) {
    tb::Command c;
    if (!tb::decodeCommand(f.payload, f.hdr.payload_len, c)) return;
    // The gateway retransmits commands whose ACK it missed: execute once, ACK every time.
    if (cmd_window_.check(f.hdr.seq) != tb::SeqVerdict::New) {
        sendAck(from, f.hdr.seq, tb::AckStatus::Duplicate, now);
        return;
    }
    const tb::AckStatus st = execute(c, now);
    sendAck(from, f.hdr.seq, st, now);
    ++cmds_;
}

tb::AckStatus Link::execute(const tb::Command& c, uint32_t now) {
    tb::ByteReader r(c.args.data(), c.arg_len);
    switch (static_cast<tb::CommandId>(c.cmd_id)) {
        case tb::CommandId::SetPeriod: {
            const uint32_t p = r.u32();
            if (!r.ok() || p < 200 || p > 60000) return tb::AckStatus::Rejected;
            period_ms_ = p;
            next_telemetry_ms_ = now + p;
            app().state.update([&](NodeSnapshot& s) { s.period_ms = p; });
            ESP_LOGI(TAG, "CMD period -> %lu ms", static_cast<unsigned long>(p));
            return tb::AckStatus::Ok;
        }
        case tb::CommandId::Inject: {
            const uint8_t id = r.u8();
            const int32_t v = r.i32();
            const uint16_t hold = r.u16();
            if (!r.ok()) return tb::AckStatus::Rejected;
            return app().sensors.inject(id, v, hold, now) ? tb::AckStatus::Ok : tb::AckStatus::Rejected;
        }
        case tb::CommandId::ClearInject: {
            const uint8_t id = r.u8();
            if (!r.ok()) return tb::AckStatus::Rejected;
            app().sensors.clearInject(id);
            return tb::AckStatus::Ok;
        }
        case tb::CommandId::SetLed: {
            const uint8_t m = r.u8();
            if (!r.ok() || m > static_cast<uint8_t>(tb::LedMode::Breathe)) return tb::AckStatus::Rejected;
            app().state.update([&](NodeSnapshot& s) { s.led_mode = static_cast<tb::LedMode>(m); });
            refreshLed();
            return tb::AckStatus::Ok;
        }
        case tb::CommandId::SetProfile: {
            const uint8_t p = r.u8();
            if (!r.ok() || p > static_cast<uint8_t>(tb::SensorProfile::Failing)) return tb::AckStatus::Rejected;
            app().sensors.setProfile(static_cast<tb::SensorProfile>(p));
            return tb::AckStatus::Ok;
        }
        case tb::CommandId::Reboot:
            scheduleReboot(500);  // the ACK goes out first
            return tb::AckStatus::Ok;
        case tb::CommandId::ForgetWifi:
            linkPostForget();  // processed on the next loop, after the ACK is sent
            return tb::AckStatus::Ok;
    }
    return tb::AckStatus::Rejected;
}

void Link::pollNetwork(uint32_t now) {
    uint8_t buf[tb::kMaxFrame + 1];  // +1: an oversize datagram shows up as BadLength, not truncation
    tb::UdpPeer from;
    uint32_t wait = kSelectMs;
    if (auto d = tracker_.nextDeadlineIn(now)) wait = *d < wait ? *d : wait;
    for (size_t i = 0; i < kMaxRxPerLoop; ++i) {
        const int n = udp_.receive(buf, sizeof buf, from, i == 0 ? wait : 0);
        if (n <= 0) break;
        onDatagram(buf, static_cast<size_t>(n), from, nowMs());
    }
}

void Link::serviceTimers(uint32_t now) {
    tracker_.poll(
        now, [&](const uint8_t* frame, size_t len) { udp_.sendTo(gateway_, frame, len); },
        [&](uint32_t seq) {
            ++lost_;
            ESP_LOGW(TAG, "frame %lu lost after %u retries", static_cast<unsigned long>(seq), cfg::kMaxRetries);
            feed(tb::LinkEvent::FrameLost, now);
        });
    if (auto t = fsm_.tick(now)) enter(*t, now);

    if (fsm_.state() == tb::LinkState::Discovering && udp_.isOpen() &&
        static_cast<int32_t>(now - next_discover_ms_) >= 0) {
        sendDiscover(now);
        next_discover_ms_ = now + disc_backoff_.next();
    }
    if (fsm_.linkUsable()) {
        flushEvents(now);
        if (static_cast<int32_t>(now - next_telemetry_ms_) >= 0) {
            sendTelemetry(now);
            next_telemetry_ms_ += period_ms_;
            if (static_cast<int32_t>(now - next_telemetry_ms_) > 0) next_telemetry_ms_ = now + period_ms_;  // no bursts
        }
    }
    if (now - last_refresh_ms_ >= 500) {
        last_refresh_ms_ = now;
        refreshShared();
    }
}

void Link::publishStats() {
    const tb::AckTracker::Stats& st = tracker_.stats();
    const uint16_t rtt = tracker_.srttMs();
    app().state.update([&](NodeSnapshot& s) {
        s.link.seq = seq_;
        s.link.tx = st.tracked;
        s.link.acked = st.acked;
        s.link.retx = st.retransmits;
        s.link.lost = st.lost;
        s.link.rx_bad = rx_bad_;
        s.link.cmds = cmds_;
        s.link.rtt_ms = rtt;
    });
}

void Link::refreshShared() {
    tb::WifiSta& w = tb::WifiSta::instance();
    const int8_t rssi = w.rssi();
    const bool ble = BleProv::instance().advertising();
    char ip[16] = "";
    if (w.hasIp()) tb::WifiSta::formatIp(w.ipv4(), ip, sizeof ip);
    const bool have_gw = gateway_.valid();
    app().state.update([&](NodeSnapshot& s) {
        std::memcpy(s.ip, ip, sizeof s.ip);
        std::memcpy(s.ssid, creds_.ssid, sizeof s.ssid);
        if (!have_gw) s.gw_ip[0] = '\0';
        s.rssi = rssi;
        s.ble_advertising = ble;
    });
    publishStats();
}

void Link::run() {
    tb::TaskWdt wdt;

    tb::NvsStore nvs(kNvsNs);
    nvs.getStr("ssid", creds_.ssid, sizeof creds_.ssid);
    nvs.getStr("pass", creds_.pass, sizeof creds_.pass);
    if (!creds_.valid() && CONFIG_TB_DEFAULT_SSID[0] != '\0') {
        std::snprintf(creds_.ssid, sizeof creds_.ssid, "%s", CONFIG_TB_DEFAULT_SSID);
        std::snprintf(creds_.pass, sizeof creds_.pass, "%s", CONFIG_TB_DEFAULT_PASSWORD);
        ESP_LOGI(TAG, "using Kconfig fallback credentials");
    }
    if (CONFIG_TB_GATEWAY_STATIC_IP[0] != '\0') {
        static_gateway_.ip = inet_addr(CONFIG_TB_GATEWAY_STATIC_IP);
        static_gateway_.port = cfg::kGatewayPort;
        ESP_LOGI(TAG, "static gateway %s:%u", CONFIG_TB_GATEWAY_STATIC_IP, cfg::kGatewayPort);
    }
    app().state.update([&](NodeSnapshot& s) { s.period_ms = period_ms_; });

    if (tb::WifiSta::instance().init(onWifi, nullptr) != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init failed");
        feed(tb::LinkEvent::Fatal, nowMs());
    } else {
        feed(creds_.valid() ? tb::LinkEvent::CredsPresent : tb::LinkEvent::CredsMissing, nowMs());
    }

    Ev ev;
    while (true) {
        wdt.feed();
        if (udp_.isOpen()) {
            pollNetwork(nowMs());
            while (xQueueReceive(g_q, &ev, 0) == pdTRUE) handle(ev, nowMs());
        } else if (xQueueReceive(g_q, &ev, pdMS_TO_TICKS(50)) == pdTRUE) {
            handle(ev, nowMs());
        }
        serviceTimers(nowMs());
    }
}

Link g_link;

void linkTask(void*) {
    g_link.run();
}

}  // namespace

void linkPostForget() {
    Ev ev{};
    ev.type = EvType::Forget;
    postEv(ev);
}

void linkPostSensorFault(uint8_t sensor_id, bool faulted) {
    Ev ev{};
    ev.type = EvType::SensorFault;
    ev.a = sensor_id;
    ev.b = faulted ? 1 : 0;
    postEv(ev);
}

void startLinkTask() {
    g_q = xQueueCreate(8, sizeof(Ev));
    xTaskCreate(linkTask, "link", 6144, nullptr, 6, nullptr);
}
