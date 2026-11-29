// Dashboard IoT: riceve le misure del C6 via ESP-NOW, il meteo da Open-Meteo e l'ora via NTP, e le mostra sul display e-paper (layout in layout.cpp).
// Hardware: ESP32-S3 (DevKitC-1 o compatibile) + e-Paper Driver HAT Waveshare.
// Collegamenti: vedi ../docs/collegamenti.md

#include <Arduino.h>
#include <SPI.h>
#include <GxEPD2_BW.h>
#include <esp_wifi.h>
#include <WiFi.h>
#include "measure.h"
#include "secrets.h"
#include "esp_check.h"
#include "weather.h"
#include "clock.h"
#include "layout.h"
#include "certs.h"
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

// Display refresh policy (step 4d, theory in teoria/spi-e-paper.md):
// - full refresh: at boot, first packet, day change (also right after the first NTP sync), new weather,
//   at least every hour, and after MAX_PARTIALS partial refreshes (ghosting);
// - partial refresh of ZONE_OUTSIDE only: when a new packet arrived;
// - never two refreshes closer than MIN_REFRESH_INTERVAL_MS (Waveshare: 180 s), except first packet and day change.
constexpr unsigned long MIN_REFRESH_INTERVAL_MS = 180UL * 1000;
constexpr unsigned long FULL_REFRESH_INTERVAL_MS = 60UL * 60 * 1000;  // for tests: 6UL * 60 * 1000
constexpr uint8_t MAX_PARTIALS = 10;
unsigned long last_refresh_ms = 0;       // millis() of the last refresh, full or partial
unsigned long last_full_refresh_ms = 0;  // millis() of the last full refresh
uint8_t partials_since_full = 0;
int shown_mday = -1;                     // day of the month in the header; -1 = date not shown yet
bool display_has_measure = false;        // the screen already shows a packet from the C6
bool measure_pending = false;            // a packet arrived after the last refresh
bool full_pending = false;               // new weather to show

Weather last_weather; // last weather data fetched from OpenMeteo API
constexpr unsigned long WEATHER_FETCH_INTERVAL_MS = 60UL * 60 * 1000; // after a successful fetch, one per hour (for tests: 60UL * 1000)
constexpr unsigned long WEATHER_RETRY_INTERVAL_MS = 60UL * 1000;      // after a failed fetch
unsigned long last_weather_fetch_time = 0; // millis() of the last attempt, successful or not
bool weather_fetch_attempted = false;      // false until the first attempt
bool last_fetch_ok = false;                // outcome of the last attempt (last_weather.valid = "we have data")
int weather_mday = -1;                     // day of the month of the last successful fetch (-1 = unknown)
constexpr unsigned long FIRST_FETCH_MAX_WAIT_MS = 30UL * 1000; // first fetch waits for NTP at most this long (for "meteo delle")

// Time (step 4a): helpers in clock.h
bool time_synced = false;   // true from the first NTP sync on (only used to log it once)
time_t last_data_time = 0;  // local time of the last ESP-NOW packet, 0 if received before the first sync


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


// Snapshot of what the screen shows, built once: the page loops below only draw it
DashboardState buildState() {
  DashboardState state;
  state.has_measure = has_received;
  state.measure = last_queue_element_received.measure;
  state.measure_time = last_data_time;
  state.weather = last_weather;
  state.wifi_connected = (WiFi.status() == WL_CONNECTED);
  state.wifi_channel = WiFi.channel();
  return state;
}

void fullRefresh(const char *reason) {
  unsigned long start = millis();
  DashboardState state = buildState();
  display.setFullWindow();
  display.firstPage();
  do {
    drawDashboard(state);
  } while (display.nextPage());
  // powerOff() and not hibernate(): hibernate() wipes the controller RAM, and the partial refresh compares
  // the new image with the old one stored there. powerOff() switches off the high-voltage booster, which is
  // what protects the panel; the extra consumption is irrelevant on USB power.
  display.powerOff();

  tm now_local;
  shown_mday = nowLocal(now_local) ? now_local.tm_mday : -1;
  display_has_measure = has_received;
  measure_pending = false;
  full_pending = false;
  partials_since_full = 0;
  last_refresh_ms = last_full_refresh_ms = millis();
  Serial.printf("Full refresh (%s): %lu ms\n", reason, millis() - start);
}

void partialRefresh() {
  unsigned long start = millis();
  DashboardState state = buildState();
  // Only the outside zone; x and w are multiples of 8, so the panel updates exactly this rectangle
  display.setPartialWindow(ZONE_OUTSIDE.x, ZONE_OUTSIDE.y, ZONE_OUTSIDE.w, ZONE_OUTSIDE.h);
  display.firstPage();
  do {
    drawOutside(state);
  } while (display.nextPage());
  display.powerOff();

  measure_pending = false;
  partials_since_full++;
  last_refresh_ms = millis();
  Serial.printf("Partial refresh %u/%u: %lu ms\n", partials_since_full, MAX_PARTIALS, millis() - start);
}

// Called at every loop(): decides whether to refresh, and how
void refreshDisplayIfNeeded() {
  unsigned long now = millis();
  tm now_local;
  bool synced = nowLocal(now_local);

  // Urgent: they change what the screen means, so no 180 s wait
  if (has_received && !display_has_measure) {
    fullRefresh("first packet");
    return;
  }
  if (synced && now_local.tm_mday != shown_mday) {
    fullRefresh(shown_mday == -1 ? "clock synced" : "new day");
    return;
  }

  if (now - last_refresh_ms < MIN_REFRESH_INTERVAL_MS) return;

  if (full_pending) {
    fullRefresh("new weather");
  } else if (now - last_full_refresh_ms >= FULL_REFRESH_INTERVAL_MS) {
    fullRefresh("hourly");
  } else if (measure_pending && partials_since_full >= MAX_PARTIALS) {
    fullRefresh("too many partials");
  } else if (measure_pending) {
    partialRefresh();
  }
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
  client.setCACert(LETSENCRYPT_ROOT_CA); // the server must prove it is api.open-meteo.com (certs.h)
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
  tmp_weather.fetched_at = syncedNow();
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
  char hm[6];
  formatHM(weather.fetched_at, hm, sizeof(hm));
  Serial.printf("Fetched at %s (%lu ms)\n", hm, weather.fetched_at_ms);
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

  // Called even if Wi-Fi failed: the SNTP client keeps trying and syncs when the network comes back
  configTzTime(TIMEZONE, NTP_SERVER);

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
  layoutBegin(display);
  fullRefresh("boot");  // first screen: "in attesa del nodo esterno", weather not available yet
}

void loop() {
  // Log the first NTP sync once
  if (!time_synced) {
    tm now_local;
    if (nowLocal(now_local)) {
      time_synced = true;
      char date[40];
      formatDate(now_local, date, sizeof(date));
      Serial.printf("Ora sincronizzata: %s %02d:%02d:%02d\n", date, now_local.tm_hour, now_local.tm_min, now_local.tm_sec);
    }
  }

  // The core reconnects on its own: here we only log state changes
  static bool was_connected = false;
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected != was_connected) {
    Serial.println(connected ? "Wi-Fi connected." : "Wi-Fi lost, the core is reconnecting...");
    was_connected = connected;
  }

  // Weather: once an hour; at once after midnight (today/tomorrow shift); the first fetch waits for the
  // clock (at most FIRST_FETCH_MAX_WAIT_MS) so that "meteo delle" has a time
  tm today;
  bool clock_ok = nowLocal(today);
  // Only after a successful fetch: if the midnight fetch fails, the normal 1-minute retry takes over
  // (otherwise new_day would stay true and fetch at every loop)
  bool new_day = last_fetch_ok && clock_ok && weather_mday != -1 && today.tm_mday != weather_mday;
  bool may_fetch = weather_fetch_attempted || clock_ok || millis() >= FIRST_FETCH_MAX_WAIT_MS;
  if (connected && may_fetch) {
    unsigned long interval = last_fetch_ok ? WEATHER_FETCH_INTERVAL_MS : WEATHER_RETRY_INTERVAL_MS;
    if (!weather_fetch_attempted || new_day || millis() - last_weather_fetch_time >= interval) {
      last_fetch_ok = fetchWeather(last_weather); // on failure last_weather keeps the old data
      last_weather_fetch_time = millis();
      weather_fetch_attempted = true;
      if (last_fetch_ok) {
        printWeather(last_weather);
        weather_mday = clock_ok ? today.tm_mday : -1;
        full_pending = true;
      } else {
        Serial.printf("Weather fetch failed, retrying in %lu s.\n", WEATHER_RETRY_INTERVAL_MS / 1000);
      }
    }
  }

  queue_element elem;

  if (xQueueReceive(queue, &elem, pdMS_TO_TICKS(1000)) == pdTRUE) {
    // Got a packet, serial print it

    if (!has_received) {
      Serial.printf("First packet received, starting sequence. #%lu, T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, (unsigned)elem.measure.battery_mv, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
      has_received = true;
    } else if (elem.measure.counter == last_measure_counter + 1) {
      Serial.printf(" #%lu OK. T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, (unsigned)elem.measure.battery_mv, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if (elem.measure.counter > last_measure_counter + 1) {
      Serial.printf("#%lu received, but %lu packets were lost. T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, (unsigned long)(elem.measure.counter - last_measure_counter - 1), elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, (unsigned)elem.measure.battery_mv, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if(elem.measure.counter == last_measure_counter){
      Serial.printf("Duplicate packet #%lu received. T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, (unsigned)elem.measure.battery_mv, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    } else if (elem.measure.counter <= last_measure_counter) {
      Serial.printf("C6 Reboot: #%lu (last was #%lu). T=%.2f C, H=%.2f %%, P=%.2f hPa, B=%u mV, MAC: %02X:%02X:%02X:%02X:%02X:%02X, RSSI: %d\n", (unsigned long)elem.measure.counter, (unsigned long)last_measure_counter, elem.measure.temperature, elem.measure.humidity, elem.measure.pressure, (unsigned)elem.measure.battery_mv, elem.sender_mac[0], elem.sender_mac[1], elem.sender_mac[2], elem.sender_mac[3], elem.sender_mac[4], elem.sender_mac[5], elem.rssi);
    }
    last_measure_counter = elem.measure.counter;
    last_queue_element_received = elem;
    last_queue_element_received_time = millis();
    last_data_time = syncedNow();
    measure_pending = true;
  }

  refreshDisplayIfNeeded();
}
