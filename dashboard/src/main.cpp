// Dashboard IoT: riceve le misure del C6 via ESP-NOW e le stampa in seriale e sul display e-paper (milestone 3).
// Hardware: ESP32-S3 (DevKitC-1 o compatibile) + e-Paper Driver HAT Waveshare.
// Collegamenti: vedi ../docs/collegamenti.md

#include <Arduino.h>
#include <SPI.h>
#include <GxEPD2_BW.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <esp_wifi.h>
#include <WiFi.h>
#include "measure.h"
#include "secrets.h"
#include "esp_check.h"
#include "weather.h"
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WiFiClientSecure.h>

struct queue_element {
  Measure measure;
  uint8_t sender_mac[6];
  int8_t rssi;
};

uint32_t last_measure_counter = 0; // last measure counter received, to detect lost packets
bool has_received = false;

queue_element last_queue_element_received;
unsigned long last_queue_element_received_time = 0;
unsigned long last_display_update_time = 0;

Weather last_weather; // last weather data fetched from OpenMeteo API
constexpr unsigned long WEATHER_FETCH_INTERVAL_MS = 30UL * 60 * 1000; // after a successful fetch (for tests: 60UL * 1000)
constexpr unsigned long WEATHER_RETRY_INTERVAL_MS = 60UL * 1000;      // after a failed fetch
unsigned long last_weather_fetch_time = 0; // millis() of the last attempt, successful or not
bool weather_fetch_attempted = false;      // false until the first attempt
bool last_fetch_ok = false;                // outcome of the last attempt (last_weather.valid = "we have data")


// Pin SPI (FSPI di default dello S3) e di controllo. Evitati i pin di strapping (0, 3, 45, 46),
// USB (19, 20) e quelli della PSRAM ottale (35-37).
constexpr int PIN_SCK  = 12;  // HAT: CLK
constexpr int PIN_MOSI = 11;  // HAT: DIN
constexpr int PIN_CS   = 10;  // HAT: CS
constexpr int PIN_DC   = 6;   // HAT: DC
constexpr int PIN_RST  = 5;   // HAT: RST
constexpr int PIN_BUSY = 4;   // HAT: BUSY
// HAT: PWR va a 3V3 (alimentazione del pannello sempre attiva), VCC a 3V3, GND a GND.

// Piano A: GDEW075T7 (Waveshare 7,5" V2 "classico").
// Piano B: GDEY075T7 (pannelli piu' recenti), attivabile da platformio.ini con -D EPD_GDEY075T7.
#ifdef EPD_GDEY075T7
using Panel = GxEPD2_750_GDEY075T7;
static const char *PANEL_NAME = "GxEPD2_750_GDEY075T7";
#else
using Panel = GxEPD2_750_T7;
static const char *PANEL_NAME = "GxEPD2_750_T7";
#endif

// Buffer intero (800x480 / 8 = 48 KB): sullo S3 la RAM non e' un problema.
GxEPD2_BW<Panel, Panel::HEIGHT> display(Panel(PIN_CS, PIN_DC, PIN_RST, PIN_BUSY));

QueueHandle_t queue = nullptr;

void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  // Runs in the Wi-Fi task: only copy the data, no Serial here
  if (len != sizeof(Measure)) return; // ignore packets of unexpected size
  queue_element elem;
  memcpy(&elem.measure, data, sizeof(Measure));
  memcpy(elem.sender_mac, info->src_addr, 6);
  // version check
  if (elem.measure.version != MEASURE_VERSION) return; // ignore packets of unexpected version
  elem.rssi = info->rx_ctrl->rssi;

  xQueueSend(queue, &elem, 0); // send to queue, no wait
}


// Scrive un testo centrato orizzontalmente con la baseline a quota y.
void drawCentered(const char *text, const GFXfont *font, int16_t y) {
  display.setFont(font);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  display.setCursor((display.width() - w) / 2 - x1, y);
  display.print(text);
}

void drawMeasureOnDisplay(const queue_element &elem, const unsigned long data_age_ms) {
  display.fillScreen(GxEPD_WHITE);
  display.drawRect(16, 16, display.width() - 32, display.height() - 32, GxEPD_BLACK);
  char buffer[64];
  snprintf(buffer, sizeof(buffer), "#%lu", (unsigned long) elem.measure.counter);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance + 16);
  snprintf(buffer, sizeof(buffer), "T=%.1f C", elem.measure.temperature);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance * 2 + 16);
  snprintf(buffer, sizeof(buffer), "H=%.0f %%", elem.measure.humidity);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance * 3 + 16);
  snprintf(buffer, sizeof(buffer), "P=%.1f hPa", elem.measure.pressure);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance * 4 + 16);
  snprintf(buffer, sizeof(buffer), "RSSI=%d dBm", elem.rssi);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance * 5 + 16);
  snprintf(buffer, sizeof(buffer), "Data age: %lu s", data_age_ms / 1000);
  drawCentered(buffer, &FreeSansBold24pt7b, FreeSansBold24pt7b.yAdvance * 6 + 16);
}

void updateDisplay() {
  Serial.printf("Updating display at %lu ms\n", millis());
  display.firstPage();
  do {
    drawMeasureOnDisplay(last_queue_element_received, millis() - last_queue_element_received_time);
  } while (display.nextPage());
  last_display_update_time = millis();
  display.hibernate();  // il pannello non va lasciato alimentato tra un refresh e l'altro
  Serial.printf("Display updated at %lu ms\n", millis());
}

bool connectWifi(uint32_t timeout_ms) {
  Serial.printf("Connecting to Wi-Fi SSID '%s'...\n", WIFI_SSID);
  WiFi.setSleep(false); // To not loss esp now packets
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long start_time = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - start_time >= timeout_ms) {
      Serial.println("\nWi-Fi connection timeout.");
      return false;
    }
    delay(500);
    Serial.print(".");
  }
  Serial.printf("\nConnected to Wi-Fi. IP address: %s\n", WiFi.localIP().toString().c_str());
  Serial.printf("Wi-Fi channel: %ld\n", WiFi.channel());
  Serial.printf("Wi-Fi RSSI: %d dBm\n", WiFi.RSSI());
  return true;
}

bool fetchWeather(Weather &out) {
  // Fetch weather data from OpenMeteo API
  // Request url
  char url[320];
  if (snprintf(url, sizeof(url), "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max&current=temperature_2m,weather_code&timezone=Europe%%2FRome&forecast_days=%d", HOME_LAT, HOME_LON, FORECAST_DAYS) >= sizeof(url)) {
    Serial.println("URL Truncated");
    return false;
  }
  Serial.printf("Fetching weather data from: %s\n", url);

  WiFiClientSecure client;
  client.setInsecure(); // Disable SSL certificate verification, temporarily for testing
  HTTPClient http;
  if (!http.begin(client, url)) {
    Serial.println("Failed to begin HTTP request");
    return false;
  }
  http.setConnectTimeout(5000); // 5 seconds
  http.setTimeout(5000); // 5 seconds
  int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK) {
    Serial.printf("HTTP GET failed with code %d, error: %s\n", httpCode, http.errorToString(httpCode).c_str());
    http.end();
    return false;
  }
  Serial.println("HTTP GET successful.");
  JsonDocument doc; 
  DeserializationError error = deserializeJson(doc, http.getString());
  if (error) {
    Serial.printf("JSON deserialization failed: %s\n", error.c_str());
    http.end();
    return false;
  }
  Weather tmp_weather{};
  if (!doc["current"]["temperature_2m"].is<float>()|| doc["daily"]["temperature_2m_max"].size() < FORECAST_DAYS) {
    Serial.println("Weather data is missing in the JSON response.");
    http.end();
    return false;
  }
  tmp_weather.current_temperature = doc["current"]["temperature_2m"].as<float>();
  tmp_weather.current_weather_code = doc["current"]["weather_code"].as<uint8_t>();
  for (uint8_t i = 0; i < FORECAST_DAYS; ++i) {
    tmp_weather.forecasted_days[i].max_temperature = doc["daily"]["temperature_2m_max"][i].as<float>();
    tmp_weather.forecasted_days[i].min_temperature = doc["daily"]["temperature_2m_min"][i].as<float>();
    tmp_weather.forecasted_days[i].precipitation_probability = doc["daily"]["precipitation_probability_max"][i].as<uint8_t>();
    tmp_weather.forecasted_days[i].weather_code = doc["daily"]["weather_code"][i].as<uint8_t>();
  }
  tmp_weather.fetched_at_ms = millis();
  tmp_weather.valid = true;
  out = tmp_weather;
  http.end();
  return true;
}

void printWeather(const Weather &weather) {
  if (!weather.valid) {
    Serial.println("Weather data is invalid.");
    return;
  }
  Serial.printf("Now:      %.1f C, code %d\n", weather.current_temperature, weather.current_weather_code);
  for (uint8_t i = 0; i < FORECAST_DAYS; ++i) {
    const DayForecast &d = weather.forecasted_days[i];
    Serial.printf("%-9s max %.1f C, min %.1f C, rain %d%%, code %d\n",
                  i == 0 ? "Today:" : "Tomorrow:",
                  d.max_temperature, d.min_temperature, d.precipitation_probability, d.weather_code);
  }
  Serial.printf("Fetched at %lu ms\n", weather.fetched_at_ms);
}




void setup() {
  Serial.begin(115200);
  delay(5000);
  Serial.printf("Avvio dashboard, driver: %s\n", PANEL_NAME);

  WiFi.mode(WIFI_STA);  // solo client, non serve AP

  
  queue = xQueueCreate(5, sizeof(queue_element));

  if (queue == NULL) {
    Serial.println("Errore creazione coda");
    while (true) {
      delay(1000);
    }
  }

  if (!connectWifi(10000)) { // connect to Wi-Fi with a 10-second timeout
    Serial.println("Failed to connect to Wi-Fi.");
  }

  // Every esp_* call returns an esp_err_t: if one fails, check() says which one and stops
  check(esp_now_init(), "esp_now_init");    
  check(esp_now_register_recv_cb(onReceive), "esp_now_register_recv_cb");

  uint8_t mac[6]= {};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK){
    Serial.printf("MAC address: %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  } else {
    Serial.println("Errore lettura MAC address.");
  }
    


  SPI.begin(PIN_SCK, -1, PIN_MOSI, PIN_CS);  // MISO non serve
  // reset_duration = 2 ms: richiesto dalle schede Waveshare con il circuito di reset "clever".
  display.init(115200, true, 2, false);
  display.setRotation(0);  // orizzontale, 800x480
  display.setTextColor(GxEPD_BLACK);
  display.setFullWindow();

  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.drawRect(16, 16, display.width() - 32, display.height() - 32, GxEPD_BLACK);
    drawCentered("In attesa di dati...", &FreeSansBold24pt7b, display.height() / 2);
    drawCentered("Progetto IoT", &FreeSans12pt7b, display.height() / 2 + 48);
    drawCentered(PANEL_NAME, &FreeSans12pt7b, display.height() - 40);
  } while (display.nextPage());

  display.hibernate();  // il pannello non va lasciato alimentato tra un refresh e l'altro
}

void loop() {
  // The core reconnects on its own: here we only log state changes
  static bool was_connected = false;
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected != was_connected) {
    Serial.println(connected ? "Wi-Fi connected." : "Wi-Fi lost, the core is reconnecting...");
    was_connected = connected;
  }

  if (connected) {
    unsigned long interval = last_fetch_ok ? WEATHER_FETCH_INTERVAL_MS : WEATHER_RETRY_INTERVAL_MS;
    if (!weather_fetch_attempted || millis() - last_weather_fetch_time >= interval) {
      last_fetch_ok = fetchWeather(last_weather); // on failure last_weather keeps the old data
      last_weather_fetch_time = millis();
      weather_fetch_attempted = true;
      if (last_fetch_ok) {
        printWeather(last_weather);
      } else {
        Serial.printf("Weather fetch failed, retrying in %lu s.\n", WEATHER_RETRY_INTERVAL_MS / 1000);
      }
    }
  }

  queue_element elem;

  if (xQueueReceive(queue, &elem, pdMS_TO_TICKS(1000)) == pdTRUE) {
    // Got a packet, serial print it

    if (!has_received) {
      Serial.printf("First packet received, starting sequence. #%lu, T=%.2f C, H=%.2f %%, P=%.2f hPa, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
      has_received = true;
    } else if (elem.measure.counter == last_measure_counter + 1) {
      Serial.printf(" #%lu OK. T=%.2f C, H=%.2f %%, P=%.2f hPa, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if (elem.measure.counter > last_measure_counter + 1) {
      Serial.printf("#%lu received, but %lu packets were lost. T=%.2f C, H=%.2f %%, P=%.2f hPa, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, (unsigned long)(elem.measure.counter - last_measure_counter - 1), elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if(elem.measure.counter == last_measure_counter){
      Serial.printf("Duplicate packet #%lu received. T=%.2f C, H=%.2f %%, P=%.2f hPa, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if (elem.measure.counter <= last_measure_counter) {
      Serial.printf("C6 Reboot: #%lu (last was #%lu). T=%.2f C, H=%.2f %%, P=%.2f hPa, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, (unsigned long)last_measure_counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    }
    last_measure_counter = elem.measure.counter;
    last_queue_element_received = elem;
    last_queue_element_received_time = millis();
  }

  if (has_received && (last_display_update_time == 0 || millis() - last_display_update_time >= 180000)) {
    // Update display every 180 seconds if at least one packet has been received
    updateDisplay();
  }
}
