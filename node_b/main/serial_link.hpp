#pragma once
// Host serial link on UART0 (the DevKit's USB-UART bridge).
//
// Output: every line goes through one FreeRTOS message buffer drained by a single writer task, so
// lines from different tasks can never interleave. Producers never block: if the buffer is full the
// line is dropped and counted. ESP-IDF log output is captured with esp_log_set_vprintf() and
// re-emitted as {"type":"log",...} lines through the same path.
//
// Input: a reader task assembles newline-terminated lines (max 200 chars) and hands them to a callback.

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

class SerialLink
{
public:
    using LineCallback = void (*)(const char* line, void* ctx);

    static SerialLink& instance();

    esp_err_t init(int baud);
    void startRx(LineCallback cb, void* ctx);

    /// Queue one line (newline appended). Never blocks for more than a few ms; false if dropped.
    bool writeLine(const char* s, size_t len);

    uint32_t droppedLines() const { return dropped_; }
    uint32_t rxOverflows() const { return rx_overflows_; }

private:
    SerialLink() = default;
    static void txTask(void* arg);
    static void rxTask(void* arg);
    static int logHook(const char* fmt, va_list ap);

    void* msgbuf_ = nullptr;  // MessageBufferHandle_t
    void* mutex_ = nullptr;   // SemaphoreHandle_t
    LineCallback cb_ = nullptr;
    void* ctx_ = nullptr;
    volatile uint32_t dropped_ = 0;
    volatile uint32_t rx_overflows_ = 0;
};
