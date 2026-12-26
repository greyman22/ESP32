#pragma once

#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "energy_history.h"
#include "battery_quarter_counters.h"

namespace ForecastData {

constexpr uint32_t FRESH_SECONDS = 3600;
constexpr uint32_t MAX_WEATHER_AGE = 86400;
enum State { Missing, Fresh, Stored };

constexpr bool recent(uint32_t received, time_t now, uint32_t seconds) {
  return received && now >= received && now - received < seconds;
}

inline const char* dateKey(uint32_t day) {
  return EnergyHistory::dayNumber(day) % 2 ? "odd" : "even";
}

template <typename T>
bool load(const char* space, uint32_t day, T& result) {
  Preferences settings;
  if (!settings.begin(space, true)) return false;
  T saved = {};
  const auto* key = dateKey(day);
  const bool valid = settings.getBytesLength(key) == sizeof(saved) &&
      settings.getBytes(key, &saved, sizeof(saved)) == sizeof(saved) && saved.start == day;
  settings.end();
  if (valid) result = saved;
  return valid;
}

template <typename T>
void save(const char* space, const T& result) {
  Preferences settings;
  if (!settings.begin(space)) return;
  settings.putBytes(dateKey(result.start), &result, sizeof(result));
  settings.end();
}

}  // namespace ForecastData

namespace SpotPrices {

struct Snapshot {
  uint32_t start;
  float prices[EnergyHistory::QUARTERS];
  unsigned count;
  uint32_t receivedAt = 0;
  bool stored = false;
};

using Value = EnergyHistory::Money;
constexpr char STORAGE_NAMESPACE[] = "forecast-price";
static_assert(sizeof(STORAGE_NAMESPACE) <= 16, "Price cache namespace must fit in NVS");

static Snapshot latest = {};
static Snapshot previous = {};
static Snapshot nextDay = {};
static uint32_t bridgeTime = 0, bridgeTimeAt = 0;
static portMUX_TYPE pricesLock = portMUX_INITIALIZER_UNLOCKED;

inline bool snapshotForDay(uint32_t start, Snapshot& result) {
  portENTER_CRITICAL(&pricesLock);
  const Snapshot* source = !start ? nullptr : latest.start == start ? &latest :
      previous.start == start ? &previous : nextDay.start == start ? &nextDay : nullptr;
  if (source) result = *source;
  portEXIT_CRITICAL(&pricesLock);
  return source != nullptr;
}

inline time_t displayTime() {
  const auto now = time(nullptr);
  if (now >= EnergyHistory::VALID_CLOCK) return now;
  portENTER_CRITICAL(&pricesLock);
  const auto result = bridgeTime ? bridgeTime + (millis() - bridgeTimeAt) / 1000 : 0;
  portEXIT_CRITICAL(&pricesLock);
  return result;
}

inline void snapshot(Snapshot& result) {
  if (!snapshotForDay(EnergyHistory::midnight(displayTime()), result)) {
    portENTER_CRITICAL(&pricesLock);
    result = latest;
    portEXIT_CRITICAL(&pricesLock);
  }
}

inline ForecastData::State state(const Snapshot& prices, time_t now) {
  if (!prices.count) return ForecastData::Missing;
  return prices.stored || !ForecastData::recent(prices.receivedAt, now, ForecastData::FRESH_SECONDS)
      ? ForecastData::Stored : ForecastData::Fresh;
}

inline float priceAt(const Snapshot& prices, time_t stamp) {
  if (!prices.start || !prices.count || stamp < prices.start) return NAN;
  const auto index = (stamp - prices.start) / EnergyHistory::QUARTER_SECONDS;
  return index < EnergyHistory::QUARTERS ? prices.prices[index] : NAN;
}

inline void addValue(Value& result, const EnergyHistory::Bin& bin, double price) {
  if (!isfinite(price)) {
    result.partial |= (bin.seconds && bin.first > 0) || (bin.secondSeconds && bin.second > 0);
    return;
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

inline Value value(const EnergyHistory::View& energy, const Snapshot& prices) {
  Value result;
  if (energy.simulated || !prices.count || energy.today.start != prices.start) return result;
  for (int i = 0; i < energy.today.count; ++i) {
    const auto& bin = energy.today.bins[i];
    addValue(result, bin, prices.prices[i]);
    result.estimated |= BatteryQuarterCounters::isEstimated(energy.batteryQuarterSource[i]) &&
        isfinite(prices.prices[i]) && (bin.first > 0 || bin.second > 0);
  }
  return result;
}

inline Value batteryValue(const EnergyHistory::View& energy, const Snapshot& prices, time_t now) {
  auto amount = value(energy, prices);
  if (!energy.today.start || now < energy.today.start || (!amount.hasCost && !amount.hasIncome)) return amount;
  const auto elapsed = min(uint32_t(now - energy.today.start),
                           uint32_t(EnergyHistory::nextMidnight(energy.today.start) - energy.today.start));
  const auto sampled = EnergyHistory::total(energy.today);
  amount.partial |= sampled.seconds + 60 < elapsed || sampled.secondSeconds + 60 < elapsed;
  return amount;
}

inline double averageChargePrice(const EnergyHistory::View& energy, const Snapshot& prices, const Value& amount) {
  if (!amount.hasCost || energy.simulated || energy.today.start != prices.start) return NAN;
  double wh = 0;
  for (int i = 0; i < energy.today.count; ++i) {
    const auto& bin = energy.today.bins[i];
    if (bin.seconds && isfinite(prices.prices[i])) wh += bin.first;
  }
  return wh > 0 ? amount.cost * 1000 / wh : NAN;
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

inline bool download(WiFiClientSecure& secure, bool emulated, uint32_t day, bool forTomorrow, Snapshot& prices) {
  prices = {};
  prices.start = day;
  for (auto& price : prices.prices) price = NAN;
  HTTPClient http;
  WiFiClient local;
  http.setReuse(false);
  http.setConnectTimeout(2000);
  http.setTimeout(emulated ? 20000 : 4500);
  if (emulated) {
    if (!http.begin(local, forTomorrow ? "http://192.0.2.10:8080/spot-prices-tomorrow" :
                                       "http://192.0.2.10:8080/spot-prices")) return false;
  } else {
    const time_t stamp = day;
    tm date;
    char path[20];
    if (!day || !localtime_r(&stamp, &date) || !strftime(path, sizeof(path), "%Y/%m-%d", &date)) return false;
    if (!http.begin(secure, String("https://www.elprisetjustnu.se/api/v1/prices/") + path + "_SE3.json")) return false;
  }

  PriceBody body;
  const bool received = http.GET() == HTTP_CODE_OK && http.writeToStream(&body) > 0;
  http.end();
  if (!received) return false;
  cJSON* root = cJSON_ParseWithOpts(body.text.c_str(), nullptr, true);
  if (!root) return false;
  if (emulated) {
    const auto* clock = cJSON_GetObjectItemCaseSensitive(root, "now");
    if (cJSON_IsNumber(clock) && clock->valuedouble >= EnergyHistory::VALID_CLOCK &&
        clock->valuedouble < UINT32_MAX - 90000) {
      portENTER_CRITICAL(&pricesLock);
      bridgeTime = uint32_t(clock->valuedouble);
      bridgeTimeAt = millis();
      portEXIT_CRITICAL(&pricesLock);
    }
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
  prices.receivedAt = displayTime();
  return prices.count != 0;
}

inline void publish(const Snapshot& prices, bool forTomorrow) {
  portENTER_CRITICAL(&pricesLock);
  if (forTomorrow) {
    if (nextDay.start < prices.start ||
        (nextDay.start == prices.start && nextDay.receivedAt <= prices.receivedAt)) nextDay = prices;
  } else if (latest.start < prices.start ||
             (latest.start == prices.start && latest.receivedAt <= prices.receivedAt)) {
    if (latest.start != prices.start && latest.start) previous = latest;
    latest = prices;
  }
  portEXIT_CRITICAL(&pricesLock);
}

inline void poll(WiFiClientSecure& secure, bool emulated, Snapshot* requested = nullptr) {
  const auto now = displayTime();
  const auto today = EnergyHistory::midnight(now);
  const auto day = requested ? requested->start : today;
  if (!emulated && !day) return;
  const bool forTomorrow = requested && day > today;
  const auto expected = day ? (EnergyHistory::nextMidnight(day) - day) / EnergyHistory::QUARTER_SECONDS : 0;
  Snapshot previousPrices = {};
  if (!snapshotForDay(day, previousPrices) && !emulated && day &&
      ForecastData::load(STORAGE_NAMESPACE, day, previousPrices)) {
    previousPrices.stored = true;
    if (previousPrices.count == expected && previousPrices.receivedAt <= now)
      publish(previousPrices, forTomorrow);
    else previousPrices = {};
  }
  if (previousPrices.count && previousPrices.count == expected && state(previousPrices, now) == ForecastData::Fresh) {
    if (requested) *requested = previousPrices;
    else publish(previousPrices, false);
    return;
  }
  Snapshot prices;
  if (WiFi.status() != WL_CONNECTED || !download(secure, emulated, day, forTomorrow, prices)) {
    prices = previousPrices;
    prices.stored = true;
  } else if (prices.count < expected && previousPrices.count) {
    for (unsigned i = 0; i < expected && i < EnergyHistory::QUARTERS; ++i) {
      if (!isfinite(prices.prices[i]) && isfinite(previousPrices.prices[i])) {
        prices.prices[i] = previousPrices.prices[i];
        ++prices.count;
        prices.stored = true;
      }
    }
    if (prices.stored) prices.receivedAt = previousPrices.receivedAt;
  }
  if (!prices.count) return;
  if (!emulated && prices.count == expected && !prices.stored) ForecastData::save(STORAGE_NAMESPACE, prices);
  publish(prices, forTomorrow);
  if (requested) *requested = prices;
}

inline void pollTomorrow(WiFiClientSecure& secure, bool emulated) {
  const auto today = EnergyHistory::midnight(displayTime());
  if (!today) return;
  const auto day = EnergyHistory::nextMidnight(today);
  static uint32_t attemptedDay = 0, lastAttempt = 0;
  if (attemptedDay == day && millis() - lastAttempt < 300000) return;
  Snapshot prices = {};
  attemptedDay = day;
  lastAttempt = millis();
  prices = {};
  prices.start = day;
  poll(secure, emulated, &prices);
}

}  // namespace SpotPrices
