// Nodo esterno: FireBeetle 2 ESP32-C6 + BME280.
// One cycle per wake-up, all in setup(): measure -> send via ESP-NOW -> deep sleep.
// Only the RTC_DATA_ATTR variables survive deep sleep; everything else is rebuilt at every wake-up.
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_BME280.h>
#include "measure.h"
#include "secrets.h"
#include <esp_now.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_sleep.h>

// PIN
constexpr int PIN_SDA = 19;
constexpr int PIN_SCL = 20;
constexpr int PIN_BATTERY = 0; // IO0: battery through a 1:2 divider on the FireBeetle 2 C6

// Battery
constexpr int BATTERY_SAMPLES = 16; // the ESP32 ADC is noisy: average several readings

// Deep sleep
constexpr uint32_t SLEEP_INTERVAL_S = 60;      // 60 s for the tests, then 600 (10 min)
constexpr uint32_t COLD_BOOT_DELAY_MS = 2000;  // only at cold boot: window to open the monitor or flash

// Kept in LP SRAM across deep sleep. The initializer runs only at cold boot (power on, RST, flash)
RTC_DATA_ATTR uint32_t measure_counter = 0; // +1 per measurement: the dashboard tells holes, duplicates and reboots apart
RTC_DATA_ATTR uint8_t current_channel = 0;  // last channel that worked ("try and remember"), 0 = unknown

// Written by the send callback (Wi-Fi task), read by setup(): volatile so the compiler re-reads them every time
volatile bool send_done = false; // true when the send callback for the last packet has arrived
volatile esp_now_send_status_t last_send_status = ESP_NOW_SEND_FAIL; // MAC-level result of the last packet

Adafruit_BME280 bme;

[[noreturn]] void goToSleep() {
    // Every path of setup() ends here: on battery, an error must never keep the chip awake
    Serial.printf("Awake %lu ms, sleeping %lu s\n", millis(), (unsigned long)SLEEP_INTERVAL_S);
    Serial.flush(); // otherwise the last lines are lost when USB goes down
    esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_INTERVAL_S * 1000000ULL); // microseconds
    esp_deep_sleep_start();
}

// On the battery node an ESP-IDF error must not halt the chip (shared check() would loop forever):
// print it and sleep, the next wake-up will try again
void checkOrSleep(esp_err_t err, const char *what) {
    if (err != ESP_OK) {
        Serial.printf("%s failed: %s\n", what, esp_err_to_name(err));
        goToSleep();
    }
}

// Battery voltage in mV. Call it BEFORE the radio is on: while transmitting the current draw lowers the voltage
uint16_t readBatteryMv() {
    uint32_t sum = 0;
    for (int i = 0; i < BATTERY_SAMPLES; i++) {
        sum += analogReadMilliVolts(PIN_BATTERY); // already calibrated (eFuse), better than analogRead() + maths
    }
    return (uint16_t)(sum / BATTERY_SAMPLES * 2); // x2: the divider halves the voltage seen by the ADC
}

void onSent(const esp_now_send_info_t *info, esp_now_send_status_t status) {
    // Runs in the Wi-Fi task: only copy the result, no Serial here
    last_send_status = status;
    send_done = true; // written last, so when setup() sees it the status is already set
}

bool sendMeasure(const Measure& measure) {
    // 1. Lower the flag BEFORE sending: from now on, send_done == true can only mean "this packet"
    send_done = false;

    // 2. Return value of esp_now_send(): ESP_OK only means "queued", not "delivered"
    esp_err_t err = esp_now_send(DASHBOARD_ADDRESS, (uint8_t *)&measure, sizeof(Measure));
    if (err != ESP_OK) {
        Serial.printf("#%lu NOT QUEUED: %s\n", (unsigned long)measure.counter, esp_err_to_name(err));
        return false; // no callback will arrive for a packet that was never queued
    }

    // 3. Wait for the send callback, at most 100 ms
    unsigned long start_time = millis();
    while (!send_done && (millis() - start_time < 100)) {
        delay(1);
    }

    // 4. Only now the status refers to this packet: SUCCESS = the S3 radio sent the MAC ACK
    if (!send_done) {
        Serial.printf("#%lu TIMEOUT\n", (unsigned long)measure.counter);
        return false;
    } else if (last_send_status == ESP_NOW_SEND_SUCCESS) {
        Serial.printf("#%lu SUCCESS\n", (unsigned long)measure.counter);
        return true;
    } else {
        Serial.printf("#%lu FAIL\n", (unsigned long)measure.counter);
        return false;
    }
}

bool findChannel(const Measure& measure) {
    // From 1 to 13: set the channel and send. At the first success remember the channel and stop
    for (int i = 1; i <= 13; i++) {
        esp_err_t err = esp_wifi_set_channel(i, WIFI_SECOND_CHAN_NONE);
        Serial.printf("Trying channel %d\n", i);
        if (err != ESP_OK) {
            Serial.printf("Failed to set channel %d\n", i);
            continue;
        }

        if (sendMeasure(measure)) {
            current_channel = i;
            Serial.printf("Found correct channel: %d\n", current_channel);
            return true;
        }
    }
    // current_channel is left as it was: if the S3 was only off, next time the old channel is tried first
    Serial.println("Failed to find a correct channel.");
    return false;
}

bool deliver(const Measure& measure) {
    // "Try and remember": the known channel first, the full search only if it does not work
    if (current_channel != 0) {
        esp_err_t err = esp_wifi_set_channel(current_channel, WIFI_SECOND_CHAN_NONE);
        if (err == ESP_OK && sendMeasure(measure)) {
            return true;
        }
        Serial.printf("Channel %d not working, searching\n", current_channel);
    }
    return findChannel(measure);
}

void setup() {
    Serial.begin(115200);

    // Cold boot (power on, RST, flash) or wake-up from the timer?
    bool cold_boot = esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER;
    if (cold_boot) {
        delay(COLD_BOOT_DELAY_MS);
        Serial.println("Cold boot");
    }

    // 1. Sensor: rebuilt at every wake-up
    Wire.begin(PIN_SDA, PIN_SCL);
    if (!bme.begin(0x76, &Wire)) {
        Serial.println("Could not find a valid BME280 sensor, check wiring!");
        goToSleep();
    }
    bme.setSampling(Adafruit_BME280::MODE_FORCED,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::FILTER_OFF,
                    Adafruit_BME280::STANDBY_MS_0_5);

    // 2. Measure (in forced mode the BME280 goes back to sleep by itself afterwards)
    if (!bme.takeForcedMeasurement()) {
        Serial.println("Failed to take measurement!");
        goToSleep();
    }

    Measure measure;
    measure.version = MEASURE_VERSION;
    measure.counter = measure_counter++; // incremented even if the send fails: the dashboard sees a hole, which is the truth
    measure.temperature = bme.readTemperature();
    measure.humidity = bme.readHumidity();
    measure.pressure = bme.readPressure() / 100.0F; // Pa -> hPa
    measure.battery_mv = readBatteryMv(); // here, while the radio is still off

    Serial.printf("#%lu T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV\n", (unsigned long)measure.counter,
                  measure.temperature, measure.humidity, measure.pressure, (unsigned)measure.battery_mv);

    // 3. Radio: Wi-Fi in STA mode (needed by ESP-NOW), peer on the current channel
    WiFi.mode(WIFI_STA);
    checkOrSleep(esp_now_init(), "esp_now_init");
    checkOrSleep(esp_now_register_send_cb(onSent), "esp_now_register_send_cb");

    esp_now_peer_info_t peerInfo = {};
    memcpy(peerInfo.peer_addr, DASHBOARD_ADDRESS, 6);
    peerInfo.channel = 0; // use the current channel
    peerInfo.encrypt = false;
    peerInfo.ifidx = WIFI_IF_STA;
    checkOrSleep(esp_now_add_peer(&peerInfo), "esp_now_add_peer");

    // 4. Send, then sleep whatever the result
    deliver(measure);
    goToSleep();
}

void loop() {
    // Never reached: setup() always ends in deep sleep
}
