#include "adc_unit.hpp"

#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

namespace
{
constexpr const char* TAG = "adc";
constexpr adc_atten_t kAtten = ADC_ATTEN_DB_12;
}  // namespace

AdcUnit& AdcUnit::instance()
{
    static AdcUnit unit;
    return unit;
}

esp_err_t AdcUnit::ensureUnit()
{
    if (unit_ != nullptr) return ESP_OK;
    adc_oneshot_unit_init_cfg_t cfg = {};
    cfg.unit_id = ADC_UNIT_1;
    cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
    return adc_oneshot_new_unit(&cfg, &unit_);
}

esp_err_t AdcUnit::addPin(int gpio, adc_channel_t& channel)
{
    esp_err_t err = ensureUnit();
    if (err != ESP_OK) return err;

    adc_unit_t unit_id;
    err = adc_oneshot_io_to_channel(gpio, &unit_id, &channel);
    if (err != ESP_OK || unit_id != ADC_UNIT_1) {
        ESP_LOGE(TAG, "GPIO%d is not an ADC1 pin", gpio);
        return ESP_ERR_INVALID_ARG;
    }
    adc_oneshot_chan_cfg_t ch = {};
    ch.atten = kAtten;
    ch.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_oneshot_config_channel(unit_, channel, &ch);
    if (err != ESP_OK) return err;

    if (static_cast<size_t>(channel) < sizeof(cali_) / sizeof(cali_[0]) && cali_[channel] == nullptr) {
        esp_err_t cerr = ESP_ERR_NOT_SUPPORTED;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t cc = {};
        cc.unit_id = ADC_UNIT_1;
        cc.chan = channel;
        cc.atten = kAtten;
        cc.bitwidth = ADC_BITWIDTH_DEFAULT;
        cerr = adc_cali_create_scheme_curve_fitting(&cc, &cali_[channel]);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_line_fitting_config_t lc = {};
        lc.unit_id = ADC_UNIT_1;
        lc.atten = kAtten;
        lc.bitwidth = ADC_BITWIDTH_DEFAULT;
        cerr = adc_cali_create_scheme_line_fitting(&lc, &cali_[channel]);
#endif
        if (cerr != ESP_OK) {
            ESP_LOGW(TAG, "GPIO%d: no eFuse calibration (%s), using linear estimate", gpio, esp_err_to_name(cerr));
            cali_[channel] = nullptr;
        }
    }
    ESP_LOGI(TAG, "GPIO%d -> ADC1_CH%d (%s)", gpio, static_cast<int>(channel),
             calibrated(channel) ? "calibrated" : "uncalibrated");
    return ESP_OK;
}

bool AdcUnit::calibrated(adc_channel_t channel) const
{
    return static_cast<size_t>(channel) < sizeof(cali_) / sizeof(cali_[0]) && cali_[channel] != nullptr;
}

esp_err_t AdcUnit::readMv(adc_channel_t channel, int oversample, int& mv)
{
    if (unit_ == nullptr) return ESP_ERR_INVALID_STATE;
    if (oversample < 1) oversample = 1;
    int32_t acc = 0;
    for (int i = 0; i < oversample; ++i) {
        int raw = 0;
        const esp_err_t err = adc_oneshot_read(unit_, channel, &raw);
        if (err != ESP_OK) return err;
        acc += raw;
    }
    const int raw_avg = static_cast<int>(acc / oversample);
    if (calibrated(channel)) return adc_cali_raw_to_voltage(cali_[channel], raw_avg, &mv);
    mv = raw_avg * 3100 / 4095;  // nominal full scale at 12 dB attenuation
    return ESP_OK;
}
