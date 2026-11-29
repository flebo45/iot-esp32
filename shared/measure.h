#pragma once
#include <cstdint>
#include <esp_now.h>

// v2 (milestone 5): battery_mv added. Both nodes must be flashed together: a v1 packet is discarded
constexpr uint8_t MEASURE_VERSION = 2;

struct Measure {
    uint8_t version;   // Version of the measure. Should be equal to MEASURE_VERSION else thhe packet is discarded
    uint32_t counter;   // Counter of the measure. +1 at each sending: a hole in the sequence indicates a lost packet
    float temperature; // Temperature in Celsius
    float humidity;    // Humidity in percentage
    float pressure;    // Pressure in hPa
    uint16_t battery_mv; // Battery voltage in mV (LiPo: ~4200 full, ~3300 empty), 0 = not measured
}__attribute__((packed)); // no padding, to have same disposition of fields on all platforms

static_assert(sizeof(Measure) <= ESP_NOW_MAX_DATA_LEN , "Measure struct size exceeds ESP-NOW maximum data length");