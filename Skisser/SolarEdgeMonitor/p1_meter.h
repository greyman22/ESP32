#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <cJSON.h>
#include <freertos/semphr.h>
#include <math.h>
#include "car_charging.h"
#include "energy_history.h"

namespace P1Meter {

constexpr uint32_t POLL_MS = 15000;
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
  reading.load.grid = watts;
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

inline Reading snapshot() {
  if (!lock) return {};
  xSemaphoreTake(lock, portMAX_DELAY);
  Reading result = latest;
  xSemaphoreGive(lock);
  if (result.available && millis() - result.receivedAt >= 3 * POLL_MS) result.stale = true;
  return result;
}

inline void task(void* profile) {
  const bool emulated = *static_cast<const bool*>(profile);
  CarCharging::Detector charging;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    const uint32_t started = millis();
    Reading reading;
    const bool received = poll(emulated, reading);
    if (received) reading.carCharging = charging.observe(reading.load, reading.receivedAt, 3 * POLL_MS);
    if (received && !reading.simulated) {
      history.record(reading.timestamp, reading.imported * 1000, reading.exported * 1000, reading.watts, !emulated);
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    if (received) latest = reading;
    else latest.stale = true;
    xSemaphoreGive(lock);
    while (WiFi.status() == WL_CONNECTED && millis() - started < POLL_MS) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
  }
}

}  // namespace P1Meter
