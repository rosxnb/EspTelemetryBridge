#include "ble_prov.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "app_config.hpp"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "rtos_util.hpp"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" void ble_store_config_init(void);

namespace {

constexpr const char* TAG = "ble_prov";

enum Chr : uintptr_t { kSsid = 1, kPass = 2, kCtrl = 3, kStatus = 4, kInfo = 5 };
constexpr uint8_t kCtrlApply = 0x01;
constexpr uint8_t kCtrlForget = 0x02;

// Base UUID a9e9XXXX-1f3c-4b5e-9d2a-54422d50524f, stored little-endian as NimBLE expects.
constexpr uint8_t kBase[16] = {0x4f, 0x52, 0x50, 0x2d, 0x42, 0x54, 0x2a, 0x9d,
                               0x5e, 0x4b, 0x3c, 0x1f, 0x00, 0x00, 0xe9, 0xa9};

ble_uuid128_t makeUuid(uint16_t short_id) {
    ble_uuid128_t u = {};
    u.u.type = BLE_UUID_TYPE_128;
    std::memcpy(u.value, kBase, sizeof kBase);
    u.value[12] = static_cast<uint8_t>(short_id & 0xFF);
    u.value[13] = static_cast<uint8_t>(short_id >> 8);
    return u;
}

ble_uuid128_t g_svc_uuid;
ble_uuid128_t g_chr_uuid[5];
ble_gatt_chr_def g_chrs[6];  // 5 + terminator
ble_gatt_svc_def g_svcs[2];  // 1 + terminator
uint16_t g_status_handle = 0;

Mutex g_mu;  // guards the credential buffers and status bytes (host task vs link task)
char g_ssid[33];
char g_pass[65];
uint8_t g_status[8];
char g_info[32];
char g_name[24];

BleProv::CredsCallback g_on_creds = nullptr;
BleProv::ForgetCallback g_on_forget = nullptr;
void* g_ctx = nullptr;

std::atomic<bool> g_inited{false};
std::atomic<bool> g_synced{false};
std::atomic<bool> g_want_adv{false};
std::atomic<bool> g_advertising{false};
std::atomic<uint16_t> g_conn{BLE_HS_CONN_HANDLE_NONE};
uint8_t g_own_addr_type = 0;

int gapEvent(ble_gap_event* event, void* arg);

void startAdvertising() {
    if (!g_synced || !g_want_adv || g_advertising) return;

    ble_hs_adv_fields adv = {};
    adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.uuids128 = &g_svc_uuid;
    adv.num_uuids128 = 1;
    adv.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&adv);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields rc=%d", rc);
        return;
    }
    // Name goes into the scan response: flags + 128-bit UUID already use 21 of the 31 adv bytes.
    ble_hs_adv_fields rsp = {};
    rsp.name = reinterpret_cast<const uint8_t*>(g_name);
    rsp.name_len = static_cast<uint8_t>(std::strlen(g_name));
    rsp.name_is_complete = 1;
    rsp.tx_pwr_lvl_is_present = 1;
    rsp.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan rsp rc=%d", rc);
        return;
    }

    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(g_own_addr_type, nullptr, BLE_HS_FOREVER, &params, gapEvent, nullptr);
    if (rc == 0) {
        g_advertising = true;
        ESP_LOGI(TAG, "advertising as \"%s\"", g_name);
    } else {
        ESP_LOGE(TAG, "adv start rc=%d", rc);
    }
}

int gapEvent(ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            g_advertising = false;  // connectable advertising stops on connection
            if (event->connect.status == 0) {
                g_conn = event->connect.conn_handle;
                ESP_LOGI(TAG, "client connected (handle %d)", event->connect.conn_handle);
            } else {
                startAdvertising();
            }
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "client disconnected (reason 0x%x)", event->disconnect.reason);
            g_conn = BLE_HS_CONN_HANDLE_NONE;
            startAdvertising();
            break;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            g_advertising = false;
            startAdvertising();
            break;
        case BLE_GAP_EVENT_SUBSCRIBE:
            ESP_LOGI(TAG, "subscribe attr %d notify=%d", event->subscribe.attr_handle, event->subscribe.cur_notify);
            break;
        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "mtu %d", event->mtu.value);
            break;
        default:
            break;
    }
    return 0;
}

int writeString(ble_gatt_access_ctxt* ctxt, char* dst, size_t max_len, size_t min_len) {
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len < min_len || len > max_len) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    char tmp[65];
    uint16_t copied = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, tmp, sizeof tmp - 1, &copied) != 0) return BLE_ATT_ERR_UNLIKELY;
    tmp[copied] = '\0';
    if (std::strlen(tmp) != copied) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;  // embedded NUL
    LockGuard g(g_mu);
    std::memcpy(dst, tmp, copied + 1u);
    return 0;
}

int access(uint16_t, uint16_t, ble_gatt_access_ctxt* ctxt, void* arg) {
    const auto chr = static_cast<Chr>(reinterpret_cast<uintptr_t>(arg));
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        LockGuard g(g_mu);
        if (chr == kStatus) return os_mbuf_append(ctxt->om, g_status, sizeof g_status) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        if (chr == kInfo) return os_mbuf_append(ctxt->om, g_info, std::strlen(g_info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    switch (chr) {
        case kSsid: {
            const int rc = writeString(ctxt, g_ssid, 32, 1);
            if (rc == 0) ESP_LOGI(TAG, "SSID written");
            return rc;
        }
        case kPass: {
            const int rc = writeString(ctxt, g_pass, 64, 0);
            if (rc == 0) ESP_LOGI(TAG, "password written (%u bytes)", static_cast<unsigned>(std::strlen(g_pass)));
            return rc;
        }
        case kCtrl: {
            if (OS_MBUF_PKTLEN(ctxt->om) != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            uint8_t op = 0;
            uint16_t n = 0;
            ble_hs_mbuf_to_flat(ctxt->om, &op, 1, &n);
            if (op == kCtrlApply) {
                char ssid[33];
                char pass[65];
                {
                    LockGuard g(g_mu);
                    std::memcpy(ssid, g_ssid, sizeof ssid);
                    std::memcpy(pass, g_pass, sizeof pass);
                }
                if (ssid[0] == '\0') return BLE_ATT_ERR_WRITE_NOT_PERMITTED;  // SSID first
                ESP_LOGI(TAG, "APPLY for \"%s\"", ssid);
                if (g_on_creds != nullptr) g_on_creds(ssid, pass, g_ctx);
                return 0;
            }
            if (op == kCtrlForget) {
                if (g_on_forget != nullptr) g_on_forget(g_ctx);
                return 0;
            }
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
        default:
            return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
}

void buildGattTable() {
    g_svc_uuid = makeUuid(0x0000);
#if CONFIG_TB_PROV_REQUIRE_ENCRYPTION
    constexpr ble_gatt_chr_flags kWrite = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC;
#else
    constexpr ble_gatt_chr_flags kWrite = BLE_GATT_CHR_F_WRITE;
#endif
    const ble_gatt_chr_flags flags[5] = {kWrite, kWrite, kWrite, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                                         BLE_GATT_CHR_F_READ};
    std::memset(g_chrs, 0, sizeof g_chrs);
    for (int i = 0; i < 5; ++i) {
        g_chr_uuid[i] = makeUuid(static_cast<uint16_t>(i + 1));
        g_chrs[i].uuid = &g_chr_uuid[i].u;
        g_chrs[i].access_cb = access;
        g_chrs[i].arg = reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1));
        g_chrs[i].flags = flags[i];
    }
    g_chrs[kStatus - 1].val_handle = &g_status_handle;
    std::memset(g_svcs, 0, sizeof g_svcs);
    g_svcs[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    g_svcs[0].uuid = &g_svc_uuid.u;
    g_svcs[0].characteristics = g_chrs;
}

void onSync() {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &g_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "address setup failed rc=%d", rc);
        return;
    }
    g_synced = true;
    startAdvertising();
}

void onReset(int reason) {
    ESP_LOGW(TAG, "host reset, reason %d", reason);
    g_synced = false;
    g_advertising = false;
}

void hostTask(void*) {
    nimble_port_run();  // returns only after nimble_port_stop()
    nimble_port_freertos_deinit();
}

}  // namespace

BleProv& BleProv::instance() {
    static BleProv p;
    return p;
}

bool BleProv::advertising() const {
    return g_advertising.load() || g_conn.load() != BLE_HS_CONN_HANDLE_NONE;
}

bool BleProv::initialised() const {
    return g_inited.load();
}

esp_err_t BleProv::start(const char* name, CredsCallback on_creds, ForgetCallback on_forget, void* ctx) {
    g_on_creds = on_creds;
    g_on_forget = on_forget;
    g_ctx = ctx;
    std::snprintf(g_name, sizeof g_name, "%s", name);
    g_want_adv = true;

    if (g_inited) {
        startAdvertising();
        return ESP_OK;
    }

    std::snprintf(g_info, sizeof g_info, "TB-NodeA fw%u.%u id%02X", cfg::kFwMajor, cfg::kFwMinor, cfg::kNodeId);
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.reset_cb = onReset;
    ble_hs_cfg.sync_cb = onSync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;  // "Just Works" when encryption is required
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_sc = 1;

    buildGattTable();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(g_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(g_svcs);
    if (rc == 0) rc = ble_svc_gap_device_name_set(g_name);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT setup rc=%d", rc);
        return ESP_FAIL;
    }
    ble_store_config_init();
    nimble_port_freertos_init(hostTask);
    g_inited = true;
    ESP_LOGI(TAG, "NimBLE started");
    return ESP_OK;
}

void BleProv::stop() {
    g_want_adv = false;
    if (!g_inited) return;
    if (g_advertising.exchange(false)) ble_gap_adv_stop();
    const uint16_t conn = g_conn.load();
    if (conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    ESP_LOGI(TAG, "provisioning closed");
}

void BleProv::setStatus(ProvState st, uint8_t link_state, uint8_t reason, int8_t rssi, uint32_t ip) {
    {
        LockGuard g(g_mu);
        g_status[0] = static_cast<uint8_t>(st);
        g_status[1] = link_state;
        g_status[2] = reason;
        g_status[3] = static_cast<uint8_t>(rssi);
        std::memcpy(&g_status[4], &ip, 4);  // network byte order: first octet first
    }
    if (g_inited && g_synced && g_status_handle != 0) ble_gatts_chr_updated(g_status_handle);
}
