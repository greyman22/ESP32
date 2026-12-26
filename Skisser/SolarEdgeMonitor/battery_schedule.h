#pragma once

#include <WebServer.h>
#include <Preferences.h>
#include <esp_arduino_version.h>
#include "battery_meter.h"
#include "battery_plan.h"
#include "quarter_archive.h"
#include "spot_prices.h"

namespace BatterySchedule {

using namespace BatteryPlan;
constexpr uint16_t SCHEDULE = 47255, MODE = 47086;
constexpr uint8_t UNIT = 1;
constexpr char WEATHER_NAMESPACE[] = "fc-weather";
static_assert(sizeof(WEATHER_NAMESPACE) <= 16, "Weather cache namespace must fit in NVS");
enum Result { None, Queued, Active, Unverified, Failed, Full, Changed, Restored, StorageError, WrongMode, Offline,
              WaitingForToday };
static const char* const messages[] = {"", "Schemat är valt. Kortet försöker lägga in det från kl. 23:50.",
    "Schemat för valt dygn är verifierat i dongeln.", "Skrivningen kunde ännu inte verifieras. Kortet läser om.",
    "Dongeln behöll föregående schema.", "Förslaget ryms inte i dongelns 14 schemarader.",
    "Schemat har ändrats från annat håll.", "Veckoschemat är återställt.",
    "Kortet kunde inte spara återställningsinformationen.", "Växelriktaren behöver vara i driftläge Tidsschema (Huawei LUNA).",
    "Kortet kunde inte läsa schemat från dongeln. Försök igen.",
    "Väntar med schemabytet tills dagens sista period är slut."};

struct Saved {
  uint32_t day = 0;
  Block base;
  Block before;
  Block written;
  uint32_t previousDay = 0;
};
struct View {
  Plan current, optimized;
  uint32_t optimizedDay = 0, activeDay = 0;
  uint32_t currentAt = 0, scheduleAt = 0, modeAt = 0;
  bool available = false, tou = false, refresh = false, optimize = false, calculating = false;
  const char* forecastError = nullptr;
  uint32_t optimizedAt = 0;
  bool optimizedStored = false;
  bool applying = false;
  Result result = None;
};
struct DemandForecast {
  uint32_t day = 0, at = 0, receivedAt = 0;
  float net[SLOTS] = {};
  bool stored = false;
};
struct WeatherForecast {
  uint32_t start = 0, receivedAt = 0;
  float radiation[24] = {}, temperature[24] = {};
  bool stored = false;
};
struct PlanSource { uint32_t receivedAt = 0; bool stored = false; };
struct Automatic {
  bool enabled = false;
  uint32_t day = 0;
  Plan plan;
};
struct Pending {
  uint32_t day = 0;
  Plan plan;
};
static View view;
static DemandForecast demand;
static Automatic automatic;
static Pending manual;
static const char* automaticMessage = "";
static SemaphoreHandle_t mutex = nullptr;
static bool simulated = false;
static Saved saved;
static bool storageReady = false;
static bool verifyWrite = false;

inline uint32_t tomorrow() {
  const auto today = EnergyHistory::midnight(time(nullptr));
  return today ? EnergyHistory::nextMidnight(today) : 0;
}

inline String dateLabel(time_t day) {
  tm local;
  char text[11];
  if (!day || !localtime_r(&day, &local) || !strftime(text, sizeof(text), "%Y-%m-%d", &local)) return "";
  return String(text);
}

inline bool connect(WiFiClient& client) {
  if (BatteryMeter::DONGLE == WiFi.localIP() ||
      !client.connect(BatteryMeter::DONGLE, BatteryMeter::MODBUS_PORT, 1500)) return false;
  vTaskDelay(pdMS_TO_TICKS(1500));
  return true;
}

inline bool read(Block& block) {
  WiFiClient client;
  return connect(client) && ModbusTcp::readHolding(client, 1, UNIT, SCHEDULE, SIZE / 2, block.bytes);
}

inline bool readMode(uint16_t& mode) {
  uint8_t bytes[2];
  WiFiClient client;
  if (!connect(client) || !ModbusTcp::readHolding(client, 1, UNIT, MODE, 1, bytes)) return false;
  mode = word(bytes);
  return true;
}

inline void write(const Block& block) {
  WiFiClient client;
  // An absent acknowledgement is resolved by reading the schedule, without resending the write.
  if (connect(client)) ModbusTcp::writeHolding(client, UNIT, SCHEDULE, SIZE / 2, block.bytes);
}

inline bool persist(const Saved& record) {
  Preferences settings;
  if (!settings.begin("bat-schedule")) return false;
  const bool ok = settings.putBytes("schedule", &record, sizeof(record)) == sizeof(record);
  settings.end();
  if (ok) saved = record;
  return ok;
}

inline bool load() {
  Preferences settings;
  if (!settings.begin("bat-schedule")) return false;
  const auto size = settings.getBytesLength("schedule");
  // The earlier format ends immediately after written.
  constexpr auto legacySize = offsetof(Saved, previousDay);
  const bool ok = !size || ((size == sizeof(saved) || size == legacySize) &&
      settings.getBytes("schedule", &saved, size) == size);
  settings.end();
  return ok;
}

// Call while holding mutex.
inline bool storeManual(const Pending& update) {
  Preferences settings;
  if (!settings.begin("bat-schedule")) return false;
  const bool ok = settings.putBytes("manual", &update, sizeof(update)) == sizeof(update);
  settings.end();
  if (ok) manual = update;
  return ok;
}

inline void loadManual() {
  Preferences settings;
  if (!settings.begin("bat-schedule", true)) return;
  Pending record;
  if (settings.getBytesLength("manual") == sizeof(record) &&
      settings.getBytes("manual", &record, sizeof(record)) == sizeof(record) &&
      record.plan.count <= LIMIT) manual = record;
  settings.end();
}

// Call while holding mutex. An empty pending day keeps the daily switch enabled.
inline bool storeAutomatic(const Automatic& update) {
  Preferences settings;
  if (!settings.begin("bat-schedule")) return false;
  const bool ok = settings.putBytes("automatic-v2", &update, sizeof(update)) == sizeof(update);
  settings.end();
  if (ok) automatic = update;
  return ok;
}

inline void loadAutomatic() {
  Preferences settings;
  Automatic record;
  if (!settings.begin("bat-schedule", true)) return;
  if (settings.getBytesLength("automatic-v2") == sizeof(record) &&
      settings.getBytes("automatic-v2", &record, sizeof(record)) == sizeof(record) &&
      record.plan.count <= LIMIT) automatic = record;
  else if (settings.getBytesLength("automatic") == sizeof(record) &&
      settings.getBytes("automatic", &record, sizeof(record)) == sizeof(record))
    automatic.enabled = record.enabled;
  settings.end();
}

inline bool parseWeather(const cJSON* hourly, uint32_t day, WeatherForecast& result) {
  if (!day || EnergyHistory::nextMidnight(day) - day != 86400) return false;
  auto* stamp = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(hourly, "time"), 0);
  auto* sun = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(hourly, "shortwave_radiation"), 0);
  auto* temp = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(hourly, "temperature_2m"), 0);
  unsigned hours = 0;
  while (stamp && sun && temp) {
    const double offset = stamp->valuedouble - day - 3600;
    if (cJSON_IsNumber(stamp) && offset >= 0 && offset < 86400 && uint32_t(offset) % 3600 == 0 &&
        cJSON_IsNumber(sun) && cJSON_IsNumber(temp) && sun->valuedouble >= 0 &&
        unsigned(offset) / 3600 == hours) {
      if (std::isfinite(sun->valuedouble) && std::isfinite(temp->valuedouble)) {
        result.radiation[hours] = sun->valuedouble;
        result.temperature[hours] = temp->valuedouble;
        ++hours;
      }
    }
    stamp = stamp->next; sun = sun->next; temp = temp->next;
  }
  if (hours != 24) return false;
  result.start = day;
  result.receivedAt = time(nullptr);
  return true;
}

inline bool weather(WiFiClientSecure& secure, uint32_t day, WeatherForecast& result) {
  static WeatherForecast cache[2];
  static uint32_t lastAttempt = 0;
  static time_t archivedHour = 0;
  auto& previous = cache[EnergyHistory::dayNumber(day) % 2];
  const auto now = time(nullptr);
  if (previous.start != day) {
    previous = {};
    if (ForecastData::load(WEATHER_NAMESPACE, day, previous)) previous.stored = true;
  }
  const bool useFresh = previous.start == day && !previous.stored &&
      ForecastData::recent(previous.receivedAt, now, ForecastData::FRESH_SECONDS);
  if (!useFresh && (!lastAttempt || millis() - lastAttempt >= 300000)) {
    lastAttempt = millis();
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(2500);
    http.setTimeout(5000);
    SpotPrices::PriceBody body;
    bool received = false;
    if (WiFi.status() == WL_CONNECTED &&
        http.begin(secure, "https://api.open-meteo.com/v1/forecast?latitude=59.52&longitude=17.96&hourly=temperature_2m,shortwave_radiation&timeformat=unixtime&timezone=GMT&past_days=4&forecast_days=3")) {
      received = http.GET() == HTTP_CODE_OK && http.writeToStream(&body) > 0;
      http.end();
    }
    previous.stored = true;
    if (received) {
      auto* root = cJSON_ParseWithOpts(body.text.c_str(), nullptr, true);
      const auto* hourly = cJSON_GetObjectItemCaseSensitive(root, "hourly");
      if (hourly && archivedHour != now / 3600) {
        QuarterArchive::archiveTemperatures(hourly, now);
        archivedHour = now / 3600;
      }
      const auto today = EnergyHistory::midnight(now);
      if (today) {
        const uint32_t dates[] = {today, EnergyHistory::nextMidnight(today)};
        for (const auto date : dates) {
          WeatherForecast update;
          if (!parseWeather(hourly, date, update)) continue;
          cache[EnergyHistory::dayNumber(date) % 2] = update;
          ForecastData::save(WEATHER_NAMESPACE, update);
        }
      }
      cJSON_Delete(root);
    }
  }
  if (previous.start != day || !ForecastData::recent(previous.receivedAt, time(nullptr), ForecastData::MAX_WEATHER_AGE)) return false;
  result = previous;
  return true;
}

inline void estimateLoad(uint32_t day, float (&load)[SLOTS]) {
  constexpr unsigned HISTORY_DAYS = 7;
  std::fill_n(load, SLOTS, NAN);
  if (!QuarterArchive::ready) return;
  float samples[SLOTS][HISTORY_DAYS];
  uint8_t counts[SLOTS] = {};
  static CarChargeHistory::Journal car;
  bool storageError;
  CarChargeHistory::snapshot(car, storageError);
  // Read completed days only. Use the same local quarter of day on each date.
  for (unsigned lookback = 2; lookback < 2 + HISTORY_DAYS; ++lookback) {
    const auto start = QuarterArchive::cutoff(day, 0, lookback);
    if (QuarterArchive::countForDay(start) != SLOTS) continue;
    File file = FFat.open(QuarterArchive::path(start, ".qar"));
    if (!file) file = FFat.open(QuarterArchive::path(start, ".sav"));
    if (!file || !QuarterArchive::validHeader(file, start)) continue;
    for (unsigned i = 0; i < SLOTS; ++i) {
      QuarterArchive::Row row;
      if (file.read(reinterpret_cast<uint8_t*>(&row), sizeof(row)) != sizeof(row)) break;
      if (QuarterArchive::checksum(row) != row.checksum) continue;
      if ((row.flags & QuarterArchive::BATTERY_ALLOCATION) && (row.wh[3] || row.wh[4])) continue;
      bool complete = true;
      for (auto seconds : row.seconds) complete &= seconds == EnergyHistory::QUARTER_SECONDS;
      if (!complete) continue;
      const auto quarter = start + i * QUARTER_SECONDS;
      bool partial;
      const auto carWh = CarChargeHistory::dayWh(car, quarter, quarter + QUARTER_SECONDS, partial);
      const double houseWh = int64_t(row.wh[0]) - row.wh[1] + row.wh[2] - row.wh[3] + row.wh[4] - carWh;
      if (houseWh >= 0) samples[i][counts[i]++] = houseWh / 1000.f;
    }
  }
  for (unsigned i = 0; i < SLOTS; ++i) {
    if (counts[i] < 3) continue;
    load[i] = conservativeLoad(samples[i], counts[i]);
  }
}

inline void configureSecure(WiFiClientSecure& secure) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  secure.useBuiltinCACertBundle();
#else
  extern const uint8_t caBundleStart[] asm("_binary_x509_crt_bundle_start");
  secure.setCACertBundle(caBundleStart);
#endif
}

inline const char* optimizeTomorrow(uint32_t day, Plan& plan, PlanSource& source) {
  if (!day) return "Kortet väntar på rätt datum.";
  if (EnergyHistory::nextMidnight(day) - day != 86400) return "Optimeringen stöder ännu inte dygn med tidsomställning.";
  constexpr unsigned limit = LIMIT;
  WiFiClientSecure secure;
  configureSecure(secure);
  SpotPrices::Snapshot prices = {};
  prices.start = day;
  SpotPrices::poll(secure, false, &prices);
  WeatherForecast meteo;
  if (prices.count != SLOTS) return "Morgondagens kvartspriser saknas eller är ofullständiga.";
  if (!weather(secure, day, meteo)) return "Morgondagens väderprognos är inte tillgänglig.";
  float radiation[SLOTS], temperature[SLOTS], load[SLOTS];
  for (unsigned i = 0; i < SLOTS; ++i) {
    radiation[i] = meteo.radiation[i / 4];
    temperature[i] = meteo.temperature[i / 4];
  }
  source.receivedAt = std::min(prices.receivedAt, meteo.receivedAt);
  source.stored = meteo.stored || SpotPrices::state(prices, time(nullptr)) == ForecastData::Stored;
  estimateLoad(day, load);
  const auto traceSize = SLOTS * stateCount(limit);
  const auto valueSize = 2 * stateCount(limit) * sizeof(float);
  auto* trace = static_cast<uint8_t*>(ps_malloc(traceSize));
  if (!trace) trace = static_cast<uint8_t*>(malloc(traceSize));
  auto* values = static_cast<float*>(ps_malloc(valueSize));
  if (!values) values = static_cast<float*>(malloc(valueSize));
  const char* error = !trace || !values ? "För lite ledigt minne för optimeringen." :
      BatteryPlan::optimize(prices.prices, radiation, temperature, load, trace, values, limit, plan)
          ? nullptr : "Beräkningen av batterischemat misslyckades.";
  free(values);
  free(trace);
  return error;
}

inline bool forecastToday(uint32_t today, DemandForecast& result) {
  WiFiClientSecure secure;
  configureSecure(secure);
  WeatherForecast meteo;
  float load[SLOTS];
  if (!weather(secure, today, meteo)) return false;
  estimateLoad(EnergyHistory::nextMidnight(today), load);
  for (unsigned i = 0; i < SLOTS; ++i)
    result.net[i] = expectedDemand(meteo.radiation[i / 4], meteo.temperature[i / 4], load[i]);
  result.day = today;
  result.at = millis();
  result.receivedAt = meteo.receivedAt;
  result.stored = meteo.stored;
  return true;
}

inline ForecastData::State weatherState(const DemandForecast& data, uint32_t today, time_t now) {
  if (data.day != today || !ForecastData::recent(data.receivedAt, now, ForecastData::MAX_WEATHER_AGE)) return ForecastData::Missing;
  return data.stored || !ForecastData::recent(data.receivedAt, now, ForecastData::FRESH_SECONDS)
      ? ForecastData::Stored : ForecastData::Fresh;
}

inline ForecastData::State weatherStatus(time_t now) {
  if (!mutex) return ForecastData::Missing;
  xSemaphoreTake(mutex, portMAX_DELAY);
  const auto status = weatherState(demand, EnergyHistory::midnight(now), now);
  xSemaphoreGive(mutex);
  return status;
}

inline double forecastBalance(const EnergyHistory::View& battery, const SpotPrices::Snapshot& prices,
                              time_t now, bool& partial, const char*& missing) {
  const auto today = EnergyHistory::midnight(now);
  missing = "saknar batteridata";
  if (simulated || !mutex || !today || battery.simulated || battery.today.start != today ||
      !isfinite(battery.batteryStoredKwh) || !isfinite(battery.batterySoc)) return NAN;
  missing = "saknar spotpriser";
  if (prices.start != today || !prices.count) return NAN;
  missing = "tidsomställning";
  if (battery.today.count != SLOTS) return NAN;
  tm local;
  if (!localtime_r(&now, &local)) return NAN;
  xSemaphoreTake(mutex, portMAX_DELAY);
  const auto current = view.current;
  const auto forecast = demand;
  const bool scheduleValid = view.scheduleAt && millis() - view.scheduleAt < 600000;
  const bool modeValid = view.modeAt && millis() - view.modeAt < 900000;
  const bool tou = view.tou;
  xSemaphoreGive(mutex);
  missing = "saknar schema";
  if (!scheduleValid) return NAN;
  missing = "läser driftläge";
  if (!modeValid) return NAN;
  missing = "kräver tidsschema";
  if (!tou) return NAN;
  const auto measured = SpotPrices::batteryValue(battery, prices, now);
  partial = measured.partial || measured.estimated;
  const unsigned elapsed = now - today;
  for (unsigned i = 0; i < SLOTS && i * QUARTER_SECONDS < elapsed; ++i) {
    const unsigned seconds = std::min(unsigned(QUARTER_SECONDS), elapsed - i * QUARTER_SECONDS);
    const auto& bin = battery.today.bins[i];
    partial |= bin.seconds + 60 < seconds || bin.secondSeconds + 60 < seconds;
  }
  const float stored = battery.batteryStoredKwh;
  const float capacity = battery.batterySoc > 0 ? stored * 100 / battery.batterySoc : 20.7f;
  const float reserve = capacity * (isfinite(battery.batteryReserveSoc) ? battery.batteryReserveSoc : 5.0) / 100;
  const auto weatherStatus = weatherState(forecast, today, now);
  const float* net = weatherStatus != ForecastData::Missing ? forecast.net : nullptr;
  partial |= weatherStatus == ForecastData::Stored || SpotPrices::state(prices, now) == ForecastData::Stored;
  const auto remaining = remainingNet(current, 1u << local.tm_wday, elapsed, stored,
                                      std::max(capacity, stored), net, prices.prices, reserve);
  missing = net ? "saknar spotpriser" : "saknar väderdata";
  return measured.income - measured.cost + remaining;
}

inline Result reconcile(Block& current, uint32_t today) {
  if (today >= EnergyHistory::nextMidnight(saved.day)) {
    if (equal(current, saved.base)) return persist({}) ? Restored : StorageError;
    if (!equal(current, saved.written) && !(verifyWrite && equal(current, saved.before)))
      return persist({}) ? Changed : StorageError;
    write(saved.base);
    if (!read(current) || !equal(current, saved.base)) return Unverified;
    return persist({}) ? Restored : StorageError;
  }
  if (equal(current, saved.written)) {
    verifyWrite = false;
    return Active;
  }
  if (verifyWrite && equal(current, saved.before)) {
    verifyWrite = false;
    if (equal(current, saved.base)) return persist({}) ? Failed : StorageError;
    auto old = saved;
    if (saved.previousDay) old.day = saved.previousDay;
    old.previousDay = 0;
    old.before = old.written = current;
    return persist(old) ? Failed : StorageError;
  }
  return persist({}) ? Changed : StorageError;
}

constexpr bool due(uint32_t day, uint32_t today, uint32_t nextDay, time_t now) {
  return day && (day == today || (day == nextDay && now >= time_t(nextDay) - HANDOVER_MINUTES * 60));
}

inline bool hasRemainingPeriod(const Plan& current, const tm& local) {
  const auto weekday = 1u << local.tm_wday;
  const unsigned minute = local.tm_hour * 60 + local.tm_min;
  for (unsigned i = 0; i < current.count; ++i) {
    const auto& row = current.rows[i];
    if ((row.days & weekday) && row.end >= minute) return true;
  }
  return false;
}

inline bool dailyBlock(const Plan& plan, uint32_t day, Block& block) {
  tm local;
  const time_t stamp = day;
  return localtime_r(&stamp, &local) && forDay({}, plan, 1u << local.tm_wday, block);
}

inline Result activate(const Plan& plan, uint32_t day, Block& current) {
  if (!storageReady) return StorageError;
  const auto today = EnergyHistory::midnight(time(nullptr));
  if (!due(day, today, tomorrow(), time(nullptr))) return Changed;
  if (verifyWrite) return Unverified;
  uint16_t mode;
  if (!readMode(mode)) return Offline;
  if (mode != 5) return WrongMode;
  if (!read(current)) return Offline;
  if (saved.day && !equal(current, saved.written)) return Changed;
  Saved next;
  next.day = day;
  next.base = saved.day ? saved.base : current;
  next.before = current;
  next.previousDay = saved.day;
  if (!dailyBlock(plan, day, next.written)) return Full;
  if (saved.day == day && equal(current, next.written)) return Active;
  const auto now = time(nullptr);
  const auto currentDay = EnergyHistory::midnight(now);
  if (!due(day, currentDay, EnergyHistory::nextMidnight(currentDay), now)) return Changed;
  if (day != currentDay) {
    tm local;
    Plan running;
    if (!localtime_r(&now, &local) || !decode(current, running)) return Changed;
    if (hasRemainingPeriod(running, local)) return WaitingForToday;
  }
  if (!persist(next)) return StorageError;
  verifyWrite = true;
  if (!equal(current, next.written)) write(next.written);
  if (!read(current)) return Unverified;
  return reconcile(current, EnergyHistory::midnight(time(nullptr)));
}

inline void servicePending(uint32_t today, uint32_t nextDay) {
  static uint32_t lastAttempt = 0;
  static uint32_t lastAttemptDay = 0;
  if (!storageReady || verifyWrite) return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (manual.day && manual.day < today) storeManual({});
  if (automatic.day && (automatic.day < today || automatic.day == saved.day)) {
    Automatic cleared;
    cleared.enabled = automatic.enabled;
    storeAutomatic(cleared);
  }
  const auto now = time(nullptr);
  const bool chosenManually = due(manual.day, today, nextDay, now);
  Pending selected = manual;
  if (!chosenManually && automatic.enabled && automatic.day != saved.day && manual.day != automatic.day) {
    selected.day = automatic.day;
    selected.plan = automatic.plan;
  }
  const bool retry = lastAttemptDay != today || !lastAttempt || millis() - lastAttempt >= 30000;
  const bool apply = retry && due(selected.day, today, nextDay, now);
  view.applying = apply;
  xSemaphoreGive(mutex);
  if (!apply) return;

  lastAttempt = millis();
  lastAttemptDay = today;
  Block current;
  xSemaphoreTake(BatteryMeter::dongleLock, portMAX_DELAY);
  const Result result = activate(selected.plan, selected.day, current);
  xSemaphoreGive(BatteryMeter::dongleLock);
  Plan parsed;
  const bool valid = result == Active && decode(current, parsed);
  xSemaphoreTake(mutex, portMAX_DELAY);
  view.applying = false;
  view.result = result;
  if (!chosenManually) automaticMessage = messages[result];
  if (valid) {
    lastAttempt = 0;
    if (chosenManually && !storeManual({})) view.result = StorageError;
    view.current = parsed;
    view.available = view.tou = true;
    view.currentAt = view.scheduleAt = view.modeAt = millis();
    view.activeDay = saved.day;
  } else if (result == Unverified) {
    view.scheduleAt = 0;
  }
  xSemaphoreGive(mutex);
}

inline void serviceAutomatic(uint32_t nextDay) {
  static uint32_t lastAttempt = 0;
  static uint32_t attemptedDay = 0;
  if (!storageReady || saved.day == nextDay ||
      time(nullptr) < time_t(nextDay) - 3 * 3600) return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  const bool prepare = automatic.enabled && automatic.day != nextDay && manual.day != nextDay;
  xSemaphoreGive(mutex);
  if (!prepare || (lastAttempt && attemptedDay == nextDay && millis() - lastAttempt < 300000)) return;
  lastAttempt = millis();
  attemptedDay = nextDay;
  Plan plan;
  PlanSource source;
  const char* error = optimizeTomorrow(nextDay, plan, source);
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (automatic.enabled && manual.day != nextDay && nextDay == tomorrow()) {
    Automatic update;
    update.enabled = true;
    update.day = nextDay;
    update.plan = plan;
    if (error) automaticMessage = error;
    else if (!storeAutomatic(update)) automaticMessage = messages[StorageError];
    else {
      view.optimized = plan;
      view.optimizedDay = nextDay;
      view.optimizedAt = source.receivedAt;
      view.optimizedStored = source.stored;
      view.forecastError = nullptr;
      automaticMessage = "";
      lastAttempt = 0;
    }
  }
  xSemaphoreGive(mutex);
}

inline void task(void*) {
  storageReady = load();
  xSemaphoreTake(mutex, portMAX_DELAY);
  loadAutomatic();
  loadManual();
  xSemaphoreGive(mutex);
  verifyWrite = saved.day != 0;
  uint32_t lastMaintenance = millis() - 15000;
  uint32_t lastSchedule = 0, lastForecast = 0, forecastDay = 0;
  uint32_t lastModeAttempt = 0, lastModeSuccess = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(300));
    const auto day = tomorrow();
    if (!day || WiFi.status() != WL_CONNECTED) continue;
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool refresh = view.refresh || !lastSchedule || millis() - lastSchedule >= 300000;
    const bool optimize = view.optimize;
    view.refresh = view.optimize = false;
    xSemaphoreGive(mutex);
    const auto today = EnergyHistory::midnight(time(nullptr));
    servicePending(today, day);
    const bool maintenance = saved.day && (verifyWrite || today >= EnergyHistory::nextMidnight(saved.day)) &&
        millis() - lastMaintenance >= 15000;
    if (refresh || maintenance) {
      Block current;
      Plan parsed;
      xSemaphoreTake(BatteryMeter::dongleLock, portMAX_DELAY);
      Result result = None;
      bool available = read(current);
      if (maintenance) {
        lastMaintenance = millis();
        result = available ? reconcile(current, today) : Unverified;
        available = available && result != Unverified;
      }
      xSemaphoreGive(BatteryMeter::dongleLock);
      available = available && decode(current, parsed);
      lastSchedule = millis();
      xSemaphoreTake(mutex, portMAX_DELAY);
      view.activeDay = saved.day;
      if (result != None) view.result = result;
      view.currentAt = millis();
      if (available) {
        view.current = parsed;
        view.scheduleAt = view.currentAt;
      } else if (maintenance) {
        view.scheduleAt = 0;
      }
      view.available = available;
      xSemaphoreGive(mutex);
    }
    // The dongle can fail a second connection made immediately after reading the schedule.
    const auto nowMs = millis();
    if (nowMs - lastSchedule >= 5000 && (!lastModeSuccess || nowMs - lastModeSuccess >= 240000) &&
        (!lastModeAttempt || nowMs - lastModeAttempt >= 20000)) {
      lastModeAttempt = nowMs;
      uint16_t mode;
      xSemaphoreTake(BatteryMeter::dongleLock, portMAX_DELAY);
      const bool received = readMode(mode);
      xSemaphoreGive(BatteryMeter::dongleLock);
      if (received) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        view.tou = mode == 5;
        lastModeSuccess = view.modeAt = millis();
        xSemaphoreGive(mutex);
      }
    }
    serviceAutomatic(day);
    if (optimize) {
      Plan plan;
      PlanSource source;
      const char* error = optimizeTomorrow(day, plan, source);
      xSemaphoreTake(mutex, portMAX_DELAY);
      if (!error) {
        view.optimized = plan;
        view.optimizedDay = day;
        view.optimizedAt = source.receivedAt;
        view.optimizedStored = source.stored;
      } else {
        view.optimizedDay = 0;
      }
      view.forecastError = error;
      view.calculating = false;
      xSemaphoreGive(mutex);
    }
    if (forecastDay != today || !lastForecast || millis() - lastForecast >= 300000) {
      forecastDay = today;
      lastForecast = millis();
      xSemaphoreTake(mutex, portMAX_DELAY);
      const bool needed = demand.day != today || millis() - demand.at >= 1800000 || demand.stored;
      xSemaphoreGive(mutex);
      DemandForecast update;
      if (needed && forecastToday(today, update)) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        demand = update;
        xSemaphoreGive(mutex);
      }
    }
  }
}

inline void append(String& json, const Plan& plan) {
  json += '[';
  for (unsigned i = 0; i < plan.count; ++i) {
    if (i) json += ',';
    const auto& row = plan.rows[i];
    json += '['; json += row.start; json += ','; json += row.end; json += ',';
    json += row.action; json += ','; json += row.days; json += ']';
  }
  json += ']';
}

inline void routes(WebServer& server, bool emulated) {
  simulated = emulated;
  mutex = xSemaphoreCreateMutex();
  if (mutex && !emulated && (!BatteryMeter::dongleLock ||
      xTaskCreate(task, "BatSchedule", 12288, nullptr, 1, nullptr) != pdPASS)) {
    vSemaphoreDelete(mutex);
    mutex = nullptr;
  }
  server.on("/api/battery-schedule", HTTP_GET, [&server] {
    if (!mutex) { server.send(503, "application/json", "{}"); return; }
    const auto day = tomorrow();
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (!simulated && (!view.currentAt || millis() - view.currentAt >= 30000)) view.refresh = true;
    if (!simulated && day && server.arg("optimize") == "1" && !view.calculating) {
      view.optimize = view.calculating = true;
      view.forecastError = nullptr;
    }
    const View snapshot = view;
    const auto automaticEnabled = automatic.enabled;
    const auto automaticDay = automatic.day;
    const char* autoStatus = automaticMessage;
    const bool manualSelected = day && manual.day == day;
    const bool queued = manualSelected || (day && automatic.enabled && automatic.day == day &&
        snapshot.activeDay != day);
    const Plan queuedPlan = manualSelected ? manual.plan : automatic.plan;
    xSemaphoreGive(mutex);
    String json = "{\"day\":\"" + dateLabel(day) + "\",\"active\":\"" + dateLabel(snapshot.activeDay) + "\"";
    json += ",\"live\":"; json += simulated ? "false" : "true";
    json += ",\"automatic\":"; json += automaticEnabled ? "true" : "false";
    json += ",\"automaticDay\":\"" + dateLabel(automaticDay) + "\"";
    json += ",\"automaticMessage\":\""; json += autoStatus; json += "\"";
    json += ",\"busy\":"; json += snapshot.applying ? "true" : "false";
    json += ",\"queued\":"; if (queued) append(json, queuedPlan); else json += "null";
    json += ",\"queuedManual\":"; json += manualSelected ? "true" : "false";
    json += ",\"calculating\":"; json += snapshot.calculating ? "true" : "false";
    json += ",\"forecastFailed\":"; json += snapshot.forecastError ? "true" : "false";
    json += ",\"forecastError\":\""; if (snapshot.forecastError) json += snapshot.forecastError; json += '"';
    json += ",\"optimizedStored\":";
    json += snapshot.optimizedDay == day && (snapshot.optimizedStored ||
        !ForecastData::recent(snapshot.optimizedAt, time(nullptr), ForecastData::FRESH_SECONDS)) ? "true" : "false";
    json += ",\"loading\":"; json += !simulated && !snapshot.currentAt ? "true" : "false";
    json += ",\"message\":\""; json += messages[snapshot.result]; json += "\"";
    json += ",\"current\":"; if (snapshot.available) append(json, snapshot.current); else json += "null";
    json += ",\"plans\":[";
    for (unsigned choice = 0; choice < Choices; ++choice) {
      if (choice) json += ',';
      if (choice < Optimized) append(json, preset(Choice(choice)));
      else if (snapshot.optimizedDay && snapshot.optimizedDay == day) append(json, snapshot.optimized);
      else json += "null";
    }
    json += "]}";
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", json);
  });
  server.on("/api/battery-schedule/automatic", HTTP_POST, [&server] {
    if (simulated || !mutex || server.header("X-Battery-Schedule") != "dashboard") {
      server.send(403, "text/plain", "Batteristyrning är inte tillgänglig.");
      return;
    }
    const String enabled = server.arg("enabled");
    if (enabled != "1" && enabled != "0") {
      server.send(400, "text/plain", "Välj om automatiken ska vara på eller av.");
      return;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    Automatic update;
    update.enabled = enabled == "1";
    const bool applying = view.applying;
    const bool ok = !applying && (update.enabled == automatic.enabled || storeAutomatic(update));
    if (ok) automaticMessage = "";
    xSemaphoreGive(mutex);
    if (ok) server.send(200, "text/plain", "");
    else if (applying) server.send(409, "text/plain", "Ett schema håller på att skrivas.");
    else server.send(503, "text/plain", "Kunde inte spara inställningen för automatiken.");
  });
  server.on("/api/battery-schedule", HTTP_POST, [&server] {
    if (simulated || !mutex || server.header("X-Battery-Schedule") != "dashboard") {
      server.send(403, "text/plain", "Batteristyrning är inte tillgänglig.");
      return;
    }
    const auto day = tomorrow();
    const String choice = server.arg("choice");
    if (!day || server.arg("day") != dateLabel(day) || choice.length() != 1 || choice[0] < '0' || choice[0] > '3') {
      server.send(400, "text/plain", "Datumet eller förslaget har ändrats. Välj ett förslag igen.");
      return;
    }
    const auto selected = Choice(choice[0] - '0');
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool allowed = !view.applying && view.result != Unverified &&
        (selected != Optimized || (!view.calculating && view.optimizedDay == day));
    bool stored = false;
    if (allowed) {
      Pending update;
      update.day = day;
      update.plan = selected == Optimized ? view.optimized : preset(selected);
      stored = storeManual(update);
      if (stored) view.result = Queued;
    }
    xSemaphoreGive(mutex);
    if (stored) server.send(202, "text/plain", "Förslaget är sparat till schemabytet.");
    else if (allowed) server.send(503, "text/plain", "Kortet kunde inte spara det valda schemat.");
    else server.send(409, "text/plain", "En ändring pågår eller förslaget är inaktuellt.");
  });
}

}  // namespace BatterySchedule
