#include "tb/nvs_store.hpp"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace tb
{
namespace
{

constexpr const char* TAG = "nvs";

class Handle
{
public:
    Handle(const char* ns, nvs_open_mode_t mode) { err_ = nvs_open(ns, mode, &h_); }
    ~Handle()
    {
        if (err_ == ESP_OK) nvs_close(h_);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    esp_err_t err() const { return err_; }
    nvs_handle_t get() const { return h_; }

private:
    nvs_handle_t h_ = 0;
    esp_err_t err_;
};

}  // namespace

esp_err_t NvsStore::initFlash()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition needs erase (%s), erasing", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    return err;
}

esp_err_t NvsStore::getStr(const char* key, char* out, size_t cap) const
{
    if (out == nullptr || cap == 0) return ESP_ERR_INVALID_ARG;
    out[0] = '\0';
    Handle h(ns_, NVS_READONLY);
    if (h.err() != ESP_OK) return h.err();
    size_t len = cap;
    const esp_err_t err = nvs_get_str(h.get(), key, out, &len);
    if (err != ESP_OK) out[0] = '\0';
    return err;
}

esp_err_t NvsStore::setStr(const char* key, const char* value) const
{
    Handle h(ns_, NVS_READWRITE);
    if (h.err() != ESP_OK) return h.err();
    esp_err_t err = nvs_set_str(h.get(), key, value);
    if (err == ESP_OK) err = nvs_commit(h.get());
    return err;
}

esp_err_t NvsStore::getU32(const char* key, uint32_t& out) const
{
    Handle h(ns_, NVS_READONLY);
    if (h.err() != ESP_OK) return h.err();
    return nvs_get_u32(h.get(), key, &out);
}

esp_err_t NvsStore::setU32(const char* key, uint32_t value) const
{
    Handle h(ns_, NVS_READWRITE);
    if (h.err() != ESP_OK) return h.err();
    esp_err_t err = nvs_set_u32(h.get(), key, value);
    if (err == ESP_OK) err = nvs_commit(h.get());
    return err;
}

esp_err_t NvsStore::erase(const char* key) const
{
    Handle h(ns_, NVS_READWRITE);
    if (h.err() != ESP_OK) return h.err();
    esp_err_t err = nvs_erase_key(h.get(), key);
    if (err == ESP_OK) err = nvs_commit(h.get());
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

esp_err_t NvsStore::eraseAll() const
{
    Handle h(ns_, NVS_READWRITE);
    if (h.err() != ESP_OK) return h.err();
    esp_err_t err = nvs_erase_all(h.get());
    if (err == ESP_OK) err = nvs_commit(h.get());
    return err;
}

}  // namespace tb
