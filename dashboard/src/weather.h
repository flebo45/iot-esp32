#pragma once
#include <cstdint>
#include <ctime>

constexpr uint8_t FORECAST_DAYS = 2; // number of forecasted days to fetch from OpenMeteo API

struct DayForecast {
    float max_temperature; // Maximum temperature of the day in Celsius
    float min_temperature; // Minimum temperature of the day in Celsius
    uint8_t precipitation_probability; // Probability of precipitation in percentage
    uint8_t weather_code; // Weather code for the day according to OpenMeteo API
};

struct Weather {
    float current_temperature; // Temperature in Celsius
    uint8_t current_weather_code; // Weather code according to OpenMeteo API
    DayForecast forecasted_days[FORECAST_DAYS]; // Forecast today and the next day
    unsigned long fetched_at_ms; // Timestamp in milliseconds when the weather data was fetched
    time_t fetched_at = 0;       // Local time of the fetch, 0 if fetched before the first NTP sync
    bool valid = false;        // True if the weather data is valid, false otherwise
};


// WMO weather code (Open-Meteo) -> short Italian text, fits a 200 px column. Icons in step 4c.
inline const char *weatherText(uint8_t code) {
    switch (code) {
        case 0:  return "sereno";
        case 1:  return "poco nuvoloso";
        case 2:  return "nuvoloso";
        case 3:  return "coperto";
        case 45: case 48: return "nebbia";
        case 51: case 53: case 55: return "pioggerella";
        case 56: case 57: return "pioggerella gelata";
        case 61: return "pioggia debole";
        case 63: return "pioggia";
        case 65: return "pioggia forte";
        case 66: case 67: return "pioggia gelata";
        case 71: case 73: case 75: case 77: return "neve";
        case 80: case 81: case 82: return "rovesci";
        case 85: case 86: return "rovesci di neve";
        case 95: return "temporale";
        case 96: case 99: return "temporale e grandine";
        default: return "--";
    }
}
