#pragma once
// Minimal BLE GATT provisioning service on NimBLE (custom, no phone app required: any generic BLE
// client such as nRF Connect, or `tbhost provision` from the Mac, can write the characteristics).
//
//   Service a9e90000-1f3c-4b5e-9d2a-54422d50524f
//     0001 SSID    write        UTF-8, 1..32 bytes
//     0002 PASS    write        UTF-8, 0..64 bytes
//     0003 CTRL    write        0x01 apply (store + connect), 0x02 forget credentials
//     0004 STATUS  read/notify  [prov_state, link_state, reason, rssi(i8), ip0, ip1, ip2, ip3]
//     0005 INFO    read         "TB-NodeA fw1.0 id0A"
//
// The stack is started lazily (only when provisioning is needed) and advertising is stopped once
// the node is online, so a provisioned node normally never runs BLE at all.

#include <cstdint>

#include "esp_err.h"

enum class ProvState : uint8_t
{
    WaitingCreds = 0,
    Applying = 1,
    Connecting = 2,
    Connected = 3,
    Failed = 4
};

class BleProv
{
public:
    using CredsCallback = void (*)(const char* ssid, const char* pass, void* ctx);
    using ForgetCallback = void (*)(void* ctx);

    static BleProv& instance();

    /// Initialise NimBLE on first use and start advertising as `name`.
    esp_err_t start(const char* name, CredsCallback on_creds, ForgetCallback on_forget, void* ctx);
    /// Stop advertising and drop the client connection (stack stays initialised).
    void stop();
    bool advertising() const;
    bool initialised() const;

    /// Update the STATUS characteristic and notify a subscribed client.
    void setStatus(ProvState st, uint8_t link_state, uint8_t reason, int8_t rssi, uint32_t ip_nbo);

private:
    BleProv() = default;
};
