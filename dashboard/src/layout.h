#pragma once
// Dashboard layout v1, first iteration (milestone 4, step 4b).
// 800x480, four zones. x and w are multiples of 8: the panel rounds partial refreshes to whole bytes (step 4d).
//
//  +--------------------------------------------------------------+
//  | header: date                                                 |  y 0-55
//  +------------------------------+-------------------------------+
//  | outside: T, U, P, last data  | weather: today and tomorrow   |  y 56-439
//  +------------------------------+-------------------------------+
//  | footer: Wi-Fi, weather time                                  |  y 440-479
//  +--------------------------------------------------------------+

#include <Adafruit_GFX.h>
#include <ctime>
#include "measure.h"
#include "weather.h"

struct Rect {
  int16_t x, y, w, h;
};

constexpr Rect ZONE_HEADER  = {0, 0, 800, 56};
constexpr Rect ZONE_OUTSIDE = {0, 56, 400, 384};
constexpr Rect ZONE_WEATHER = {400, 56, 400, 384};
constexpr Rect ZONE_FOOTER  = {0, 440, 800, 40};

// Everything the screen shows: built by main.cpp, read by the draw functions
struct DashboardState {
  bool has_measure = false;  // at least one packet from the outdoor node
  Measure measure{};
  time_t measure_time = 0;   // local time of the packet, 0 if unknown (clock not synced)
  Weather weather{};         // weather.valid == false: no data yet
  bool wifi_connected = false;
  int32_t wifi_channel = 0;
};

// Once, after display.init()
void layoutBegin(Adafruit_GFX &gfx);

// Whole screen (full refresh). Inside firstPage()/nextPage(): no side effects.
void drawDashboard(const DashboardState &s);

// One zone each: every function first clears its own rectangle, so it can be reused for a partial refresh
void drawHeader(const DashboardState &s);
void drawOutside(const DashboardState &s);
void drawWeather(const DashboardState &s);
void drawFooter(const DashboardState &s);
