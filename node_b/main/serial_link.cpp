#include "serial_link.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tb/json_writer.hpp"
#include "tb/task_wdt.hpp"

namespace
{
constexpr uart_port_t kUart = UART_NUM_0;
constexpr size_t kMsgBufBytes = 8192;
constexpr size_t kMaxLine = 1024;
constexpr size_t kMaxRxLine = 200;
}  // namespace

SerialLink& SerialLink::instance()
{
    static SerialLink s;
    return s;
}

esp_err_t SerialLink::init(int baud)
{
    uart_config_t uc = {};
    uc.baud_rate = baud;
    uc.data_bits = UART_DATA_8_BITS;
    uc.parity = UART_PARITY_DISABLE;
    uc.stop_bits = UART_STOP_BITS_1;
    uc.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uc.source_clk = UART_SCLK_DEFAULT;
    esp_err_t err = uart_driver_install(kUart, 1024, 4096, 0, nullptr, 0);
    if (err == ESP_OK) err = uart_param_config(kUart, &uc);
    if (err != ESP_OK) return err;
    // stdout (printf, panic-free paths) now also goes through the driver instead of poking the FIFO.
    uart_vfs_dev_use_driver(kUart);

    msgbuf_ = xMessageBufferCreate(kMsgBufBytes);
    mutex_ = xSemaphoreCreateMutex();
    if (msgbuf_ == nullptr || mutex_ == nullptr) return ESP_ERR_NO_MEM;
    xTaskCreate(txTask, "ser_tx", 3072, this, 4, nullptr);
    esp_log_set_vprintf(&SerialLink::logHook);
    return ESP_OK;
}

void SerialLink::startRx(LineCallback cb, void* ctx)
{
    cb_ = cb;
    ctx_ = ctx;
    xTaskCreate(rxTask, "ser_rx", 4096, this, 5, nullptr);
}

bool SerialLink::writeLine(const char* s, size_t len)
{
    if (msgbuf_ == nullptr || len == 0 || len >= kMaxLine) {
        ++dropped_;
        return false;
    }
    auto mb = static_cast<MessageBufferHandle_t>(msgbuf_);
    auto mu = static_cast<SemaphoreHandle_t>(mutex_);
    // A message buffer is single-writer; the mutex serialises producers with a short bound.
    if (xSemaphoreTake(mu, pdMS_TO_TICKS(5)) != pdTRUE) {
        ++dropped_;
        return false;
    }
    const size_t sent = xMessageBufferSend(mb, s, len, 0);
    xSemaphoreGive(mu);
    if (sent != len) {
        ++dropped_;
        return false;
    }
    return true;
}

void SerialLink::txTask(void* arg)
{
    auto* self = static_cast<SerialLink*>(arg);
    auto mb = static_cast<MessageBufferHandle_t>(self->msgbuf_);
    tb::TaskWdt wdt;
    static char buf[kMaxLine + 1];
    while (true) {
        wdt.feed();
        const size_t n = xMessageBufferReceive(mb, buf, kMaxLine, pdMS_TO_TICKS(1000));
        if (n == 0) continue;
        buf[n] = '\n';
        uart_write_bytes(kUart, buf, n + 1);  // sole writer: bounded by baud rate
    }
}

void SerialLink::rxTask(void* arg)
{
    auto* self = static_cast<SerialLink*>(arg);
    tb::TaskWdt wdt;
    char line[kMaxRxLine + 1];
    size_t len = 0;
    bool discarding = false;
    uint8_t chunk[64];
    while (true) {
        wdt.feed();
        const int n = uart_read_bytes(kUart, chunk, sizeof chunk, pdMS_TO_TICKS(100));
        for (int i = 0; i < n; ++i) {
            const char c = static_cast<char>(chunk[i]);
            if (c == '\n' || c == '\r') {
                if (!discarding && len > 0) {
                    line[len] = '\0';
                    if (self->cb_ != nullptr) self->cb_(line, self->ctx_);
                }
                len = 0;
                discarding = false;
            } else if (discarding) {
                continue;
            } else if (len == kMaxRxLine) {
                discarding = true;  // overlong line: drop it entirely rather than act on a fragment
                ++self->rx_overflows_;
                static const char kErr[] = R"({"type":"resp","id":-1,"ok":false,"err":"line too long"})";
                self->writeLine(kErr, sizeof kErr - 1);
            } else if (c >= 0x20 && c < 0x7F) {
                line[len++] = c;
            }  // other control bytes are ignored
        }
    }
}

int SerialLink::logHook(const char* fmt, va_list ap)
{
    // Kept small: this runs on the stack of whatever task logged (Wi-Fi, lwIP, esp_timer, ...).
    char msg[128];
    int n = std::vsnprintf(msg, sizeof msg, fmt, ap);
    if (n < 0) return n;
    size_t len = std::strlen(msg);
    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) msg[--len] = '\0';
    if (len == 0) return n;

    char lvl[2] = {'?', '\0'};
    const char* body = msg;
    if (len > 2 && std::strchr("EWIDV", msg[0]) != nullptr && msg[1] == ' ') {
        lvl[0] = msg[0];
        body = msg + 2;
    }
    char out[300];
    tb::JsonWriter j(out, sizeof out);
    j.beginObject().str("type", "log").str("lvl", lvl).str("msg", body).endObject();
    if (j.ok()) instance().writeLine(out, j.size());
    return n;
}
