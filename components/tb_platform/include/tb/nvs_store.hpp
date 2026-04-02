#pragma once
// RAII wrapper over one NVS namespace. Each call opens/closes the handle so the object can be
// used from any task without holding an NVS handle across blocking calls.

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

namespace tb {

class NvsStore {
public:
    /// nvs_flash_init() with the standard "erase on version/page mismatch" recovery.
    static esp_err_t initFlash();

    explicit NvsStore(const char* ns) : ns_(ns) {}

    /// Reads a NUL-terminated string. ESP_ERR_NVS_NOT_FOUND if absent; `out` is "" on failure.
    esp_err_t getStr(const char* key, char* out, size_t cap) const;
    esp_err_t setStr(const char* key, const char* value) const;
    esp_err_t getU32(const char* key, uint32_t& out) const;
    esp_err_t setU32(const char* key, uint32_t value) const;
    esp_err_t erase(const char* key) const;
    esp_err_t eraseAll() const;

private:
    const char* ns_;
};

}  // namespace tb
