// Dashboard layout v1, first iteration (milestone 4, step 4b). Zones and state in layout.h.
// Text goes through U8g2_for_Adafruit_GFX: UTF-8 (accents, °) and large fonts. Baselines are y coordinates.

#include "layout.h"
#include <U8g2_for_Adafruit_GFX.h>
#include <math.h>
#include "clock.h"

namespace {

constexpr uint16_t INK = 0x0000;    // GxEPD_BLACK
constexpr uint16_t PAPER = 0xFFFF;  // GxEPD_WHITE
constexpr int16_t MARGIN = 24;
constexpr int16_t LINE = 2;         // thinner lines fade on e-ink

// Fonts (_tf = characters 32-255, so à ì ° are there; _tn = digits and , - . : only)
const uint8_t *const FONT_DATE    = u8g2_font_fub20_tf;
const uint8_t *const FONT_LABEL   = u8g2_font_helvB14_tf;
const uint8_t *const FONT_SMALL   = u8g2_font_helvR14_tf;
const uint8_t *const FONT_FOOTER  = u8g2_font_helvR12_tf;
const uint8_t *const FONT_BIG     = u8g2_font_logisoso92_tn;
const uint8_t *const FONT_DEGREE  = u8g2_font_fub30_tf;
const uint8_t *const FONT_VALUE   = u8g2_font_fub25_tf;
const uint8_t *const FONT_WEATHER = u8g2_font_fur17_tf;

U8G2_FOR_ADAFRUIT_GFX u8g2;
Adafruit_GFX *gfx = nullptr;

enum class Align { Left, Center, Right };

// Text with the baseline at y; x is the left edge, the centre or the right edge
int16_t text(const char *s, const uint8_t *font, int16_t x, int16_t y, Align align = Align::Left) {
  u8g2.setFont(font);
  int16_t w = u8g2.getUTF8Width(s);
  if (align == Align::Center) x -= w / 2;
  else if (align == Align::Right) x -= w;
  u8g2.drawUTF8(x, y, s);
  return w;
}

void clearZone(const Rect &r) {
  gfx->fillRect(r.x, r.y, r.w, r.h, PAPER);
}

// One decimal with the Italian comma; "--" for NAN (failed reading); no "-0,0"
void formatDecimal(float v, char *buf, size_t len) {
  if (isnan(v)) {
    snprintf(buf, len, "--");
    return;
  }
  if (fabsf(v) < 0.05f) v = 0.0f;
  snprintf(buf, len, "%.1f", v);
  for (char *p = buf; *p; ++p) {
    if (*p == '.') *p = ',';
  }
}

// Rounded integer, "--" for NAN. lroundf() avoids the "-0" that "%.0f" prints for -0.3
void formatInt(float v, const char *suffix, char *buf, size_t len) {
  if (isnan(v)) snprintf(buf, len, "--%s", suffix);
  else snprintf(buf, len, "%ld%s", lroundf(v), suffix);
}

// One weather column (today or tomorrow), centred on cx
void drawDayColumn(const char *label, const DayForecast &d, int16_t cx) {
  char buf[32];
  char tmin[8], tmax[8];
  text(label, FONT_LABEL, cx, 96, Align::Center);
  // y 116-164: room for the 48 px icon (step 4c)
  text(weatherText(d.weather_code), FONT_WEATHER, cx, 212, Align::Center);
  formatInt(d.min_temperature, "°", tmin, sizeof(tmin));
  formatInt(d.max_temperature, "°", tmax, sizeof(tmax));
  snprintf(buf, sizeof(buf), "%s / %s", tmin, tmax);
  text(buf, FONT_VALUE, cx, 268, Align::Center);
  snprintf(buf, sizeof(buf), "pioggia %u %%", d.precipitation_probability);
  text(buf, FONT_SMALL, cx, 308, Align::Center);
}

}  // namespace

void layoutBegin(Adafruit_GFX &display) {
  gfx = &display;
  u8g2.begin(display);
  u8g2.setFontMode(1);  // transparent: only the glyph pixels are drawn
  u8g2.setForegroundColor(INK);
  u8g2.setBackgroundColor(PAPER);
}

void drawHeader(const DashboardState &) {
  clearZone(ZONE_HEADER);
  char date[40];
  tm now_local;
  if (nowLocal(now_local)) formatDate(now_local, date, sizeof(date));
  else snprintf(date, sizeof(date), "ora non ancora sincronizzata");
  text(date, FONT_DATE, MARGIN, 38);
  gfx->fillRect(0, ZONE_HEADER.h - LINE, ZONE_HEADER.w, LINE, INK);
}

void drawOutside(const DashboardState &s) {
  const Rect &z = ZONE_OUTSIDE;
  clearZone(z);
  const int16_t right = z.x + z.w - MARGIN;
  const int16_t cx = z.x + z.w / 2;
  text("FUORI", FONT_LABEL, z.x + MARGIN, 96);

  if (!s.has_measure) {
    text("in attesa del nodo esterno", FONT_WEATHER, cx, 250, Align::Center);
    return;
  }

  // Temperature: big number + "°C" aligned to its top, the pair centred in the zone
  char buf[24];
  formatDecimal(s.measure.temperature, buf, sizeof(buf));
  u8g2.setFont(FONT_BIG);
  const int16_t w_num = u8g2.getUTF8Width(buf);
  const int16_t big_ascent = u8g2.getFontAscent();
  u8g2.setFont(FONT_DEGREE);
  const int16_t w_deg = u8g2.getUTF8Width("°C");
  const int16_t deg_ascent = u8g2.getFontAscent();
  const int16_t gap = 8;
  const int16_t x = cx - (w_num + gap + w_deg) / 2;
  const int16_t baseline = 224;
  text(buf, FONT_BIG, x, baseline);
  text("°C", FONT_DEGREE, x + w_num + gap, baseline - big_ascent + deg_ascent);

  // Humidity and pressure (absolute, decision of 2026-11-27)
  const int16_t col2 = z.x + 216;
  text("umidità", FONT_SMALL, z.x + MARGIN, 284);
  text("pressione", FONT_SMALL, col2, 284);
  formatInt(s.measure.humidity, " %", buf, sizeof(buf));
  text(buf, FONT_VALUE, z.x + MARGIN, 322);
  formatInt(s.measure.pressure, " hPa", buf, sizeof(buf));
  text(buf, FONT_VALUE, col2, 322);

  // Absolute time, not the age: the age would force a refresh every minute
  char hm[6];
  formatHM(s.measure_time, hm, sizeof(hm));
  snprintf(buf, sizeof(buf), "ultimo dato %s", hm);
  text(buf, FONT_SMALL, z.x + MARGIN, 412);
  text("batteria --", FONT_SMALL, right, 412, Align::Right);  // milestone 5
}

void drawWeather(const DashboardState &s) {
  const Rect &z = ZONE_WEATHER;
  clearZone(z);
  // Divider: drawn by this zone, so a partial refresh of ZONE_OUTSIDE does not touch it
  gfx->fillRect(z.x, z.y + 20, LINE, z.h - 40, INK);

  if (!s.weather.valid) {
    text("meteo non disponibile", FONT_WEATHER, z.x + z.w / 2, 250, Align::Center);
    return;
  }

  const int16_t cx_today = z.x + z.w / 4;
  const int16_t cx_tomorrow = z.x + 3 * z.w / 4;
  drawDayColumn("OGGI", s.weather.forecasted_days[0], cx_today);
  drawDayColumn("DOMANI", s.weather.forecasted_days[1], cx_tomorrow);

  char t[12], buf[24];
  formatDecimal(s.weather.current_temperature, t, sizeof(t));
  snprintf(buf, sizeof(buf), "adesso %s°", t);
  text(buf, FONT_SMALL, cx_today, 348, Align::Center);
}

void drawFooter(const DashboardState &s) {
  const Rect &z = ZONE_FOOTER;
  clearZone(z);
  gfx->fillRect(z.x, z.y, z.w, LINE, INK);
  char buf[40];
  if (s.wifi_connected) snprintf(buf, sizeof(buf), "Wi-Fi ok · canale %ld", (long)s.wifi_channel);
  else snprintf(buf, sizeof(buf), "Wi-Fi assente");
  text(buf, FONT_FOOTER, z.x + MARGIN, 468);

  char hm[6];
  formatHM(s.weather.valid ? s.weather.fetched_at : 0, hm, sizeof(hm));
  snprintf(buf, sizeof(buf), "meteo delle %s", hm);
  text(buf, FONT_FOOTER, z.x + z.w - MARGIN, 468, Align::Right);
}

void drawDashboard(const DashboardState &s) {
  drawHeader(s);
  drawOutside(s);
  drawWeather(s);
  drawFooter(s);
}
