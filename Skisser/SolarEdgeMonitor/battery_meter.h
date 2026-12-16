#pragma once

#include "p1_meter.h"
#include "modbus_tcp.h"

namespace BatteryMeter {

const IPAddress DONGLE(192, 168, 1, 248);
constexpr uint16_t MODBUS_PORT = 502;
constexpr uint8_t DONGLE_UNIT = 100;
constexpr uint16_t POWER_REGISTER = 37504;

static EnergyHistory::Recorder history;
static SemaphoreHandle_t lock = nullptr;
static EnergyHistory::View emulatedBattery;
static EnergyHistory::View emulatedGrid;

inline void pollBattery() {
  if (DONGLE == WiFi.localIP()) return;
  WiFiClient client;
  if (!client.connect(DONGLE, MODBUS_PORT, 1500)) return;
  vTaskDelay(pdMS_TO_TICKS(1500));
  uint8_t power[4];
  if (!ModbusTcp::readHolding(client, 1, DONGLE_UNIT, POWER_REGISTER, 2, power)) return;
  const uint32_t rawPower = ModbusTcp::doubleWordAt(power);
  if (rawPower == INT32_MAX || rawPower == 0x80000000u) return;
  history.recordPower(time(nullptr), int32_t(rawPower));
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
  xSemaphoreGive(lock);
}

// These snapshots are copied by the WebServer task. The polling task owns the sources.
inline void snapshot(bool emulated, bool battery, EnergyHistory::View& view) {
  if (!emulated) {
    auto& recorder = battery ? history : P1Meter::history;
    recorder.snapshot(true, view);
    view.estimated = battery;
    return;
  }
  if (!lock) {
    EnergyHistory::clear(view);
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  view = battery ? emulatedBattery : emulatedGrid;
  xSemaphoreGive(lock);
  if (battery || view.simulated) return;
  if (!view.today.start) {
    P1Meter::history.snapshot(false, view);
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
      pollBattery();
    }
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}

}  // namespace BatteryMeter
