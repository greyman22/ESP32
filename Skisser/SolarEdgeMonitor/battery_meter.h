#pragma once

#include "p1_meter.h"
#include "modbus_tcp.h"

namespace BatteryMeter {

const IPAddress DONGLE(192, 168, 1, 248);
constexpr uint16_t MODBUS_PORT = 502;
constexpr uint8_t DONGLE_UNIT = 100;
constexpr uint16_t POWER_REGISTER = 37504;
constexpr uint16_t RATED_CAPACITY_REGISTER = 37758;  // Wh, two words
constexpr uint16_t SOC_REGISTER = 37760;              // Tenths of a percent
constexpr uint16_t FIRST_BATTERY_SOC_REGISTER = 37004; // Tenths of a percent
// Try the inverter addresses previously checked on this installation, then the dongle.
constexpr uint8_t STATUS_UNITS[] = {16, 1, DONGLE_UNIT};
constexpr uint32_t STATUS_POLL_MS = 60000;

static EnergyHistory::Recorder history;
static SemaphoreHandle_t lock = nullptr;
static EnergyHistory::View emulatedBattery;
static EnergyHistory::View emulatedGrid;
static uint32_t emulatedBatteryAt = 0;
static double batterySoc = NAN, batteryStoredKwh = NAN;
static uint32_t batteryStatusAt = 0;
static time_t batteryStatusTime = 0;
static SemaphoreHandle_t dongleLock = nullptr;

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
      if (millis() - batteryStatusAt < 2 * STATUS_POLL_MS) {
        view.batterySoc = batterySoc;
        view.batteryStoredKwh = batteryStoredKwh;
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
      pollBattery();
      pollChargeStatus();
      if (dongleLock) xSemaphoreGive(dongleLock);
    }
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}

}  // namespace BatteryMeter
