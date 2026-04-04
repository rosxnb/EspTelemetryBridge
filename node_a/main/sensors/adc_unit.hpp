#pragma once
// Shared ADC1 one-shot unit with per-channel calibration. Only the sensor task touches the ADC,
// so no locking is needed here.

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"

class AdcUnit {
public:
    static AdcUnit& instance();

    /// Configure `gpio` (must be on ADC1) with 12 dB attenuation (0..~3.1 V). Returns its channel.
    esp_err_t addPin(int gpio, adc_channel_t& channel);
    /// Average `oversample` conversions and return calibrated millivolts.
    esp_err_t readMv(adc_channel_t channel, int oversample, int& mv);
    bool calibrated(adc_channel_t channel) const;

private:
    AdcUnit() = default;
    esp_err_t ensureUnit();

    adc_oneshot_unit_handle_t unit_ = nullptr;
    adc_cali_handle_t cali_[10] = {};
};
