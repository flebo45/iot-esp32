#pragma once
// Local time from NTP (milestone 4, step 4a).
// configTzTime() starts the SNTP client: it syncs as soon as the network is up and then every 3 hours
// (CONFIG_LWIP_SNTP_UPDATE_DELAY in the core).
// After the first sync the internal clock keeps running even without Wi-Fi; after a reboot it restarts from 1970.

#include <Arduino.h>
#include <time.h>

// Europe/Rome: CET (UTC+1); CEST from the last Sunday of March at 02:00 to the last Sunday of October at 03:00
constexpr const char *TIMEZONE = "CET-1CEST,M3.5.0,M10.5.0/3";
constexpr const char *NTP_SERVER = "pool.ntp.org";

// Before the first sync the clock starts from 1970: anything before 2024-01-01 means "not synced yet"
constexpr time_t MIN_VALID_EPOCH = 1704067200;

// Current time if the clock is synced, 0 otherwise. Never blocks.
inline time_t syncedNow() {
  time_t now = time(nullptr);
  return now >= MIN_VALID_EPOCH ? now : 0;
}

// Local time (time zone and DST applied) in out. false if the clock is not synced yet.
inline bool nowLocal(tm &out) {
  time_t now = syncedNow();
  if (now == 0) return false;
  localtime_r(&now, &out);
  return true;
}

// "venerdì 27 novembre". strftime("%A") would give English names: newlib only has the "C" locale.
// Names are UTF-8 (the accents need a font that has them, see 4b).
inline void formatDate(const tm &t, char *buf, size_t len) {
  static const char *const DAYS[7] = {"domenica", "lunedì", "martedì", "mercoledì",
                                      "giovedì", "venerdì", "sabato"};
  static const char *const MONTHS[12] = {"gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno",
                                         "luglio", "agosto", "settembre", "ottobre", "novembre", "dicembre"};
  snprintf(buf, len, "%s %d %s", DAYS[t.tm_wday], t.tm_mday, MONTHS[t.tm_mon]);
}

// "20:52" for a timestamp from syncedNow(); "--:--" if it is 0 (taken before the first sync).
inline void formatHM(time_t t, char *buf, size_t len) {
  if (t == 0) {
    snprintf(buf, len, "--:--");
    return;
  }
  tm lt;
  localtime_r(&t, &lt);
  strftime(buf, len, "%H:%M", &lt);
}
