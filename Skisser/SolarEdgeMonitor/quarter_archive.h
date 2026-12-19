#pragma once

#include <FFat.h>
#include <WebServer.h>
#include <stddef.h>
#include <strings.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>
#include "energy_history.h"
#include "spot_prices.h"

namespace QuarterArchive {

constexpr char DIRECTORY[] = "/quarters";
constexpr uint32_t MAGIC = 0x31524151;  // QAR1
constexpr int RETAIN_MONTHS = 13;
constexpr int KEEP_EXPORTED_DAYS = 7;
constexpr int FINISH_SECONDS = 5 * 60;
constexpr int32_t MISSING_PRICE = INT32_MIN;

struct Header { uint32_t magic, start, count; };
struct Row {
  int32_t price;                    // 1/100000 SEK per kWh
  uint32_t wh[5];                   // grid in/out, solar, battery in/out
  uint16_t seconds[5];
  uint16_t flags;                   // bit 0: battery energy estimated from power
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

inline void collect(EnergyHistory::Recorder& recorder, uint32_t start, unsigned count, int channel, bool paired) {
  if (!recorder.copyDay(start, samples)) return;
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

inline void capture(uint32_t start, time_t now, EnergyHistory::Recorder& grid,
                    EnergyHistory::Recorder& solar, EnergyHistory::Recorder& battery) {
  const auto count = min(unsigned((now - start) / EnergyHistory::QUARTER_SECONDS), countForDay(start));
  if (!count || count > EnergyHistory::QUARTERS || FFat.exists(path(start, ".sav"))) return;
  for (unsigned i = 0; i < count; ++i) {
    measured[i] = {};
    measured[i].price = MISSING_PRICE;
  }
  collect(grid, start, count, 0, true);
  collect(solar, start, count, 2, false);
  collect(battery, start, count, 3, true);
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
    for (int channel = 0; channel < 5; ++channel) {
      if (!reading.seconds[channel] || reading.seconds[channel] < saved.seconds[channel]) continue;
      saved.seconds[channel] = reading.seconds[channel];
      saved.wh[channel] = reading.wh[channel];
    }
    if (saved.seconds[3] || saved.seconds[4]) saved.flags |= 1;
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
      const EnergyHistory::Bin bin = {float(row.wh[channel]), float(row.wh[channel + 1]),
          row.seconds[channel], row.seconds[channel + 1]};
      if (bin.seconds > EnergyHistory::QUARTER_SECONDS || bin.secondSeconds > EnergyHistory::QUARTER_SECONDS) continue;
      coverage[source][0] += bin.seconds;
      coverage[source][1] += bin.secondSeconds;
      SpotPrices::addValue(amounts[source], bin, price);
    }
  }
  const unsigned expected = count * EnergyHistory::QUARTER_SECONDS;
  for (unsigned source = 0; source < 2; ++source)
    amounts[source].partial |= min(coverage[source][0], coverage[source][1]) + 60 < expected;
}

inline void attachMoney(EnergyHistory::View& view, bool battery) {
  if (!ready || !view.today.start) return;
  static SpotPrices::Value history[EnergyHistory::OVERVIEW_PAST_DAYS][2];
  static uint32_t day = 0, refreshed = 0;
  if (day != view.today.start || millis() - refreshed >= 60000) {
    day = view.today.start;
    for (int i = 0; i < EnergyHistory::OVERVIEW_PAST_DAYS; ++i) {
      history[i][0] = history[i][1] = {};
      readMoney(cutoff(day, 0, EnergyHistory::OVERVIEW_PAST_DAYS - i), history[i]);
    }
    refreshed = millis();
  }
  for (int i = 0; i < EnergyHistory::OVERVIEW_PAST_DAYS; ++i)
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

inline void poll(EnergyHistory::Recorder& grid, EnergyHistory::Recorder& solar, EnergyHistory::Recorder& battery) {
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
    capture(yesterday, today, grid, solar, battery);
    // Keep yesterday writable until the next counter reading accounts for a gap across midnight.
    const bool waitingForGrid = gridStamp && gridStamp < today;
    unfinishedGridDay = waitingForGrid ? yesterday : 0;
    if (!waitingForGrid && now - today > FINISH_SECONDS) settledToday = today;
  }
  capture(today, now, grid, solar, battery);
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
