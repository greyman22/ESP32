#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <math.h>
#include <time.h>

namespace SolarHistory {

constexpr int DAYS = 10;
constexpr uint32_t UPDATE_MS = 10 * 60 * 1000;
constexpr time_t VALID_CLOCK = 1577836800;

struct Start {
  int32_t day;
  double kwh;
  bool partial;
  bool endsPreviousDay;
};

struct Energy {
  double kwh;
  bool partial;
};

struct Snapshot {
  int32_t day;
  Energy days[DAYS];
};

static Start starts[DAYS] = {};
static Snapshot values = {};
static portMUX_TYPE valuesLock = portMUX_INITIALIZER_UNLOCKED;

inline Snapshot snapshot() {
  portENTER_CRITICAL(&valuesLock);
  const Snapshot copy = values;
  portEXIT_CRITICAL(&valuesLock);
  return copy;
}

inline void publish(const Snapshot& next) {
  portENTER_CRITICAL(&valuesLock);
  values = next;
  portEXIT_CRITICAL(&valuesLock);
}

inline Snapshot emptySnapshot(int32_t day) {
  Snapshot next = {};
  next.day = day;
  for (auto& sample : next.days) sample.kwh = NAN;
  return next;
}

inline int32_t calendarDay(time_t stamp) {
  struct tm local;
  if (!localtime_r(&stamp, &local)) return 0;
  const int year = local.tm_year + 1899;
  return year * 365 + year / 4 - year / 100 + year / 400 + local.tm_yday + 1;
}

inline void load() {
  Preferences settings;
  if (settings.begin("solar-history", true)) {
    if (settings.getBytesLength("starts-v1") == sizeof(starts)) {
      settings.getBytes("starts-v1", starts, sizeof(starts));
    }
    settings.end();
  }
}

inline void saveStarts() {
  Preferences settings;
  if (settings.begin("solar-history", false)) {
    settings.putBytes("starts-v1", starts, sizeof(starts));
    settings.end();
  }
}

inline const Start* findStart(int32_t day) {
  for (const auto& entry : starts) {
    if (entry.day == day) return &entry;
  }
  return nullptr;
}

inline void record(double total) {
  static time_t lastStamp = 0;
  static double lastTotal = NAN;
  static uint32_t lastUpdate = 0;
  const time_t stamp = time(nullptr);
  if (stamp < VALID_CLOCK || !isfinite(total) || total < 0) return;
  const int32_t today = calendarDay(stamp);
  if (!today || today < starts[0].day) return;
  const bool newDay = starts[0].day != today;
  const bool counterFell = lastStamp && total < lastTotal;
  const bool reset = !newDay && (total < starts[0].kwh || counterFell);
  if (newDay || reset) {
    // A reset on either side of midnight makes the day-end difference unreliable.
    const bool endsPreviousDay = newDay && !counterFell && total >= starts[0].kwh;
    if (newDay) memmove(starts + 1, starts, sizeof(starts) - sizeof(starts[0]));
    const bool observedBoundary = newDay && lastStamp && stamp >= lastStamp && stamp - lastStamp <= 120
        && calendarDay(lastStamp) == today - 1 && lastTotal == total;
    starts[0] = {today, total, !observedBoundary, endsPreviousDay};
    saveStarts();
  }
  lastStamp = stamp;
  lastTotal = total;
  Snapshot next = snapshot();
  if (next.day != today || newDay || reset) {
    next = emptySnapshot(today);
    for (int i = 0; i < DAYS - 1; ++i) {
      const int day = today - (DAYS - 1 - i);
      const auto* start = findStart(day);
      const auto* end = findStart(day + 1);
      if (start && end && end->endsPreviousDay && end->kwh >= start->kwh) {
        next.days[i] = {end->kwh - start->kwh, start->partial || end->partial};
      }
    }
  } else if (millis() - lastUpdate < UPDATE_MS) {
    return;
  }
  next.days[DAYS - 1] = {total - starts[0].kwh, starts[0].partial};
  lastUpdate = millis();
  publish(next);
}

inline String wireValue(const Snapshot& data, bool today) {
  String text(data.day);
  const int first = today ? DAYS - 1 : 0;
  const int end = today ? DAYS : DAYS - 1;
  for (int i = first; i < end; ++i) {
    const auto& sample = data.days[i];
    text += ',';
    text += isfinite(sample.kwh) ? String(lround(sample.kwh * 1000)) : "-1";
    text += sample.partial ? ",1" : ",0";
  }
  return text;
}

inline bool emulatorData(bool today, long* fields, size_t count) {
  WiFiClient client;
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(1500);
  http.setTimeout(4500);
  const char* url = today ? "http://192.0.2.10:8080/solar-today" : "http://192.0.2.10:8080/solar-history";
  if (!http.begin(client, url)) return false;
  const int status = http.GET();
  const int length = http.getSize();
  String body;
  if (status == HTTP_CODE_OK && length > 0 && length <= 320) body = http.getString();
  http.end();
  if (body.isEmpty()) return false;
  const char* next = body.c_str();
  for (size_t i = 0; i < count; ++i) {
    char* end = nullptr;
    fields[i] = strtol(next, &end, 10);
    if (end == next || *end != (i + 1 < count ? ',' : '\0')) return false;
    if (i == 0 ? fields[i] <= 0 : (i % 2 ? fields[i] < -1 : fields[i] < 0 || fields[i] > 1)) return false;
    next = end + 1;
  }
  return true;
}

inline void emulatorTask(void*) {
  int32_t historyDay = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    long today[3];
    if (emulatorData(true, today, 3)) {
      Snapshot next = snapshot();
      if (next.day != today[0]) next = emptySnapshot(today[0]);
      next.days[DAYS - 1] = {today[1] < 0 ? NAN : today[1] / 1000.0, today[2] == 1};
      if (historyDay != today[0]) {
        long history[2 * (DAYS - 1) + 1];
        if (emulatorData(false, history, sizeof(history) / sizeof(history[0])) && history[0] == today[0]) {
          for (int i = 0; i < DAYS - 1; ++i) {
            const long wh = history[1 + i * 2];
            next.days[i] = {wh < 0 ? NAN : wh / 1000.0, history[2 + i * 2] == 1};
          }
          historyDay = today[0];
        }
      }
      publish(next);
    }
    vTaskDelay(pdMS_TO_TICKS(UPDATE_MS));
  }
}

}  // namespace SolarHistory
