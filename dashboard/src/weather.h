#pragma once
#include <cstdint>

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
    bool valid = false;        // True if the weather data is valid, false otherwise
};

