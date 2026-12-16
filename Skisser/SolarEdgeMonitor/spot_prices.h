#pragma once

#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "energy_history.h"

namespace SpotPrices {

struct Snapshot {
  uint32_t start;
  float prices[EnergyHistory::QUARTERS];
  unsigned count;
};

struct Value {
  double cost = 0;
  double income = 0;
  bool hasCost = false;
  bool hasIncome = false;
  bool partial = false;
};

static Snapshot latest = {};
static Snapshot previous = {};
static portMUX_TYPE pricesLock = portMUX_INITIALIZER_UNLOCKED;

inline void snapshot(Snapshot& result) {
  portENTER_CRITICAL(&pricesLock);
  result = latest;
  portEXIT_CRITICAL(&pricesLock);
}

inline bool snapshotForDay(uint32_t start, Snapshot& result) {
  portENTER_CRITICAL(&pricesLock);
  const Snapshot* source = latest.start == start ? &latest : previous.start == start ? &previous : nullptr;
  if (source) result = *source;
  portEXIT_CRITICAL(&pricesLock);
  return source != nullptr;
}

inline Value value(const EnergyHistory::View& energy, const Snapshot& prices) {
  Value result;
  if (energy.simulated || !prices.count || energy.today.start != prices.start) return result;
  for (int i = 0; i < energy.today.count; ++i) {
    const auto& bin = energy.today.bins[i];
    const double price = prices.prices[i];
    if (!isfinite(price)) {
      result.partial |= (bin.seconds && bin.first > 0) || (bin.secondSeconds && bin.second > 0);
      continue;
    }
    if (bin.seconds) {
      result.cost += bin.first * price / 1000;
      result.hasCost = true;
    }
    if (bin.secondSeconds) {
      result.income += bin.second * price / 1000;
      result.hasIncome = true;
    }
  }
  return result;
}

class PriceBody : public Stream {
 public:
  String text;
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* data, size_t count) override {
    constexpr size_t MAX_BYTES = 24 * 1024;
    if (count > MAX_BYTES - text.length()) return 0;
    return text.concat(reinterpret_cast<const char*>(data), count) ? count : 0;
  }
};

inline time_t swedishTimestamp(const cJSON* item) {
  if (!cJSON_IsString(item) || !item->valuestring) return 0;
  tm local = {};
  const char* zone = strptime(item->valuestring, "%Y-%m-%dT%H:%M:%S", &local);
  if (!zone || (strcmp(zone, "+01:00") && strcmp(zone, "+02:00"))) return 0;
  local.tm_isdst = strcmp(zone, "+02:00") == 0;
  return mktime(&local);
}

inline void add(Snapshot& prices, time_t stamp, const cJSON* entry) {
  if (stamp < EnergyHistory::VALID_CLOCK || stamp % EnergyHistory::QUARTER_SECONDS ||
      !cJSON_IsNumber(entry) || !isfinite(entry->valuedouble) || fabs(entry->valuedouble) > 10000) return;
  if (!prices.start) prices.start = EnergyHistory::midnight(stamp);
  if (!prices.start || stamp < prices.start) return;
  const auto index = (stamp - prices.start) / EnergyHistory::QUARTER_SECONDS;
  const auto count = (EnergyHistory::nextMidnight(prices.start) - prices.start) / EnergyHistory::QUARTER_SECONDS;
  if (index >= count || index >= EnergyHistory::QUARTERS) return;
  if (!isfinite(prices.prices[index])) ++prices.count;
  prices.prices[index] = entry->valuedouble;
}

inline void poll(WiFiClientSecure& secure, bool emulated) {
  Snapshot prices = {};
  for (auto& price : prices.prices) price = NAN;
  HTTPClient http;
  WiFiClient local;
  http.setReuse(false);
  http.setConnectTimeout(2000);
  http.setTimeout(emulated ? 20000 : 4500);
  if (emulated) {
    if (!http.begin(local, "http://192.0.2.10:8080/spot-prices")) return;
  } else {
    const time_t now = time(nullptr);
    prices.start = EnergyHistory::midnight(now);
    if (!prices.start) return;
    const auto count = (EnergyHistory::nextMidnight(prices.start) - prices.start) / EnergyHistory::QUARTER_SECONDS;
    portENTER_CRITICAL(&pricesLock);
    const bool complete = latest.start == prices.start && latest.count == count;
    portEXIT_CRITICAL(&pricesLock);
    if (complete) return;
    tm date;
    char path[20];
    if (!localtime_r(&now, &date) || !strftime(path, sizeof(path), "%Y/%m-%d", &date)) return;
    if (!http.begin(secure, String("https://www.elprisetjustnu.se/api/v1/prices/") + path + "_SE3.json")) return;
  }

  PriceBody body;
  const bool received = http.GET() == HTTP_CODE_OK && http.writeToStream(&body) > 0;
  http.end();
  if (!received) return;
  cJSON* root = cJSON_ParseWithOpts(body.text.c_str(), nullptr, true);
  if (!root) return;
  if (emulated) {
    const auto* entries = cJSON_GetObjectItemCaseSensitive(root, "prices");
    if (cJSON_IsObject(entries)) {
      for (const cJSON* entry = entries->child; entry; entry = entry->next) {
        char* end = nullptr;
        const long long millis = strtoll(entry->string, &end, 10);
        if (end != entry->string && !*end && millis > 0 && millis % 1000 == 0 &&
            millis / 1000 < UINT32_MAX - 90000) add(prices, time_t(millis / 1000), entry);
      }
    }
  } else if (cJSON_IsArray(root)) {
    for (const cJSON* entry = root->child; entry; entry = entry->next) {
      const auto start = swedishTimestamp(cJSON_GetObjectItemCaseSensitive(entry, "time_start"));
      const auto end = swedishTimestamp(cJSON_GetObjectItemCaseSensitive(entry, "time_end"));
      if (end - start == EnergyHistory::QUARTER_SECONDS)
        add(prices, start, cJSON_GetObjectItemCaseSensitive(entry, "SEK_per_kWh"));
    }
  }
  cJSON_Delete(root);
  if (!prices.count) return;

  portENTER_CRITICAL(&pricesLock);
  if (latest.start != prices.start) {
    previous = latest;
    latest = prices;
  }
  else {
    for (int i = 0; i < EnergyHistory::QUARTERS; ++i) {
      if (!isfinite(prices.prices[i])) continue;
      if (!isfinite(latest.prices[i])) ++latest.count;
      latest.prices[i] = prices.prices[i];
    }
  }
  portEXIT_CRITICAL(&pricesLock);
}

}  // namespace SpotPrices
