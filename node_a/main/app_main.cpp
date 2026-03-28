// Node A (ESP32-C6) sensor node — M0 scaffold: proves the shared protocol component builds and runs on target.
#include "esp_log.h"
#include "tb/protocol.hpp"

static const char* TAG = "node_a";

extern "C" void app_main(void) {
    tb::Event ev;
    ev.code = static_cast<uint8_t>(tb::EventCode::Boot);
    uint8_t payload[tb::Event::kSize];
    const size_t plen = tb::encodeEvent(ev, payload, sizeof payload);

    tb::Header hdr;
    hdr.type = tb::MsgType::Event;
    uint8_t frame[tb::kMaxFrame];
    const size_t n = tb::encodeFrame(hdr, payload, plen, frame, sizeof frame);

    tb::FrameView fv;
    const tb::DecodeError err = tb::decodeFrame(frame, n, fv);
    ESP_LOGI(TAG, "protocol self-test: %u-byte frame, decode=%s", static_cast<unsigned>(n), tb::decodeErrorName(err));
}
