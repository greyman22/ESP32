#pragma once

#include "quarter_archive.h"
#include "battery_meter.h"

namespace TaxLedger {

constexpr char DIRECTORY[] = "/tax";
constexpr char LEVEL_FILE[] = "/taxlevels.bin";
constexpr uint32_t MAGIC = 0x31584154; // TAX1
constexpr uint16_t MISSING = UINT16_MAX;
constexpr unsigned LEVEL_SLOTS = 256;
constexpr int QUARTER = EnergyHistory::QUARTER_SECONDS;

struct Level { uint32_t boundary, stamp, wh; };
struct Entry {
  uint16_t wh[5], seconds[5];
  uint16_t before, after, added, exported, balance, loss, flags;
  int8_t beforeOffset, afterOffset;
};
struct DayHeader {
  uint32_t magic, start, count, exported, endBalance, missing;
};
static_assert(sizeof(Entry) == 36 && sizeof(DayHeader) == 24, "Unexpected tax file layout");

static bool ready = false, writeError = false;
static uint32_t nextDay = 0, balance = 0;
static Entry entries[EnergyHistory::QUARTERS];

inline String path(uint32_t day, const char* extension = ".tax") {
  return String(DIRECTORY) + '/' + String(day / QUARTER) + extension;
}

inline bool header(File& file, DayHeader& day) {
  return file && file.read(reinterpret_cast<uint8_t*>(&day), sizeof(day)) == sizeof(day) &&
      day.magic == MAGIC && day.start >= EnergyHistory::VALID_CLOCK && day.count >= 92 &&
      day.count <= EnergyHistory::QUARTERS && file.size() == sizeof(day) + day.count * sizeof(Entry);
}

inline void begin() {
  if (!QuarterArchive::ready) return;
  ready = FFat.exists(DIRECTORY) || FFat.mkdir(DIRECTORY);
  if (!ready) return;
  uint32_t latest = 0;
  File dir = FFat.open(DIRECTORY);
  while (File file = dir.openNextFile()) {
    const char* name = file.name();
    if (!name) continue;
    if (const char* slash = strrchr(name, '/')) name = slash + 1;
    char* end = nullptr;
    const auto quarter = strtoul(name, &end, 10);
    if (!strcasecmp(end, ".tax") && quarter <= UINT32_MAX / QUARTER) latest = max(latest, uint32_t(quarter * QUARTER));
  }
  if (latest) {
    File file = FFat.open(path(latest));
    DayHeader day = {};
    if (header(file, day) && day.start == latest) balance = day.endBalance;
    nextDay = EnergyHistory::nextMidnight(latest);
  }
}

inline void saveLevel(uint32_t stamp, uint32_t wh) {
  const uint32_t boundary = (stamp + QUARTER / 2) / QUARTER * QUARTER;
  if (llabs(int64_t(stamp) - boundary) > 90 || wh >= MISSING) return;
  File existing;
  if (FFat.exists(LEVEL_FILE)) existing = FFat.open(LEVEL_FILE);
  const bool initialized = existing && existing.size() == LEVEL_SLOTS * sizeof(Level);
  existing.close();
  if (!initialized) {
    File initial = FFat.open(LEVEL_FILE, FILE_WRITE);
    const Level zero = {};
    for (unsigned i = 0; initial && i < LEVEL_SLOTS; ++i) {
      if (initial.write(reinterpret_cast<const uint8_t*>(&zero), sizeof(zero)) != sizeof(zero)) {
        writeError = true;
        return;
      }
    }
  }
  File file = FFat.open(LEVEL_FILE, "r+");
  const size_t offset = (boundary / QUARTER % LEVEL_SLOTS) * sizeof(Level);
  Level earlier = {};
  if (!file || !file.seek(offset) ||
      file.read(reinterpret_cast<uint8_t*>(&earlier), sizeof(earlier)) != sizeof(earlier)) {
    writeError = true;
    return;
  }
  if (earlier.boundary == boundary && llabs(int64_t(earlier.stamp) - boundary) <= llabs(int64_t(stamp) - boundary)) return;
  const Level level = {boundary, stamp, wh};
  if (!file.seek(offset) || file.write(reinterpret_cast<const uint8_t*>(&level), sizeof(level)) != sizeof(level))
    writeError = true;
}

inline uint16_t levelAt(File& file, uint32_t stamp, int8_t& offset) {
  Level level;
  if (!file || !file.seek((stamp / QUARTER % LEVEL_SLOTS) * sizeof(Level)) ||
      file.read(reinterpret_cast<uint8_t*>(&level), sizeof(level)) != sizeof(level) ||
      level.boundary != stamp || level.wh >= MISSING || llabs(int64_t(level.stamp) - stamp) > 90) return MISSING;
  offset = int64_t(level.stamp) - stamp;
  return level.wh;
}

inline uint32_t subtract(uint32_t amount, uint32_t deduction) {
  return amount > deduction ? amount - deduction : 0;
}

inline void calculate(Entry& e, uint32_t& stock) {
  constexpr uint16_t incomplete = 1u << 1;
  bool complete = e.before != MISSING && e.after != MISSING && !(e.flags & incomplete);
  for (auto seconds : e.seconds) complete &= seconds == QUARTER;
  if (!complete) {
    e.flags |= incomplete;
    stock = 0;
    return;
  }
  const uint32_t purchased = e.wh[0], sold = e.wh[1], solar = e.wh[2], charge = e.wh[3], discharge = e.wh[4];
  stock = min(stock, uint32_t(e.before));
  e.added = min(purchased, subtract(charge, solar));
  const uint32_t loss = subtract(uint32_t(e.before) + charge, uint32_t(e.after) + discharge);
  e.loss = min(loss, uint32_t(MISSING - 1));
  const uint32_t batteryExport = min(discharge, subtract(sold, solar));
  // The unproven part of the opening stock (and any same-quarter charging) can reach the grid first.
  const uint32_t uncertain = e.before - stock + charge;
  e.exported = min(subtract(stock, loss), subtract(batteryExport, uncertain));
  // Discharge that may have served the house also reduces the guaranteed stock.
  stock = min(uint32_t(e.after), subtract(stock + e.added, discharge + loss));
  e.balance = stock;
}

inline bool storeDay(uint32_t start) {
  String input = QuarterArchive::path(start, ".qar");
  if (!FFat.exists(input)) input = QuarterArchive::path(start, ".sav");
  if (!FFat.exists(input)) {
    balance = 0;
    return true;
  }
  File source = FFat.open(input);
  const bool validSource = source && QuarterArchive::validHeader(source, start);
  File levels;
  if (FFat.exists(LEVEL_FILE)) levels = FFat.open(LEVEL_FILE);
  DayHeader day = {MAGIC, start, QuarterArchive::countForDay(start), 0, 0, 0};
  uint32_t stock = balance;
  for (unsigned i = 0; i < day.count; ++i) {
    auto& e = entries[i];
    e = {};
    QuarterArchive::Row raw = {};
    if (validSource && source.read(reinterpret_cast<uint8_t*>(&raw), sizeof(raw)) == sizeof(raw) &&
        raw.checksum == QuarterArchive::checksum(raw)) {
      e.flags = raw.flags & QuarterArchive::BATTERY_POWER;
      if ((raw.flags & QuarterArchive::BATTERY_ALLOCATION) && (raw.wh[3] || raw.wh[4])) e.flags |= 2;
      for (unsigned channel = 0; channel < 5; ++channel) {
        if (raw.wh[channel] >= MISSING) e.flags |= 2;
        e.wh[channel] = min(raw.wh[channel], uint32_t(MISSING));
        e.seconds[channel] = raw.seconds[channel];
      }
    } else e.flags = 2;
    const uint32_t stamp = start + i * QUARTER;
    e.before = levelAt(levels, stamp, e.beforeOffset);
    e.after = levelAt(levels, stamp + QUARTER, e.afterOffset);
    calculate(e, stock);
    day.exported += e.exported;
    if (e.flags & 2) ++day.missing;
  }
  source.close();
  levels.close();
  day.endBalance = stock;
  const String temporary = path(start, ".tmp");
  File file = FFat.open(temporary, FILE_WRITE);
  const size_t bytes = day.count * sizeof(Entry);
  const bool written = file && file.write(reinterpret_cast<const uint8_t*>(&day), sizeof(day)) == sizeof(day) &&
      file.write(reinterpret_cast<const uint8_t*>(entries), bytes) == bytes;
  file.close();
  if (!written || !FFat.rename(temporary, path(start))) {
    writeError = true;
    return false;
  }
  balance = stock;
  return true;
}

inline void poll() {
  static uint32_t lastRun = 0, lastSample = 0;
  if (!ready || millis() - lastRun < 5000) return;
  lastRun = millis();
  uint32_t stamp, wh;
  if (BatteryMeter::storedEnergySample(stamp, wh) && stamp != lastSample) {
    saveLevel(stamp, wh);
    lastSample = stamp;
  }
  const auto today = EnergyHistory::midnight(time(nullptr));
  if (!today) return;
  if (!nextDay) nextDay = EnergyHistory::midnight(today - 1);
  if (nextDay < today && QuarterArchive::exportable(nextDay) && storeDay(nextDay)) {
    nextDay = EnergyHistory::nextMidnight(nextDay);
  }
}

inline uint32_t yearStart(int year) {
  tm date = {};
  date.tm_year = year - 1900;
  date.tm_mday = 1;
  date.tm_isdst = -1;
  return mktime(&date);
}

inline String localLabel(uint32_t stamp, const char* format) {
  const time_t time = stamp;
  tm date;
  char text[32] = {};
  if (localtime_r(&time, &date)) strftime(text, sizeof(text), format, &date);
  return text;
}

inline int currentYear() {
  const time_t now = time(nullptr);
  tm date;
  return now >= EnergyHistory::VALID_CLOCK && localtime_r(&now, &date) ? date.tm_year + 1900 : 0;
}

inline void startResponse(WebServer& server, const char* type) {
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, type, "");
}

inline void report(WebServer& server, int year, bool csv) {
  if (csv) server.sendHeader("Content-Disposition", "attachment; filename=skatteunderlag-" + String(year) + ".csv");
  startResponse(server, csv ? "text/csv; charset=utf-8" : "application/json");
  if (csv) server.sendContent("kvart_start_utc;lokal_tid;natimport_wh;natexport_wh;sol_wh;batteri_in_wh;batteri_ut_wh;"
      "natimport_sek;natexport_sek;sol_sek;batteri_in_sek;batteri_ut_sek;"
      "batterisaldo_fore_wh;batterisaldo_efter_wh;soc_fore_offset_sek;soc_efter_offset_sek;"
      "natladdning_wh;beraknat_aterfort_wh;virtuellt_saldo_wh;uppskattad_forlust_wh;flagga\r\n");
  else server.sendContent("{\"days\":[");
  bool first = true;
  uint32_t amount = 0, missing = 0, measuredQuarters = 0;
  const uint32_t end = yearStart(year + 1);
  const uint32_t today = EnergyHistory::midnight(time(nullptr));
  for (uint32_t start = yearStart(year); start < end && start < today; start = EnergyHistory::nextMidnight(start)) {
    const String name = path(start);
    if (!FFat.exists(name)) continue;
    File file = FFat.open(name);
    DayHeader day = {};
    if (!header(file, day) || day.start != start) continue;
    measuredQuarters += day.count - day.missing;
    amount += day.exported;
    missing += day.missing;
    if (!csv) {
      if (!day.exported) continue;
      String json = first ? "[" : ",[";
      json += String(start) + ",\"" + localLabel(start, "%Y-%m-%d") + "\"," + String(day.exported) + "]";
      server.sendContent(json);
      first = false;
      continue;
    }
    String chunk;
    for (unsigned i = 0; i < day.count; ++i) {
      Entry e;
      if (file.read(reinterpret_cast<uint8_t*>(&e), sizeof(e)) != sizeof(e)) break;
      const uint32_t stamp = start + i * QUARTER;
      chunk += String(stamp) + ';' + localLabel(stamp, "%Y-%m-%d %H:%M %z") + ';';
      for (unsigned channel = 0; channel < 5; ++channel) {
        if (e.seconds[channel] && e.wh[channel] != MISSING) chunk += String(e.wh[channel]);
        chunk += ';';
      }
      for (auto seconds : e.seconds) chunk += String(seconds) + ';';
      if (e.before != MISSING) chunk += String(e.before);
      chunk += ';';
      if (e.after != MISSING) chunk += String(e.after);
      chunk += ';';
      if (e.before != MISSING) chunk += String(int(e.beforeOffset));
      chunk += ';';
      if (e.after != MISSING) chunk += String(int(e.afterOffset));
      chunk += ';';
      chunk += String(e.added) + ';' + String(e.exported) + ';' + String(e.balance) + ';' +
          String(e.loss) + ';' + String(e.flags) + "\r\n";
      if (chunk.length() > 900) {
        server.sendContent(chunk);
        chunk = "";
      }
    }
    if (chunk.length()) server.sendContent(chunk);
    if (!server.client().connected()) return;
    delay(1);
  }
  if (!csv) server.sendContent("],\"wh\":" + String(amount) + ",\"missing\":" + String(missing) +
      ",\"measured_quarters\":" + String(measuredQuarters) + ",\"write_error\":" + (writeError ? "true}" : "false}"));
  server.sendContent("");
}

inline void routes(WebServer& server) {
  auto serveYear = [&server](bool csv) {
    const int year = server.arg("year").toInt();
    if (!ready || !currentYear()) {
      server.send(503, "text/plain", "Skattearkivet är inte tillgängligt.");
      return;
    }
    if (year < 2020 || year > currentYear()) {
      server.send(400, "text/plain", "Ogiltigt kalenderår.");
      return;
    }
    report(server, year, csv);
  };
  server.on("/api/tax-ledger", HTTP_GET, [serveYear]() { serveYear(false); });
  server.on("/api/tax-ledger/csv", HTTP_GET, [serveYear]() { serveYear(true); });
  server.on("/api/tax-ledger/day", HTTP_GET, [&server]() {
    const uint32_t start = server.arg("start").toInt();
    const String name = path(start);
    File file;
    if (ready && start && EnergyHistory::midnight(start) == start && FFat.exists(name)) file = FFat.open(name);
    DayHeader day = {};
    if (!header(file, day) || day.start != start) {
      server.send(404, "text/plain", "Skatteunderlag saknas för datumet.");
      return;
    }
    String json = "[";
    bool first = true;
    for (unsigned i = 0; i < day.count; ++i) {
      Entry e;
      if (file.read(reinterpret_cast<uint8_t*>(&e), sizeof(e)) != sizeof(e)) break;
      if (!e.added && !e.exported && !e.wh[3] && !e.wh[4]) continue;
      if (!first) json += ',';
      first = false;
      json += "[\"" + localLabel(start + i * QUARTER, "%H:%M %z") + "\"," + String(e.added) + ',' +
          String(e.exported) + ',' + String(e.balance) + ',' + String(e.flags) + "]";
    }
    json += ']';
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", json);
  });
}

} // namespace TaxLedger
