#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cJSON.h>
#include <freertos/semphr.h>
#include <math.h>
#include <time.h>

namespace EnergyHistory {

constexpr int QUARTERS = 100;
constexpr int DAYS = 10;
constexpr int OVERVIEW_PAST_DAYS = 3;
constexpr int OVERVIEW_MONEY_OFFSET = DAYS - 1 - OVERVIEW_PAST_DAYS;
constexpr int QUARTER_SECONDS = 900;
constexpr time_t VALID_CLOCK = 1577836800;

struct Bin {
  float first;
  float second;
  uint32_t seconds;
  uint32_t secondSeconds;
};

struct Day {
  uint32_t start;
  uint16_t count;
  Bin bins[QUARTERS];
};

struct Money {
  double cost = 0;
  double income = 0;
  bool hasCost = false;
  bool hasIncome = false;
  bool partial = false;
  bool estimated = false;
};

struct View {
  Day today;
  Bin days[DAYS];
  double watts = NAN;
  bool simulated = false;
  bool estimated = false;
  double batterySoc = NAN;
  double batteryStoredKwh = NAN;
  double batteryReserveSoc = NAN;
  uint16_t batteryCounterDays = 0;
  uint8_t batteryQuarterSource[QUARTERS] = {};
  Bin batteryCounters[DAYS];
  Money pastMoney[DAYS - 1];
};

inline void clear(View& view) {
  view.today.start = 0;
  view.today.count = 0;
  for (auto& bin : view.today.bins) bin = {};
  for (auto& day : view.days) day = {};
  for (auto& day : view.batteryCounters) day = {};
  view.watts = NAN;
  view.simulated = false;
  view.estimated = false;
  view.batterySoc = view.batteryStoredKwh = NAN;
  view.batteryReserveSoc = NAN;
  view.batteryCounterDays = 0;
  for (auto& source : view.batteryQuarterSource) source = 0;
  for (auto& amount : view.pastMoney) amount = {};
}

inline const Bin& displayedDay(const View& view, unsigned index) {
  return view.batteryCounterDays & (1u << index) ? view.batteryCounters[index] : view.days[index];
}

inline uint32_t midnight(time_t now) {
  if (now < VALID_CLOCK || now > UINT32_MAX - 90000) return 0;
  tm local;
  if (!localtime_r(&now, &local)) return 0;
  local.tm_hour = local.tm_min = local.tm_sec = 0;
  local.tm_isdst = -1;
  return mktime(&local);
}

inline uint32_t nextMidnight(time_t start) {
  tm local;
  localtime_r(&start, &local);
  ++local.tm_mday;
  local.tm_isdst = -1;
  return mktime(&local);
}

inline uint32_t dayNumber(uint32_t start) { return (start + 43200) / 86400; }

inline Bin total(const Day& day) {
  Bin sum = {};
  for (int i = 0; i < day.count; ++i) {
    sum.first += day.bins[i].first;
    sum.second += day.bins[i].second;
    sum.seconds += day.bins[i].seconds;
    sum.secondSeconds += day.bins[i].secondSeconds;
  }
  return sum;
}

class Recorder {
 public:
  void begin(const char* storage, bool legacySecondMeasured) {
    key = storage;
    savedSecond = legacySecondMeasured;
    lock = xSemaphoreCreateMutex();
  }

  void record(time_t now, double firstWh, double secondWh, double watts, bool persist) {
    recordSample(now, firstWh, secondWh, watts, persist, false);
  }

  void recordPower(time_t now, double watts) {
    if (isfinite(watts)) recordSample(now, 0, 0, watts, true, true);
  }

  bool copyDay(uint32_t start, Day& result) {
    if (!lock) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    const Day* source = current.start == start ? &current : previousDay.start == start ? &previousDay : nullptr;
    if (source) result = *source;
    xSemaphoreGive(lock);
    return source != nullptr;
  }

  time_t lastSample() {
    if (!lock) return 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    const auto stamp = previousTime;
    xSemaphoreGive(lock);
    return stamp;
  }

  void snapshot(bool persist, View& view, uint32_t liveAgeMs = 45000) {
    clear(view);
    if (!lock) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    const auto start = persist ? midnight(time(nullptr)) : current.start;
    if (start) {
      if (!current.start && persist) open(start, true);
      if (current.start == start) view.today = current;
      else {
        view.today.start = start;
        view.today.count = (nextMidnight(start) - start) / QUARTER_SECONDS;
      }
      for (int i = 0; i < DAYS - 1; ++i) {
        const uint32_t number = dayNumber(start) - (DAYS - 1 - i);
        const auto& entry = totals[number % DAYS];
        if (entry.number == number) view.days[i] = entry.sum;
        if (current.start && dayNumber(current.start) == number) view.days[i] = total(current);
      }
      view.days[DAYS - 1] = total(view.today);
      if (previousTime && millis() - lastReading < liveAgeMs) view.watts = currentWatts;
    }
    xSemaphoreGive(lock);
  }

 private:
  void recordSample(time_t now, double firstWh, double secondWh, double watts, bool persist, bool fromPower) {
    const uint32_t start = midnight(now);
    if (!lock || !start || !isfinite(firstWh) || !isfinite(secondWh)) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (previousTime && now <= previousTime) {
      xSemaphoreGive(lock);
      return;
    }
    const time_t elapsed = now - previousTime;
    // Attribute the previous sample's power to the time until the next sample.
    const double firstDelta = fromPower ? max(0.0, currentWatts) * elapsed / 3600 : firstWh - previousFirst;
    const double secondDelta = fromPower ? max(0.0, -currentWatts) * elapsed / 3600 : secondWh - previousSecond;
    // Cumulative counters still measure the energy during a gap. Power-only samples do not.
    const bool canRecover = previousTime && (!fromPower || elapsed <= 45);
    const bool firstMeasured = canRecover && isfinite(firstDelta) && firstDelta >= 0;
    const bool secondMeasured = canRecover && isfinite(secondDelta) && secondDelta >= 0;
    time_t cursor = (firstMeasured || secondMeasured) ? previousTime : now;
    const bool hadDay = current.start != 0;
    if (!hadDay && persist) load(start);
    const auto savedDay = current.start;
    open(midnight(cursor), false);
    bool closedQuarter = false;
    while (cursor < now) {
      const unsigned index = (cursor - current.start) / QUARTER_SECONDS;
      const time_t boundary = current.start + (index + 1) * QUARTER_SECONDS;
      const time_t end = min(now, boundary);
      const auto seconds = end - cursor;
      auto& bin = current.bins[index];
      const double share = double(seconds) / elapsed;
      if (firstMeasured) {
        bin.first += firstDelta * share;
        bin.seconds += seconds;
      }
      if (secondMeasured) {
        bin.second += secondDelta * share;
        bin.secondSeconds += seconds;
      }
      cursor = end;
      closedQuarter |= end == boundary;
      if (index + 1 == current.count && end == boundary) open(midnight(cursor), false);
    }
    previousTime = now;
    previousFirst = firstWh;
    previousSecond = secondWh;
    currentWatts = watts;
    lastReading = millis();
    if (!hadDay || closedQuarter || current.start != savedDay) save(persist, current.start != savedDay);
    xSemaphoreGive(lock);
  }

  struct Daily { uint32_t number; Bin sum; };
  struct LegacyBin { float first, second; uint32_t seconds; };
  struct LegacyDaily { uint32_t number; LegacyBin sum; };
  struct LegacyDay { uint32_t start; uint16_t count; LegacyBin bins[QUARTERS]; };
  const char* key = nullptr;
  bool savedSecond = false;
  SemaphoreHandle_t lock = nullptr;
  Day current = {};
  Day previousDay = {};
  Daily totals[DAYS] = {};
  time_t previousTime = 0;
  double previousFirst = 0, previousSecond = 0, currentWatts = NAN;
  uint32_t lastReading = 0;

  void open(uint32_t start, bool persist) {
    if (current.start == start) return;
    if (persist && !current.start) load(start);
    if (current.start == start) return;
    if (current.start) {
      previousDay = current;
      const auto number = dayNumber(current.start);
      totals[number % DAYS] = {number, total(current)};
    }
    current.start = start;
    current.count = (nextMidnight(start) - start) / QUARTER_SECONDS;
    for (auto& bin : current.bins) bin = {};
    if (persist) save(true, true);
  }

  void load(uint32_t start) {
    Preferences storage;
    if (!storage.begin(key, true)) return;
    if (storage.getBytesLength("days-v2") == sizeof(totals)) {
      storage.getBytes("days-v2", totals, sizeof(totals));
    } else {
      LegacyDaily days[DAYS];
      if (storage.getBytesLength("days") == sizeof(days) && storage.getBytes("days", days, sizeof(days)) == sizeof(days)) {
        for (int i = 0; i < DAYS; ++i) totals[i] = {days[i].number, migrate(days[i].sum)};
      }
    }
    if (storage.getBytesLength("quarters-v2") == sizeof(current)) {
      storage.getBytes("quarters-v2", &current, sizeof(current));
    } else {
      LegacyDay saved;
      if (storage.getBytesLength("quarters") == sizeof(saved) &&
          storage.getBytes("quarters", &saved, sizeof(saved)) == sizeof(saved)) {
        current.start = saved.start;
        current.count = saved.count;
        for (int i = 0; i < QUARTERS; ++i) current.bins[i] = migrate(saved.bins[i]);
      }
    }
    if (current.start > start || current.count < 92 || current.count > QUARTERS) current.start = 0;
    storage.end();
  }

  Bin migrate(const LegacyBin& bin) const {
    return {bin.first, savedSecond ? bin.second : 0, bin.seconds, savedSecond ? bin.seconds : 0};
  }

  void save(bool persist, bool newDay) {
    if (!persist) return;
    Preferences storage;
    if (storage.begin(key, false)) {
      if (newDay) storage.putBytes("days-v2", totals, sizeof(totals));
      storage.putBytes("quarters-v2", &current, sizeof(current));
      storage.end();
    }
  }
};

inline void writeBin(String& json, const Bin& bin, bool separateCoverage) {
  if (!bin.seconds && !bin.secondSeconds) {
    json += "null";
    return;
  }
  json += '[';
  json += String(bin.first, 0);
  json += ',';
  json += String(bin.second, 0);
  json += ',';
  json += String(bin.seconds);
  if (separateCoverage) {
    json += ',';
    json += String(bin.secondSeconds);
  }
  json += ']';
}

inline String json(const View& view, bool separateCoverage) {
  String body = "{\"start\":";
  body += String(view.today.start);
  body += ",\"watts\":";
  body += isfinite(view.watts) ? String(view.watts, 0) : "null";
  body += ",\"simulated\":";
  body += view.simulated ? "true" : "false";
  if (view.estimated) body += ",\"estimated\":true";
  if (isfinite(view.batterySoc)) body += ",\"battery_soc\":" + String(view.batterySoc, 1);
  if (isfinite(view.batteryStoredKwh)) body += ",\"battery_stored_kwh\":" + String(view.batteryStoredKwh, 3);
  if (isfinite(view.batteryReserveSoc)) body += ",\"battery_reserve_soc\":" + String(view.batteryReserveSoc, 1);
  if (view.batteryCounterDays) body += ",\"battery_counter_days\":" + String(view.batteryCounterDays);
  bool hasQuarterSources = false;
  for (const auto source : view.batteryQuarterSource) hasQuarterSources |= source != 0;
  if (hasQuarterSources) {
    body += ",\"battery_quarter_source\":\"";
    for (int i = 0; i < view.today.count; ++i) body += char('0' + view.batteryQuarterSource[i]);
    body += '"';
  }
  body += ",\"quarters\":[";
  for (int i = 0; i < view.today.count; ++i) {
    if (i) body += ',';
    writeBin(body, view.today.bins[i], separateCoverage);
  }
  body += "],\"days\":[";
  for (int i = 0; i < DAYS; ++i) {
    if (i) body += ',';
    writeBin(body, displayedDay(view, i), separateCoverage);
  }
  body += ']';
  bool hasHistory = false;
  for (int i = OVERVIEW_MONEY_OFFSET; i < DAYS - 1; ++i)
    hasHistory |= view.pastMoney[i].hasCost || view.pastMoney[i].hasIncome;
  if (hasHistory) {
    body += R"JSON(,"past_money":[)JSON";
    for (int i = 0; i < OVERVIEW_PAST_DAYS; ++i) {
      if (i) body += ',';
      const auto& amount = view.pastMoney[OVERVIEW_MONEY_OFFSET + i];
      body += '[';
      body += amount.hasCost ? String(amount.cost, 4) : "null";
      body += ',';
      body += amount.hasIncome ? String(amount.income, 4) : "null";
      body += (amount.partial || amount.estimated) ? ",true]" : ",false]";
    }
    body += ']';
  }
  body += '}';
  return body;
}

inline bool readBins(const cJSON* array, Bin* bins, int count, bool legacySecondMeasured) {
  if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) != count) return false;
  const cJSON* item = array->child;
  for (int i = 0; i < count; ++i, item = item->next) {
    if (cJSON_IsNull(item)) continue;
    const int fields = cJSON_GetArraySize(item);
    if (!cJSON_IsArray(item) || (fields != 3 && fields != 4)) return false;
    double values[4] = {};
    for (int j = 0; j < fields; ++j) {
      const auto* value = cJSON_GetArrayItem(item, j);
      if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || value->valuedouble < 0 ||
          value->valuedouble > 1e9) return false;
      values[j] = value->valuedouble;
    }
    if (fields == 3 && legacySecondMeasured) values[3] = values[2];
    if (values[2] > 90000 || values[3] > 90000 || (!values[2] && !values[3])) return false;
    bins[i] = {values[2] ? float(values[0]) : 0, values[3] ? float(values[1]) : 0,
               uint32_t(values[2]), uint32_t(values[3])};
  }
  return true;
}

inline bool parse(const char* body, View& view, bool legacySecondMeasured) {
  cJSON* root = cJSON_ParseWithOpts(body, nullptr, true);
  if (!root) return false;
  const auto* start = cJSON_GetObjectItemCaseSensitive(root, "start");
  const auto* watts = cJSON_GetObjectItemCaseSensitive(root, "watts");
  const auto* quarters = cJSON_GetObjectItemCaseSensitive(root, "quarters");
  const int count = cJSON_GetArraySize(quarters);
  bool valid = cJSON_IsNumber(start) && start->valuedouble >= VALID_CLOCK &&
      start->valuedouble <= UINT32_MAX - 90000 && count >= 92 && count <= QUARTERS;
  if (valid) {
    view.today.start = uint32_t(start->valuedouble);
    view.today.count = count;
    view.watts = cJSON_IsNumber(watts) && isfinite(watts->valuedouble) ? watts->valuedouble : NAN;
    view.simulated = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "simulated"));
    view.estimated = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "estimated"));
    const auto* sources = cJSON_GetObjectItemCaseSensitive(root, "battery_quarter_source");
    if (cJSON_IsString(sources) && strlen(sources->valuestring) == size_t(count)) {
      for (int i = 0; i < count; ++i) {
        const char source = sources->valuestring[i];
        if (source >= '1' && source <= '3') view.batteryQuarterSource[i] = source - '0';
      }
    }
    const auto* soc = cJSON_GetObjectItemCaseSensitive(root, "battery_soc");
    const auto* stored = cJSON_GetObjectItemCaseSensitive(root, "battery_stored_kwh");
    if (cJSON_IsNumber(soc) && soc->valuedouble >= 0 && soc->valuedouble <= 100) view.batterySoc = soc->valuedouble;
    if (cJSON_IsNumber(stored) && isfinite(stored->valuedouble) && stored->valuedouble >= 0)
      view.batteryStoredKwh = stored->valuedouble;
    valid = readBins(quarters, view.today.bins, count, legacySecondMeasured) &&
        readBins(cJSON_GetObjectItemCaseSensitive(root, "days"), view.days, DAYS, legacySecondMeasured);
    const auto* pastMoney = cJSON_GetObjectItemCaseSensitive(root, "past_money");
    if (cJSON_IsArray(pastMoney) && cJSON_GetArraySize(pastMoney) == OVERVIEW_PAST_DAYS) {
      for (int i = 0; i < OVERVIEW_PAST_DAYS; ++i) {
        const auto* item = cJSON_GetArrayItem(pastMoney, i);
        if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) != 3) continue;
        const auto* cost = cJSON_GetArrayItem(item, 0);
        const auto* income = cJSON_GetArrayItem(item, 1);
        auto& amount = view.pastMoney[OVERVIEW_MONEY_OFFSET + i];
        amount.hasCost = cJSON_IsNumber(cost) && isfinite(cost->valuedouble);
        amount.hasIncome = cJSON_IsNumber(income) && isfinite(income->valuedouble);
        if (amount.hasCost) amount.cost = cost->valuedouble;
        if (amount.hasIncome) amount.income = income->valuedouble;
        amount.partial = cJSON_IsTrue(cJSON_GetArrayItem(item, 2));
      }
    }
  }
  cJSON_Delete(root);
  return valid;
}

inline void preferCoverage(Bin& dst, const Bin& other) {
  if (other.seconds > dst.seconds) {
    dst.first = other.first;
    dst.seconds = other.seconds;
  }
  if (other.secondSeconds > dst.secondSeconds) {
    dst.second = other.second;
    dst.secondSeconds = other.secondSeconds;
  }
}

}  // namespace EnergyHistory
