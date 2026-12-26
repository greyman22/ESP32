#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <cJSON.h>
#include <freertos/semphr.h>
#include <math.h>
#include "car_charging.h"
#include "car_charge_history.h"
#include "energy_history.h"

namespace P1Meter {

constexpr uint32_t POLL_MS = 15000;
constexpr uint32_t FRESH_MS = 60000;
constexpr char LIVE_URL[] = "http://192.168.1.249/api/v1/data";
constexpr char EMULATOR_URL[] = "http://192.0.2.10:8080/p1";

struct Reading {
  double watts = 0;
  CarCharging::Power load;
  CarCharging::Indication carCharging;
  double imported = 0;
  double exported = 0;
  uint32_t receivedAt = 0;
  bool available = false;
  bool stale = false;
  bool simulated = false;
  time_t timestamp = 0;
};

static Reading latest;
static SemaphoreHandle_t lock = nullptr;
static EnergyHistory::Recorder history;
static CarCharging::Detector charging;
constexpr unsigned POWER_TRACE_SAMPLES = 60 * 60 * 1000 / POLL_MS;
constexpr int32_t MISSING_POWER = INT32_MIN;

struct PowerSample {
  uint32_t timestamp;
  int32_t watts[4];  // Total, L1, L2, L3.
};

static PowerSample powerTrace[POWER_TRACE_SAMPLES];
static unsigned traceNext = 0, traceCount = 0;

inline int32_t traceWatts(double watts) {
  return isfinite(watts) && fabs(watts) < 1e6 ? lround(watts) : MISSING_POWER;
}

// Called while the P1 task owns the lock.
inline void recordPowerSample(const Reading& reading) {
  if (!reading.timestamp) return;
  powerTrace[traceNext] = {uint32_t(reading.timestamp), {traceWatts(reading.watts),
      traceWatts(reading.load.phase[0]), traceWatts(reading.load.phase[1]), traceWatts(reading.load.phase[2])}};
  traceNext = (traceNext + 1) % POWER_TRACE_SAMPLES;
  if (traceCount < POWER_TRACE_SAMPLES) ++traceCount;
}

inline unsigned copyPowerTrace(PowerSample (&result)[POWER_TRACE_SAMPLES]) {
  if (!lock) return 0;
  const auto now = time(nullptr);
  xSemaphoreTake(lock, portMAX_DELAY);
  const unsigned first = (traceNext + POWER_TRACE_SAMPLES - traceCount) % POWER_TRACE_SAMPLES;
  unsigned count = 0;
  for (unsigned i = 0; i < traceCount; ++i) {
    const auto& sample = powerTrace[(first + i) % POWER_TRACE_SAMPLES];
    if (sample.timestamp <= now && now - sample.timestamp <= 3600) result[count++] = sample;
  }
  xSemaphoreGive(lock);
  return count;
}

class Body : public Stream {
 public:
  char data[4096] = {};
  size_t used = 0;

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t count) override {
    if (count >= sizeof(data) - used) return 0;
    memcpy(data + used, bytes, count);
    used += count;
    data[used] = '\0';
    return count;
  }
};

inline double number(const cJSON* root, const char* key) {
  const cJSON* field = cJSON_GetObjectItemCaseSensitive(root, key);
  return cJSON_IsNumber(field) ? field->valuedouble : NAN;
}

inline bool poll(bool emulated, Reading& reading) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(emulated ? 4500 : 2500);
  http.setReuse(false);
  if (!http.begin(client, emulated ? EMULATOR_URL : LIVE_URL)) return false;
  const char* headers[] = {"X-Data-Source"};
  http.collectHeaders(headers, 1);
  Body body;
  const bool received = http.GET() == HTTP_CODE_OK && http.writeToStream(&body) > 0;
  const bool simulated = emulated && http.header("X-Data-Source") == "simulated";
  http.end();
  if (!received || strlen(body.data) != body.used) return false;
  cJSON* root = cJSON_ParseWithOpts(body.data, nullptr, true);
  const double watts = number(root, "active_power_w");
  reading.load.phase[0] = number(root, "active_power_l1_w");
  reading.load.phase[1] = number(root, "active_power_l2_w");
  reading.load.phase[2] = number(root, "active_power_l3_w");
  const double imported = number(root, "total_power_import_kwh");
  const double exported = number(root, "total_power_export_kwh");
  const double timestamp = emulated ? number(root, "unix_time") : time(nullptr);
  cJSON_Delete(root);
  if (!isfinite(watts) || !isfinite(imported) || !isfinite(exported) || imported < 0 || exported < 0)
    return false;
  reading.watts = watts;
  reading.imported = imported;
  reading.exported = exported;
  reading.receivedAt = millis();
  reading.available = true;
  reading.simulated = simulated;
  if (timestamp >= EnergyHistory::VALID_CLOCK && timestamp <= UINT32_MAX) reading.timestamp = time_t(timestamp);
  return true;
}

// Call while holding the P1 lock.
inline void expireCharging(uint32_t now) {
  if (!charging.expire(now)) return;
  latest.carCharging = {};
  CarChargeHistory::record(time(nullptr), 0, false);
}

inline Reading snapshot() {
  if (!lock) return {};
  xSemaphoreTake(lock, portMAX_DELAY);
  expireCharging(millis());
  Reading result = latest;
  xSemaphoreGive(lock);
  if (result.available && millis() - result.receivedAt >= FRESH_MS) result.stale = true;
  return result;
}

inline bool setChargingStatus(bool on) {
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  const auto now = millis();
  expireCharging(now);
  latest.carCharging = charging.setManual(on, now);
  CarChargeHistory::record(time(nullptr), latest.carCharging.watts, true);
  xSemaphoreGive(lock);
  return true;
}

inline void task(void* profile) {
  const bool emulated = *static_cast<const bool*>(profile);
  for (;;) {
    xSemaphoreTake(lock, portMAX_DELAY);
    expireCharging(millis());
    xSemaphoreGive(lock);
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    const uint32_t started = millis();
    Reading reading;
    const bool received = poll(emulated, reading);
    xSemaphoreTake(lock, portMAX_DELAY);
    expireCharging(millis());
    if (received) {
      const auto& phases = reading.load.phase;
      const bool validPhases = isfinite(phases[0]) && isfinite(phases[1]) && isfinite(phases[2]);
      if (!emulated && validPhases)
        CarChargeHistory::recover(reading.timestamp, reading.load, reading.receivedAt, charging);
      reading.carCharging = charging.observe(reading.load, reading.receivedAt, FRESH_MS);
      latest = reading;
      if (!emulated) {
        recordPowerSample(reading);
        const int phase = charging.pendingStop() ? 0 : reading.carCharging.phase;
        if (reading.carCharging.manual || validPhases)
          CarChargeHistory::record(reading.timestamp, reading.carCharging.watts, reading.carCharging.manual,
                                   charging.delaySeconds(), phase, phase ? phases[phase - 1] : NAN);
      }
    } else if (!latest.available) latest.stale = true;
    xSemaphoreGive(lock);
    if (received && !reading.simulated) {
      history.record(reading.timestamp, reading.imported * 1000, reading.exported * 1000, reading.watts, !emulated);
    }
    while (WiFi.status() == WL_CONNECTED && millis() - started < POLL_MS) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
  }
}

}  // namespace P1Meter
