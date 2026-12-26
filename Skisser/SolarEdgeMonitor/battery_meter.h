#pragma once

#include <algorithm>
#include "p1_meter.h"
#include "modbus_tcp.h"
#include "battery_quarter_counters.h"

namespace BatteryMeter {

const IPAddress DONGLE(192, 168, 1, 248);
constexpr uint16_t MODBUS_PORT = 502;
constexpr uint8_t DONGLE_UNIT = 100;
constexpr uint16_t POWER_REGISTER = 37504;
constexpr uint16_t RATED_CAPACITY_REGISTER = 37758;  // Wh, two words
constexpr uint16_t SOC_REGISTER = 37760;              // Tenths of a percent
constexpr uint16_t FIRST_BATTERY_SOC_REGISTER = 37004; // Tenths of a percent
// Try the inverter addresses previously checked on this installation, then the dongle.
constexpr uint8_t INVERTER_UNIT = 1;
constexpr uint8_t STATUS_UNITS[] = {INVERTER_UNIT, 16, DONGLE_UNIT};
constexpr uint32_t STATUS_POLL_MS = 60000;
constexpr uint16_t DAILY_ENERGY_REGISTER = 37784, RESERVE_REGISTER = 47082;
struct DailyCounter { uint32_t start, stamp, inWh, outWh; };

static EnergyHistory::Recorder history;
static SemaphoreHandle_t lock = nullptr;
static EnergyHistory::View emulatedBattery;
static EnergyHistory::View emulatedGrid;
static uint32_t emulatedBatteryAt = 0;
static double batterySoc = NAN, batteryStoredKwh = NAN;
static uint32_t batteryStatusAt = 0;
static time_t batteryStatusTime = 0;
static SemaphoreHandle_t dongleLock = nullptr;
static DailyCounter daily[EnergyHistory::DAYS] = {};
static BatteryQuarterCounters::State quarterCounters;
static_assert(BatteryQuarterCounters::QUARTERS == EnergyHistory::QUARTERS, "Battery quarter capacity");
static double reserveSoc = NAN;
static uint32_t reserveAt = 0;

inline void loadDailyCounters() {
  Preferences settings;
  if (!settings.begin("bat-counter", true)) return;
  DailyCounter saved[EnergyHistory::DAYS];
  if (settings.getBytesLength("days") == sizeof(saved) && settings.getBytes("days", saved, sizeof(saved)) == sizeof(saved)) {
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(daily, saved, sizeof(daily));
    xSemaphoreGive(lock);
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  if (settings.getBytesLength("quarters-v1") == sizeof(quarterCounters))
    settings.getBytes("quarters-v1", &quarterCounters, sizeof(quarterCounters));
  xSemaphoreGive(lock);
  settings.end();
}

inline bool pollDailyCounters() {
  static uint32_t attemptedAt = 0, savedAt = 0;
  static uint32_t savedDay = 0;
  static bool dirty = false;
  static bool quarterDirty = false;
  if (!lock || DONGLE == WiFi.localIP()) return false;
  const auto now = time(nullptr);
  const auto day = EnergyHistory::midnight(now);
  if (!day) return false;
  const auto nextDay = EnergyHistory::nextMidnight(day);
  const auto target = BatteryQuarterCounters::scheduledBoundary(now, nextDay);
  const bool urgent = target && (quarterCounters.today.start != day || quarterCounters.last.boundary < target);
  if (attemptedAt && millis() - attemptedAt < (urgent ? 12000u : STATUS_POLL_MS)) return false;
  attemptedAt = millis();
  WiFiClient client;
  if (!client.connect(DONGLE, MODBUS_PORT, 1500)) return true;
  vTaskDelay(pdMS_TO_TICKS(1500));
  uint8_t bytes[8];
  if (!ModbusTcp::readHolding(client, 1, INVERTER_UNIT, DAILY_ENERGY_REGISTER, 4, bytes)) return true;
  const auto stamp = time(nullptr);
  const auto charge = ModbusTcp::doubleWordAt(bytes), discharge = ModbusTcp::doubleWordAt(bytes + 4);
  if (EnergyHistory::midnight(stamp) != day || charge > 100000 || discharge > 100000) return true;
  auto& slot = daily[EnergyHistory::dayNumber(day) % EnergyHistory::DAYS];
  xSemaphoreTake(lock, portMAX_DELAY);
  const bool changed = slot.start != day || slot.inWh != charge * 10 || slot.outWh != discharge * 10;
  slot = {day, uint32_t(stamp), charge * 10, discharge * 10};
  const auto boundary = BatteryQuarterCounters::scheduledBoundary(stamp, nextDay);
  if (boundary) {
    const BatteryQuarterCounters::Reading reading = {uint32_t(stamp), boundary, slot.inWh, slot.outWh};
    quarterDirty |= BatteryQuarterCounters::observe(quarterCounters, day, nextDay, reading);
  }
  xSemaphoreGive(lock);
  dirty |= changed;
  const auto toMidnight = nextDay - stamp;
  const bool closing = toMidnight <= 120;
  const bool saveDaily = closing || (dirty && (savedDay != day || millis() - savedAt >= 900000));
  if (saveDaily || quarterDirty) {
    Preferences settings;
    if (settings.begin("bat-counter")) {
      if (saveDaily && settings.putBytes("days", daily, sizeof(daily)) == sizeof(daily)) {
        savedAt = millis();
        savedDay = day;
        dirty = false;
      }
      if (quarterDirty && settings.putBytes("quarters-v1", &quarterCounters, sizeof(quarterCounters)) == sizeof(quarterCounters))
        quarterDirty = false;
    }
    settings.end();
  }
  return true;
}

// Call while holding the battery lock.
inline void overlayCounters(EnergyHistory::Day& day, uint8_t* sources) {
  if (!day.start) return;
  const auto* counters = quarterCounters.today.start == day.start ? &quarterCounters.today :
      quarterCounters.yesterday.start == day.start ? &quarterCounters.yesterday : nullptr;
  if (!counters) return;
  for (unsigned i = 0; i < day.count; ++i) {
    const auto& quarter = counters->bins[i];
    if (quarter.source != BatteryQuarterCounters::Counter && quarter.source != BatteryQuarterCounters::Estimated) continue;
    day.bins[i] = {float(quarter.inWh), float(quarter.outWh), EnergyHistory::QUARTER_SECONDS, EnergyHistory::QUARTER_SECONDS};
    sources[i] = quarter.source;
  }
}

inline bool copyQuarterDay(uint32_t start, EnergyHistory::Day& day, uint8_t* sources) {
  if (!lock || !start) return false;
  if (!history.copyDay(start, day)) {
    day = {};
    day.start = start;
    day.count = (EnergyHistory::nextMidnight(start) - start) / EnergyHistory::QUARTER_SECONDS;
    if (day.count > EnergyHistory::QUARTERS) return false;
  }
  std::fill_n(sources, EnergyHistory::QUARTERS, 0);
  xSemaphoreTake(lock, portMAX_DELAY);
  overlayCounters(day, sources);
  xSemaphoreGive(lock);
  return true;
}

inline bool pollReserve() {
  static uint32_t attemptedAt = 0;
  if (!lock || DONGLE == WiFi.localIP() || (attemptedAt && millis() - attemptedAt < (reserveAt ? 900000 : 60000))) return false;
  attemptedAt = millis();
  WiFiClient client;
  if (!client.connect(DONGLE, MODBUS_PORT, 1500)) return true;
  vTaskDelay(pdMS_TO_TICKS(1500));
  uint8_t bytes[2];
  if (ModbusTcp::readHolding(client, 1, INVERTER_UNIT, RESERVE_REGISTER, 1, bytes) && ModbusTcp::wordAt(bytes) <= 1000) {
    xSemaphoreTake(lock, portMAX_DELAY);
    reserveSoc = ModbusTcp::wordAt(bytes) / 10.0;
    reserveAt = millis();
    xSemaphoreGive(lock);
  }
  return true;
}

inline bool storedEnergySample(uint32_t& stamp, uint32_t& wh) {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  const bool valid = batteryStatusTime >= EnergyHistory::VALID_CLOCK && isfinite(batteryStoredKwh) &&
      millis() - batteryStatusAt < 2 * STATUS_POLL_MS;
  if (valid) {
    stamp = uint32_t(batteryStatusTime);
    wh = lround(batteryStoredKwh * 1000);
  }
  xSemaphoreGive(lock);
  return valid;
}

inline uint16_t readChargeStatus(WiFiClient& client, uint8_t unit, uint32_t& capacityWh) {
  uint8_t data[6];
  uint16_t soc = UINT16_MAX;
  if (ModbusTcp::readHolding(client, 1, unit, RATED_CAPACITY_REGISTER, 3, data)) {
    const auto capacity = ModbusTcp::doubleWordAt(data);
    if (capacity && capacity < INT32_MAX) capacityWh = capacity;
    soc = ModbusTcp::wordAt(data + 4);
  }
  if (soc > 1000 && client.connected() && ModbusTcp::readHolding(client, 2, unit, SOC_REGISTER, 1, data))
    soc = ModbusTcp::wordAt(data);
  if (soc <= 1000 && !capacityWh && client.connected() &&
      ModbusTcp::readHolding(client, 3, unit, RATED_CAPACITY_REGISTER, 2, data)) {
    const auto capacity = ModbusTcp::doubleWordAt(data);
    if (capacity && capacity < INT32_MAX) capacityWh = capacity;
  }
  if (soc > 1000 && client.connected() &&
      ModbusTcp::readHolding(client, 4, unit, FIRST_BATTERY_SOC_REGISTER, 1, data)) {
    soc = ModbusTcp::wordAt(data);
    // An individual battery's SOC cannot be combined with the system's rated capacity.
    capacityWh = 0;
  }
  return soc;
}

inline void pollChargeStatus() {
  static uint32_t lastAttempt = 0;
  static unsigned source = 0;
  static bool found = false;
  if (!lock || DONGLE == WiFi.localIP() ||
      (lastAttempt && millis() - lastAttempt < (found ? STATUS_POLL_MS : 15000))) return;
  lastAttempt = millis();
  WiFiClient client;
  if (!client.connect(DONGLE, MODBUS_PORT, 1500)) return;
  vTaskDelay(pdMS_TO_TICKS(1500));
  uint32_t capacityWh = 0;
  const uint16_t soc = readChargeStatus(client, STATUS_UNITS[source], capacityWh);
  if (soc > 1000) {
    found = false;
    source = (source + 1) % (sizeof(STATUS_UNITS) / sizeof(STATUS_UNITS[0]));
    return;
  }
  found = true;
  xSemaphoreTake(lock, portMAX_DELAY);
  batterySoc = soc / 10.0;
  batteryStoredKwh = capacityWh ? capacityWh * batterySoc / 100000.0 : NAN;
  batteryStatusAt = millis();
  batteryStatusTime = time(nullptr);
  xSemaphoreGive(lock);
}

inline void pollBattery() {
  if (DONGLE == WiFi.localIP()) return;
  WiFiClient client;
  if (!client.connect(DONGLE, MODBUS_PORT, 1500)) return;
  vTaskDelay(pdMS_TO_TICKS(1500));
  uint8_t power[4];
  if (!ModbusTcp::readHolding(client, 1, DONGLE_UNIT, POWER_REGISTER, 2, power)) return;
  const uint32_t rawPower = ModbusTcp::doubleWordAt(power);
  if (rawPower != INT32_MAX && rawPower != 0x80000000u) history.recordPower(time(nullptr), int32_t(rawPower));
}

inline void pollEmulator(const char* url, EnergyHistory::View& target, bool battery) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(battery ? 6000 : 4500);
  http.setReuse(false);
  if (!http.begin(client, url)) return;
  P1Meter::Body body;
  const bool received = http.GET() == HTTP_CODE_OK && http.writeToStream(&body) > 0;
  http.end();
  EnergyHistory::View view = {};
  if (!received || strlen(body.data) != body.used || !EnergyHistory::parse(body.data, view, battery)) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  target = view;
  if (battery) emulatedBatteryAt = millis();
  xSemaphoreGive(lock);
}

// These snapshots are copied by the WebServer task. The polling task owns the sources.
inline void snapshot(bool emulated, bool battery, EnergyHistory::View& view) {
  if (!emulated) {
    auto& recorder = battery ? history : P1Meter::history;
    recorder.snapshot(true, view, battery ? 45000 : P1Meter::FRESH_MS);
    view.estimated = battery;
    if (battery && lock) {
      xSemaphoreTake(lock, portMAX_DELAY);
      overlayCounters(view.today, view.batteryQuarterSource);
      view.days[EnergyHistory::DAYS - 1] = EnergyHistory::total(view.today);
      if (millis() - batteryStatusAt < 2 * STATUS_POLL_MS) {
        view.batterySoc = batterySoc;
        view.batteryStoredKwh = batteryStoredKwh;
      }
      if (reserveAt && millis() - reserveAt < 1800000) view.batteryReserveSoc = reserveSoc;
      for (int i = EnergyHistory::DAYS - 1; i >= 0 && view.today.start; --i) {
        const auto day = EnergyHistory::midnight(time_t(view.today.start) + 43200 -
                                                (EnergyHistory::DAYS - 1 - i) * 86400);
        const auto& counter = daily[EnergyHistory::dayNumber(day) % EnergyHistory::DAYS];
        if (counter.start != day || counter.stamp < day || counter.stamp >= EnergyHistory::nextMidnight(day)) continue;
        const auto seconds = uint32_t(counter.stamp - day);
        // A saved older sample must not replace a more complete day after a reboot.
        if (i == EnergyHistory::DAYS - 1 && time(nullptr) - counter.stamp >= 5 * STATUS_POLL_MS / 1000) continue;
        if (i != EnergyHistory::DAYS - 1 && seconds + 120 < EnergyHistory::nextMidnight(day) - day &&
            seconds < view.days[i].seconds) continue;
        const auto coverage = max(uint32_t(1), seconds);
        view.batteryCounters[i] = {float(counter.inWh), float(counter.outWh), coverage, coverage};
        view.batteryCounterDays |= 1u << i;
      }
      xSemaphoreGive(lock);
    }
    return;
  }
  if (!lock) {
    EnergyHistory::clear(view);
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  view = battery ? emulatedBattery : emulatedGrid;
  if (battery) {
    const auto age = millis() - emulatedBatteryAt;
    if (age >= 45000) view.watts = NAN;
    if (age >= 2 * STATUS_POLL_MS) view.batterySoc = view.batteryStoredKwh = NAN;
  }
  xSemaphoreGive(lock);
  if (battery || view.simulated) return;
  if (!view.today.start) {
    P1Meter::history.snapshot(false, view, P1Meter::FRESH_MS);
    return;
  }
  static EnergyHistory::View local;
  P1Meter::history.snapshot(false, local);
  if (local.today.start == view.today.start) {
    for (int i = 0; i < view.today.count; ++i) {
      EnergyHistory::preferCoverage(view.today.bins[i], local.today.bins[i]);
    }
    view.days[EnergyHistory::DAYS - 1] = EnergyHistory::total(view.today);
    for (int i = 0; i < EnergyHistory::DAYS - 1; ++i) {
      EnergyHistory::preferCoverage(view.days[i], local.days[i]);
    }
  }
}

inline void task(void* profile) {
  const bool emulated = *static_cast<const bool*>(profile);
  if (!emulated) loadDailyCounters();
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (emulated) {
      pollEmulator("http://192.0.2.10:8080/grid-energy-v2", emulatedGrid, false);
      pollEmulator("http://192.0.2.10:8080/battery", emulatedBattery, true);
    } else {
      if (dongleLock) xSemaphoreTake(dongleLock, portMAX_DELAY);
      const bool counted = pollDailyCounters();
      pollBattery();
      if (!counted && !pollReserve()) pollChargeStatus();
      if (dongleLock) xSemaphoreGive(dongleLock);
    }
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}

}  // namespace BatteryMeter
