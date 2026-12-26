#pragma once

#include <FFat.h>
#include <WebServer.h>
#include <cmath>
#include <stddef.h>
#include <strings.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>
#include "energy_history.h"
#include "spot_prices.h"
#include "battery_meter.h"
#include "battery_gap_corrections.h"

namespace QuarterArchive {

constexpr char DIRECTORY[] = "/quarters";
constexpr char TEMPERATURE_DIRECTORY[] = "/temps";
constexpr uint32_t MAGIC = 0x31524151;  // QAR1
constexpr int RETAIN_MONTHS = 13;
constexpr int KEEP_EXPORTED_DAYS = 7;
constexpr int FINISH_SECONDS = 5 * 60;
constexpr int32_t MISSING_PRICE = INT32_MIN;
constexpr uint16_t BATTERY_POWER = 1, BATTERY_COUNTER = 2, BATTERY_ALLOCATION = 4;

struct Header { uint32_t magic, start, count; };
struct Row {
  int32_t price;                    // 1/100000 SEK per kWh
  uint32_t wh[5];                   // grid in/out, solar, battery in/out
  uint16_t seconds[5];
  uint16_t flags;                   // Battery source and estimated quarter allocation.
  uint32_t checksum;
};
static_assert(sizeof(Header) == 12 && sizeof(Row) == 40, "Unexpected archive layout");

// Archive maintenance and HTTP handlers run on the same task as the web server.
static bool ready = false;
static EnergyHistory::Day samples;
static SpotPrices::Snapshot prices;
static Row measured[EnergyHistory::QUARTERS];
static uint8_t transfer[sizeof(Header) + sizeof(measured)];
static uint32_t unfinishedGridDay = 0;
static SemaphoreHandle_t temperatureLock = nullptr;

inline uint32_t checksum(const Row& row) {
  uint32_t crc = UINT32_MAX;
  const auto* bytes = reinterpret_cast<const uint8_t*>(&row);
  for (size_t i = 0; i < offsetof(Row, checksum); ++i) {
    crc ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
  }
  return ~crc;
}

inline String path(uint32_t start, const char* suffix) {
  // Store the UTC quarter number to keep the name within FAT's 8.3 limit.
  return String(DIRECTORY) + '/' + String(start / EnergyHistory::QUARTER_SECONDS) + suffix;
}

inline bool emptyPartition() {
  const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "ffat");
  if (!partition) return false;
  for (size_t offset = 0; offset < partition->size; offset += sizeof(transfer)) {
    const size_t count = min(sizeof(transfer), static_cast<size_t>(partition->size - offset));
    if (esp_partition_read(partition, offset, transfer, count) != ESP_OK) return false;
    for (size_t i = 0; i < count; ++i) {
      if (transfer[i] != 0xff) return false;
    }
    if ((offset / sizeof(transfer)) % 16 == 15) delay(1);
  }
  return true;
}

inline void begin() {
  // Format on first use only when every byte of the dedicated data partition is erased.
  ready = FFat.begin(emptyPartition()) && (FFat.exists(DIRECTORY) || FFat.mkdir(DIRECTORY));
  if (ready && (FFat.exists(TEMPERATURE_DIRECTORY) || FFat.mkdir(TEMPERATURE_DIRECTORY)))
    temperatureLock = xSemaphoreCreateMutex();
}

inline unsigned countForDay(uint32_t start) {
  return (EnergyHistory::nextMidnight(start) - start) / EnergyHistory::QUARTER_SECONDS;
}

inline bool validHeader(File& file, uint32_t start) {
  Header header = {};
  const auto count = countForDay(start);
  return count >= 92 && count <= EnergyHistory::QUARTERS &&
      file.size() == sizeof(Header) + count * sizeof(Row) &&
      file.read(reinterpret_cast<uint8_t*>(&header), sizeof(header)) == sizeof(header) &&
      header.magic == MAGIC && header.start == start && header.count == count;
}

inline void fillSpotPrices(uint32_t start, SpotPrices::Snapshot& snapshot) {
  if (!start) return;
  const auto count = countForDay(start);
  if (count > EnergyHistory::QUARTERS) return;
  if (!SpotPrices::snapshotForDay(start, snapshot)) {
    snapshot = {};
    snapshot.start = start;
    std::fill_n(snapshot.prices, EnergyHistory::QUARTERS, NAN);
  }
  if (!ready || snapshot.count == count) return;
  File file = FFat.open(path(start, ".qar"));
  if (!file) file = FFat.open(path(start, ".sav"));
  if (!file || !validHeader(file, start)) return;
  for (unsigned i = 0; i < count; ++i) {
    Row row;
    if (file.read(reinterpret_cast<uint8_t*>(&row), sizeof(row)) != sizeof(row)) break;
    if (isfinite(snapshot.prices[i]) || row.price == MISSING_PRICE || row.checksum != checksum(row)) continue;
    snapshot.prices[i] = row.price / 100000.f;
    ++snapshot.count;
    snapshot.stored = true;
  }
}

inline void mergeEnergyRow(EnergyHistory::View& view, bool battery, unsigned index, const Row& row) {
  const unsigned channel = battery ? 3 : 0;
  const EnergyHistory::Bin archived = {float(row.wh[channel]), float(row.wh[channel + 1]),
      row.seconds[channel], row.seconds[channel + 1]};
  if (archived.seconds > EnergyHistory::QUARTER_SECONDS ||
      archived.secondSeconds > EnergyHistory::QUARTER_SECONDS) return;
  auto& bin = view.today.bins[index];
  if (!battery) {
    EnergyHistory::preferCoverage(bin, archived);
    return;
  }
  auto& source = view.batteryQuarterSource[index];
  const bool archivedCounter = (row.flags & BATTERY_COUNTER) &&
      archived.seconds == EnergyHistory::QUARTER_SECONDS && archived.secondSeconds == EnergyHistory::QUARTER_SECONDS;
  if (archivedCounter) {
    const auto recorded = row.flags & BATTERY_ALLOCATION ? BatteryQuarterCounters::Estimated : BatteryQuarterCounters::Counter;
    if (!source || (BatteryQuarterCounters::isEstimated(source) && recorded == BatteryQuarterCounters::Counter)) {
      bin = archived;
      source = recorded;
    }
  } else if (!source) {
    EnergyHistory::preferCoverage(bin, archived);
  }
}

inline void fillEnergyDay(EnergyHistory::View& view, bool battery) {
  const auto start = view.today.start;
  const auto count = view.today.count;
  if (!start || !count || count > EnergyHistory::QUARTERS) return;
  if (ready && count == countForDay(start)) {
    File file = FFat.open(path(start, ".qar"));
    if (!file) file = FFat.open(path(start, ".sav"));
    if (file && validHeader(file, start)) {
      for (unsigned i = 0; i < count; ++i) {
        Row row;
        if (file.read(reinterpret_cast<uint8_t*>(&row), sizeof(row)) != sizeof(row)) break;
        if (row.checksum == checksum(row)) mergeEnergyRow(view, battery, i, row);
      }
    }
  }
  view.days[EnergyHistory::DAYS - 1] = EnergyHistory::total(view.today);
  if (!battery) return;
  for (unsigned i = 0; i < count; ++i) {
    if (!view.batteryQuarterSource[i] &&
        BatteryGapCorrections::completeDischarge(start, i, view.today.bins[i]))
      view.batteryQuarterSource[i] = BatteryQuarterCounters::Backfilled;
  }
}

inline void fillSolarDay(uint32_t start, EnergyHistory::Day& day) {
  if (!start) return;
  const auto count = countForDay(start);
  if (count > EnergyHistory::QUARTERS) return;
  day.start = start;
  day.count = count;
  if (!ready) return;
  File file = FFat.open(path(start, ".qar"));
  if (!file) file = FFat.open(path(start, ".sav"));
  if (!file || !validHeader(file, start)) return;
  for (unsigned i = 0; i < count; ++i) {
    Row row;
    if (file.read(reinterpret_cast<uint8_t*>(&row), sizeof(row)) != sizeof(row)) break;
    if (row.seconds[2] <= day.bins[i].seconds || row.seconds[2] > EnergyHistory::QUARTER_SECONDS ||
        checksum(row) != row.checksum) continue;
    day.bins[i].first = row.wh[2];
    day.bins[i].seconds = row.seconds[2];
  }
}

inline bool createDay(uint32_t start) {
  const String temporary = path(start, ".tmp");
  File file = FFat.open(temporary, FILE_WRITE);
  if (!file) return false;
  const Header header = {MAGIC, start, countForDay(start)};
  Row empty = {};
  empty.price = MISSING_PRICE;
  empty.checksum = checksum(empty);
  bool ok = file.write(reinterpret_cast<const uint8_t*>(&header), sizeof(header)) == sizeof(header);
  for (unsigned i = 0; ok && i < header.count; ++i)
    ok = file.write(reinterpret_cast<const uint8_t*>(&empty), sizeof(empty)) == sizeof(empty);
  file.close();
  if (ok && FFat.rename(temporary, path(start, ".qar"))) return true;
  FFat.remove(temporary);
  return false;
}

inline void collectSamples(unsigned count, int channel, bool paired) {
  for (unsigned i = 0; i < min(count, unsigned(samples.count)); ++i) {
    const auto& sample = samples.bins[i];
    auto& row = measured[i];
    if (sample.seconds && isfinite(sample.first) && sample.first >= 0 && sample.first <= 1e9) {
      row.seconds[channel] = min(sample.seconds, uint32_t(EnergyHistory::QUARTER_SECONDS));
      row.wh[channel] = lround(sample.first);
    }
    if (paired && sample.secondSeconds && isfinite(sample.second) && sample.second >= 0 && sample.second <= 1e9) {
      row.seconds[channel + 1] = min(sample.secondSeconds, uint32_t(EnergyHistory::QUARTER_SECONDS));
      row.wh[channel + 1] = lround(sample.second);
    }
  }
}

inline void collect(EnergyHistory::Recorder& recorder, uint32_t start, unsigned count, int channel, bool paired) {
  if (recorder.copyDay(start, samples)) collectSamples(count, channel, paired);
}

inline void capture(uint32_t start, time_t now, EnergyHistory::Recorder& grid,
                    EnergyHistory::Recorder& solar) {
  const auto count = min(unsigned((now - start) / EnergyHistory::QUARTER_SECONDS), countForDay(start));
  if (!count || count > EnergyHistory::QUARTERS || FFat.exists(path(start, ".sav"))) return;
  for (unsigned i = 0; i < count; ++i) {
    measured[i] = {};
    measured[i].price = MISSING_PRICE;
  }
  collect(grid, start, count, 0, true);
  collect(solar, start, count, 2, false);
  uint8_t batterySources[EnergyHistory::QUARTERS];
  if (BatteryMeter::copyQuarterDay(start, samples, batterySources)) {
    collectSamples(count, 3, true);
    for (unsigned i = 0; i < count; ++i) {
      if (!measured[i].seconds[3] && !measured[i].seconds[4]) continue;
      measured[i].flags = batterySources[i] ? BATTERY_COUNTER : BATTERY_POWER;
      if (batterySources[i] == BatteryQuarterCounters::Estimated) measured[i].flags |= BATTERY_ALLOCATION;
    }
  }
  const bool hasPrices = SpotPrices::snapshotForDay(start, prices);
  const String filename = path(start, ".qar");
  File file;
  if (FFat.exists(filename)) file = FFat.open(filename, "r+");
  for (unsigned i = 0; i < count; ++i) {
    const auto& reading = measured[i];
    const bool priced = hasPrices && isfinite(prices.prices[i]);
    bool observed = false;
    for (auto seconds : reading.seconds) observed |= seconds != 0;
    if (!priced && !observed) continue;
    if (!file) {
      if (FFat.exists(filename) || !createDay(start)) return;
      file = FFat.open(filename, "r+");
    }
    if (!file) return;
    if (file.position() == 0 && !validHeader(file, start)) return;

    const size_t offset = sizeof(Header) + i * sizeof(Row);
    Row saved = {};
    if (!file.seek(offset) || file.read(reinterpret_cast<uint8_t*>(&saved), sizeof(saved)) != sizeof(saved)) return;
    const uint32_t original = saved.checksum;
    if (checksum(saved) != original) {
      saved = {};
      saved.price = MISSING_PRICE;
    }
    if (priced) saved.price = lround(prices.prices[i] * 100000.0);
    for (int channel = 0; channel < 3; ++channel) {
      if (!reading.seconds[channel] || reading.seconds[channel] < saved.seconds[channel]) continue;
      saved.seconds[channel] = reading.seconds[channel];
      saved.wh[channel] = reading.wh[channel];
    }
    const bool savedPrecise = (saved.flags & BATTERY_COUNTER) && !(saved.flags & BATTERY_ALLOCATION);
    if ((reading.flags & BATTERY_COUNTER) && (!savedPrecise || !(reading.flags & BATTERY_ALLOCATION))) {
      for (int channel = 3; channel < 5; ++channel) {
        saved.seconds[channel] = reading.seconds[channel];
        saved.wh[channel] = reading.wh[channel];
      }
      saved.flags = (saved.flags & ~(BATTERY_POWER | BATTERY_COUNTER | BATTERY_ALLOCATION)) | reading.flags;
    } else if (!(saved.flags & BATTERY_COUNTER)) {
      for (int channel = 3; channel < 5; ++channel) {
        if (!reading.seconds[channel] || reading.seconds[channel] < saved.seconds[channel]) continue;
        saved.seconds[channel] = reading.seconds[channel];
        saved.wh[channel] = reading.wh[channel];
      }
      if (saved.seconds[3] || saved.seconds[4]) saved.flags |= BATTERY_POWER;
    }
    saved.checksum = checksum(saved);
    if (saved.checksum != original &&
        (!file.seek(offset) || file.write(reinterpret_cast<const uint8_t*>(&saved), sizeof(saved)) != sizeof(saved))) return;
  }
}

inline uint32_t cutoff(uint32_t today, int months, int days) {
  const time_t stamp = today;
  tm local;
  localtime_r(&stamp, &local);
  if (months) {
    local.tm_mday = 1;
    local.tm_mon -= months;
  }
  local.tm_mday -= days;
  local.tm_isdst = -1;
  return mktime(&local);
}

// UTC slots keep both readings during the repeated hour on the autumn clock change.
inline String temperaturePath(time_t stamp, size_t& offset) {
  tm utc;
  char name[16];
  if (!gmtime_r(&stamp, &utc) || !strftime(name, sizeof(name), "/t%Y%m.bin", &utc)) return "";
  offset = (24 * (utc.tm_mday - 1) + utc.tm_hour) * sizeof(uint16_t);
  return String(TEMPERATURE_DIRECTORY) + name;
}

inline bool writeTemperature(File& file, size_t& size, size_t offset, uint16_t value) {
  if (offset + sizeof(value) <= size) {
    uint16_t existing = 0;
    if (!file.seek(offset) || file.read(reinterpret_cast<uint8_t*>(&existing), sizeof(existing)) != sizeof(existing)) return false;
    if (existing) return true;
  } else {
    if (!file.seek(size)) return false;
    const uint8_t zeros[64] = {};
    for (size_t blank = size; blank < offset;) {
      const auto bytes = min(sizeof(zeros), offset - blank);
      if (file.write(zeros, bytes) != bytes) return false;
      blank += bytes;
    }
  }
  if (!file.seek(offset) || file.write(reinterpret_cast<const uint8_t*>(&value), sizeof(value)) != sizeof(value)) return false;
  size = max(size, offset + sizeof(value));
  return true;
}

inline void archiveTemperatures(const cJSON* hourly, time_t now) {
  if (!temperatureLock || now < EnergyHistory::VALID_CLOCK) return;
  const auto* stamp = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(hourly, "time"), 0);
  const auto* temperature = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(hourly, "temperature_2m"), 0);
  File file;
  String currentPath;
  size_t size = 0;
  xSemaphoreTake(temperatureLock, portMAX_DELAY);
  for (; stamp && temperature; stamp = stamp->next, temperature = temperature->next) {
    const double date = stamp->valuedouble, value = temperature->valuedouble;
    if (!cJSON_IsNumber(stamp) || date < EnergyHistory::VALID_CLOCK || date > now ||
        !std::isfinite(date) || fmod(date, 3600) != 0 ||
        !cJSON_IsNumber(temperature) || !std::isfinite(value) || value < -100 || value > 100) continue;
    size_t offset;
    const auto path = temperaturePath(time_t(date), offset);
    if (path.isEmpty()) continue;
    if (path != currentPath) {
      file.close();
      currentPath = path;
      file = FFat.open(path, FFat.exists(path) ? "r+" : "w+");
      size = file ? file.size() : 0;
    }
    // Store hundredths of a degree. Zero represents a slot without a value.
    if (file && !writeTemperature(file, size, offset, uint16_t(lround(value * 100) + 10001))) break;
  }
  file.close();
  xSemaphoreGive(temperatureLock);
}

struct TemperatureAverage { double degrees = NAN; unsigned hours = 0, expected = 0; };

inline TemperatureAverage temperatureAverage(uint32_t start, time_t now) {
  TemperatureAverage result;
  if (!temperatureLock || !start || now < start) return result;
  const auto end = min(now, time_t(EnergyHistory::nextMidnight(start)) - 1);
  int32_t total = 0;
  File file;
  String currentPath;
  xSemaphoreTake(temperatureLock, portMAX_DELAY);
  for (time_t stamp = start; stamp <= end; stamp += 3600) {
    ++result.expected;
    size_t offset;
    const auto path = temperaturePath(stamp, offset);
    if (path.isEmpty()) continue;
    if (path != currentPath) {
      file.close();
      currentPath = path;
      if (FFat.exists(path)) file = FFat.open(path);
    }
    uint16_t value = 0;
    if (file && offset + sizeof(value) <= file.size() && file.seek(offset) &&
        file.read(reinterpret_cast<uint8_t*>(&value), sizeof(value)) == sizeof(value) && value && value <= 20001) {
      total += int(value) - 10001;
      ++result.hours;
    }
  }
  file.close();
  xSemaphoreGive(temperatureLock);
  if (result.hours) result.degrees = total / (100.0 * result.hours);
  return result;
}

inline String temperatureText(double celsius) {
  String label(celsius, 1);
  label.replace('.', ',');
  return label;
}

inline void readMoney(uint32_t start, SpotPrices::Value (&amounts)[2]) {
  String filename = path(start, ".qar");
  if (!FFat.exists(filename)) filename = path(start, ".sav");
  if (!FFat.exists(filename)) return;
  File file = FFat.open(filename);
  if (!file || !validHeader(file, start)) return;
  const auto count = countForDay(start);
  uint32_t coverage[2][2] = {};
  for (unsigned i = 0; i < count; ++i) {
    Row row;
    if (file.read(reinterpret_cast<uint8_t*>(&row), sizeof(row)) != sizeof(row)) break;
    if (checksum(row) != row.checksum) continue;
    const double price = row.price == MISSING_PRICE ? NAN : row.price / 100000.0;
    for (unsigned source = 0; source < 2; ++source) {
      const unsigned channel = source ? 3 : 0;
      EnergyHistory::Bin bin = {float(row.wh[channel]), float(row.wh[channel + 1]),
          row.seconds[channel], row.seconds[channel + 1]};
      if (bin.seconds > EnergyHistory::QUARTER_SECONDS || bin.secondSeconds > EnergyHistory::QUARTER_SECONDS) continue;
      const bool backfilled = source && !(row.flags & BATTERY_COUNTER) &&
          BatteryGapCorrections::completeDischarge(start, i, bin);
      coverage[source][0] += bin.seconds;
      coverage[source][1] += bin.secondSeconds;
      SpotPrices::addValue(amounts[source], bin, price);
      if (source && (backfilled || (row.flags & BATTERY_ALLOCATION)) && isfinite(price) &&
          (bin.first > 0 || bin.second > 0))
        amounts[source].estimated = true;
    }
  }
  const unsigned expected = count * EnergyHistory::QUARTER_SECONDS;
  for (unsigned source = 0; source < 2; ++source)
    amounts[source].partial |= min(coverage[source][0], coverage[source][1]) + 60 < expected;
}

inline void exportTemperatures(WebServer& server) {
  const auto now = time(nullptr);
  if (!temperatureLock || !EnergyHistory::midnight(now)) {
    server.send(503, "text/plain; charset=utf-8", "Temperaturarkivet är inte tillgängligt.");
    return;
  }
  String month = server.arg("month");
  tm local = {};
  localtime_r(&now, &local);
  if (month.isEmpty()) {
    char name[8];
    strftime(name, sizeof(name), "%Y-%m", &local);
    month = name;
  }
  tm first = {};
  first.tm_mday = 1;
  first.tm_isdst = -1;
  const char* end = strptime(month.c_str(), "%Y-%m", &first);
  if (!end || *end || month.length() != 7 || first.tm_year < 120 || first.tm_year > local.tm_year) {
    server.send(400, "text/plain; charset=utf-8", "Ange en månad som ÅÅÅÅ-MM.");
    return;
  }
  const int expectedMonth = first.tm_mon;
  auto day = mktime(&first);
  char canonical[8];
  if (day > now || !strftime(canonical, sizeof(canonical), "%Y-%m", &first) || month != canonical) {
    server.send(400, "text/plain; charset=utf-8", "Ange en månad som ÅÅÅÅ-MM.");
    return;
  }
  String csv = "\xef\xbb\xbf" "Datum;Medeltemperatur (°C);Temperaturtimmar;Förväntade timmar;Elnätskostnad exkl. moms och avgifter (kr);Delbelopp elnätskostnad\r\n";
  for (; day <= now && first.tm_mon == expectedMonth; day = EnergyHistory::nextMidnight(day)) {
    localtime_r(&day, &first);
    if (first.tm_mon != expectedMonth) break;
    const auto temperature = temperatureAverage(day, now);
    if (!temperature.hours) continue;
    SpotPrices::Value money[2];
    readMoney(day, money);
    char date[11];
    strftime(date, sizeof(date), "%Y-%m-%d", &first);
    csv += date; csv += ';'; csv += temperatureText(temperature.degrees);
    csv += ';'; csv += temperature.hours;
    csv += ';'; csv += temperature.expected; csv += ';';
    if (money[0].hasCost) {
      String cost(money[0].cost, 2);
      cost.replace('.', ',');
      csv += cost; csv += ';'; csv += money[0].partial ? "ja" : "nej";
    } else csv += ';';
    csv += "\r\n";
  }
  server.sendHeader("Content-Disposition", "attachment; filename=temperatur-och-elkostnad-" + month + ".csv");
  server.send(200, "text/csv; charset=utf-8", csv);
}

inline void attachMoney(EnergyHistory::View& view, bool battery) {
  if (!ready || !view.today.start) return;
  static SpotPrices::Value history[EnergyHistory::DAYS - 1][2];
  static uint32_t day = 0, refreshed = 0;
  if (day != view.today.start || millis() - refreshed >= 60000) {
    day = view.today.start;
    for (int i = 0; i < EnergyHistory::DAYS - 1; ++i) {
      history[i][0] = history[i][1] = {};
      readMoney(cutoff(day, 0, EnergyHistory::DAYS - 1 - i), history[i]);
    }
    refreshed = millis();
  }
  for (int i = 0; i < EnergyHistory::DAYS - 1; ++i)
    view.pastMoney[i] = history[i][battery];
}

inline uint32_t fileDay(const char* name, bool& saved) {
  if (!name) return 0;
  const char* slash = strrchr(name, '/');
  if (slash) name = slash + 1;
  char* end = nullptr;
  const auto quarter = strtoul(name, &end, 10);
  saved = strcasecmp(end, ".sav") == 0;
  if ((!saved && strcasecmp(end, ".qar")) || !quarter || quarter > UINT32_MAX / EnergyHistory::QUARTER_SECONDS) return 0;
  const uint32_t stamp = quarter * EnergyHistory::QUARTER_SECONDS;
  if (EnergyHistory::midnight(stamp) != stamp) return 0;
  return stamp;
}

inline void prune(uint32_t today) {
  const auto expiry = cutoff(today, RETAIN_MONTHS - 1, 0);
  const auto recent = cutoff(today, 0, KEEP_EXPORTED_DAYS);
  File dir = FFat.open(DIRECTORY);
  while (File file = dir.openNextFile()) {
    bool saved;
    const auto start = fileDay(file.name(), saved);
    file.close();
    if (start && (start < expiry || (saved && start < recent))) FFat.remove(path(start, saved ? ".sav" : ".qar"));
  }
}

inline void poll(EnergyHistory::Recorder& grid, EnergyHistory::Recorder& solar) {
  static uint32_t lastRun = 0, lastPrune = 0, settledToday = 0;
  if (!ready || (lastRun && millis() - lastRun < 30000)) return;
  const time_t now = time(nullptr);
  const uint32_t today = EnergyHistory::midnight(now);
  if (!today) return;
  lastRun = millis();
  if (lastPrune != today) {
    prune(today);
    lastPrune = today;
  }
  if (settledToday != today) {
    const time_t gridStamp = grid.lastSample();
    const uint32_t yesterday = cutoff(today, 0, 1);
    capture(yesterday, today, grid, solar);
    // Keep yesterday writable until the next counter reading accounts for a gap across midnight.
    const bool waitingForGrid = gridStamp && gridStamp < today;
    unfinishedGridDay = waitingForGrid ? yesterday : 0;
    if (!waitingForGrid && now - today > FINISH_SECONDS) settledToday = today;
  }
  capture(today, now, grid, solar);
}

inline bool exportable(uint32_t start) {
  return start && start != unfinishedGridDay &&
      EnergyHistory::nextMidnight(start) + FINISH_SECONDS + 30 <= time(nullptr);
}

inline String digest(File& file) {
  const auto size = file.size();
  if (!size || size > sizeof(transfer) || !file.seek(0) || file.read(transfer, size) != size) return "";
  uint8_t hash[32];
#if MBEDTLS_VERSION_MAJOR >= 3
  if (mbedtls_sha256(transfer, size, hash, 0) != 0) return "";
#else
  if (mbedtls_sha256_ret(transfer, size, hash, 0) != 0) return "";
#endif
  char text[65];
  for (unsigned i = 0; i < sizeof(hash); ++i) snprintf(text + i * 2, 3, "%02x", unsigned(hash[i]));
  return text;
}

inline void routes(WebServer& server) {
  server.on("/api/temperature-history.csv", HTTP_GET, [&server] { exportTemperatures(server); });
  server.on("/api/quarter-archive", HTTP_GET, [&server]() {
    if (!ready) {
      server.send(503, "text/plain", "Kvartsarkivets flashminne är inte tillgängligt.");
      return;
    }
    char device[17];
    snprintf(device, sizeof(device), "%012llx", static_cast<unsigned long long>(ESP.getEfuseMac()));
    String body = String("{\"device\":\"") + device + "\",\"pending\":[";
    bool first = true;
    File dir = FFat.open(DIRECTORY);
    while (File file = dir.openNextFile()) {
      bool saved;
      const auto start = fileDay(file.name(), saved);
      if (saved || !exportable(start)) continue;
      if (!first) body += ',';
      body += String(start);
      first = false;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", body + "]}");
  });

  server.on("/api/quarter-archive/day", HTTP_GET, [&server]() {
    const uint32_t start = server.arg("start").toInt();
    if (!ready || EnergyHistory::midnight(start) != start || !exportable(start)) {
      server.send(404, "text/plain", "Dygnet är inte tillgängligt för export.");
      return;
    }
    File file = FFat.open(path(start, ".qar"));
    if (!file) file = FFat.open(path(start, ".sav"));
    if (!file || !validHeader(file, start)) {
      server.send(404, "text/plain", "Dygnet saknas eller har ogiltigt filformat.");
      return;
    }
    const String hash = digest(file);
    if (hash.isEmpty() || !file.seek(0)) {
      server.send(500, "text/plain", "Kunde inte kontrollera dygnsfilen.");
      return;
    }
    server.sendHeader("X-Archive-SHA256", hash);
    server.sendHeader("Cache-Control", "no-store");
    server.streamFile(file, "application/octet-stream");
  });

  server.on("/api/quarter-archive/ack", HTTP_POST, [&server]() {
    const uint32_t start = server.arg("start").toInt();
    if (!ready || server.header("X-Quarter-Archive") != "stored" ||
        EnergyHistory::midnight(start) != start || !exportable(start)) {
      server.send(400, "text/plain", "Exportkvittot är ogiltigt.");
      return;
    }
    const String pending = path(start, ".qar");
    const String saved = path(start, ".sav");
    const bool acknowledged = FFat.exists(saved);
    File file = FFat.open(acknowledged ? saved : pending);
    const String hash = file && validHeader(file, start) ? digest(file) : String();
    file.close();
    if (hash.isEmpty() || hash != server.arg("sha256")) {
      server.send(409, "text/plain", "Kontrollsumman stämmer inte med dygnsfilen.");
      return;
    }
    const auto today = EnergyHistory::midnight(time(nullptr));
    const bool ok = start < cutoff(today, 0, KEEP_EXPORTED_DAYS) ?
        FFat.remove(acknowledged ? saved : pending) : acknowledged || FFat.rename(pending, saved);
    server.send(ok ? 204 : 500, "text/plain", ok ? "" : "Kunde inte spara exportkvittot.");
  });
}

}  // namespace QuarterArchive
