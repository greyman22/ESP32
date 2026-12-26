#pragma once

#include <algorithm>
#include <stddef.h>
#include <FFat.h>
#include <esp_crc.h>
#include "spot_prices.h"
#include "car_charging.h"

namespace CarChargeHistory {

constexpr unsigned LIMIT = 96;
constexpr uint32_t MAX_GAP = 60;
constexpr uint32_t MAX_RECOVERY_GAP = 120;
constexpr uint32_t ACTIVE_SAVE_SECONDS = 60;

enum Recovery : uint8_t { Original, Recovered, Reconstructed };

struct Session {
  uint32_t start = 0, end = 0;
  uint32_t pricedSeconds = 0;
  float watts = 0;
  float cost = 0;
  bool manual = false, partial = false, test = false;
  Recovery recovery = Original;
};
static_assert(sizeof(Session) == 24, "Keep compatibility with the earlier NVS journal");

struct Journal {
  uint32_t since = 0;
  unsigned next = 0, count = 0;
  Session active;
  Session sessions[LIMIT];
  int32_t activePhaseWatts = 0;
  uint32_t activePhase = 0;
};
constexpr size_t LEGACY_SIZE = offsetof(Journal, activePhaseWatts);

static Journal journal;
static SemaphoreHandle_t lock = nullptr;
static bool storageError = false;
static bool filesystemReady = false;
static bool dirty = false;
static bool awaitingSample = false;
static uint32_t lastSave = 0, lastSample = 0;
static uint32_t generation = 0;
static unsigned currentSlot = 1;
static Journal scratch;

struct Header { uint32_t magic, generation, checksum; };
constexpr uint32_t MAGIC = 0x314a5243;  // CRJ1
constexpr const char* FILES[] = {"/carlog-a.dat", "/carlog-b.dat"};

inline uint32_t checksum(const Journal& data, size_t size = sizeof(Journal)) {
  return esp_crc32_le(0, reinterpret_cast<const uint8_t*>(&data), size);
}

inline bool validJournal(const Journal& data) {
  return data.count <= LIMIT && data.next < LIMIT && (data.count == LIMIT || data.next == data.count);
}

inline bool readSlot(unsigned slot, Header& header) {
  File file = FFat.open(FILES[slot]);
  if (!file) return false;
  const auto size = file.size() - sizeof(header);
  scratch = {};
  return (size == LEGACY_SIZE || size == sizeof(scratch)) &&
      file.read(reinterpret_cast<uint8_t*>(&header), sizeof(header)) == sizeof(header) &&
      header.magic == MAGIC && header.generation &&
      file.read(reinterpret_cast<uint8_t*>(&scratch), size) == size &&
      checksum(scratch, size) == header.checksum && validJournal(scratch);
}

inline void addSession(const Session& session) {
  journal.sessions[journal.next] = session;
  journal.next = (journal.next + 1) % LIMIT;
  journal.count = min(journal.count + 1, LIMIT);
}

inline double energyWh(const Session& session, uint32_t start, uint32_t end) {
  const auto from = max(start, session.start), to = min(end, session.end);
  return to > from ? double(session.watts) * (to - from) / 3600 : 0;
}

template<typename ReadPrices>
inline void spotCost(const Session& session, SpotPrices::Snapshot& prices, ReadPrices readPrices,
                     double& amount, uint32_t& coverage) {
  amount = 0;
  coverage = 0;
  for (auto cursor = session.start; cursor < session.end;) {
    const auto day = EnergyHistory::midnight(cursor);
    if (day != prices.start) readPrices(day, prices);
    const auto until = min(session.end, (cursor / EnergyHistory::QUARTER_SECONDS + 1) * EnergyHistory::QUARTER_SECONDS);
    const auto price = SpotPrices::priceAt(prices, cursor);
    if (isfinite(price)) {
      amount += energyWh(session, cursor, until) * price / 1000;
      coverage += until - cursor;
    }
    cursor = until;
  }
}

inline void close(uint32_t end, bool partial) {
  auto& active = journal.active;
  active.end = active.start + min(max(end, active.start) - active.start, CarCharging::MAX_SESSION_SECONDS);
  active.partial |= partial;
  if (active.end > active.start) {
    SpotPrices::Snapshot prices = {};
    double cost;
    spotCost(active, prices, [](uint32_t day, SpotPrices::Snapshot& snapshot) {
      if (!SpotPrices::snapshotForDay(day, snapshot)) {
        snapshot.start = day;
        snapshot.count = 0;
      }
    }, cost, active.pricedSeconds);
    active.cost = cost;
    addSession(active);
  }
  active = {};
  journal.activePhase = 0;
  journal.activePhaseWatts = 0;
  awaitingSample = false;
  dirty = true;
}

inline void save(uint32_t stamp) {
  lastSave = stamp;
  storageError = true;
  if (filesystemReady) {
    const unsigned slot = 1 - currentSlot;
    const uint32_t nextGeneration = generation + 1;
    const Header expected = {MAGIC, nextGeneration ? nextGeneration : 1, checksum(journal)};
    File file = FFat.open(FILES[slot], FILE_WRITE);
    if (file) {
      const bool written = file.write(reinterpret_cast<const uint8_t*>(&expected), sizeof(expected)) == sizeof(expected) &&
          file.write(reinterpret_cast<const uint8_t*>(&journal), sizeof(journal)) == sizeof(journal);
      file.flush();
      file.close();
      Header actual;
      if (written && readSlot(slot, actual) && actual.generation == expected.generation &&
          actual.checksum == expected.checksum) {
        currentSlot = slot;
        generation = actual.generation;
        storageError = false;
      }
    }
  }
  dirty = storageError;
}

inline bool loadLegacy() {
  Preferences settings;
  const bool loaded = settings.begin("car-charge", true) && settings.getBytesLength("journal") == LEGACY_SIZE &&
      settings.getBytes("journal", &journal, LEGACY_SIZE) == LEGACY_SIZE &&
      validJournal(journal);
  settings.end();
  if (loaded) {
    journal.active.recovery = Original;
    for (auto& session : journal.sessions) session.recovery = Original;
  }
  return loaded;
}

inline bool restoreDecemberSession() {
  // Verified live table on 21 December 2026 at 08:25 CET. Only rounded display values survived.
  constexpr uint32_t start = 1797831540, seconds = 28 * 60;
  for (const auto& session : journal.sessions)
    if (session.start >= start && session.start < start + 60) return false;
  if (journal.active.start >= start && journal.active.start < start + 60) return false;
  if (journal.count == LIMIT && start < journal.sessions[journal.next].start) return false;
  Session restored;
  restored.start = start;
  restored.end = start + seconds;
  restored.watts = 1427.f * 3600 / seconds;
  restored.pricedSeconds = seconds;
  restored.cost = 2.49f;
  restored.recovery = Recovered;
  addSession(restored);
  unsigned index = (journal.next + LIMIT - 1) % LIMIT;
  for (unsigned i = 1; i < journal.count; ++i) {
    const unsigned previous = (index + LIMIT - 1) % LIMIT;
    if (journal.sessions[previous].start <= start) break;
    std::swap(journal.sessions[index], journal.sessions[previous]);
    index = previous;
  }
  return true;
}

inline bool reconstructDecemberEvening() {
  // The recorded session started at 17:11 CET on 21 December 2026.
  // The saved P1 trace shows phase L1 falling by 3.04 kW between 19:54:56 and 19:55:11.
  constexpr uint32_t start = 1797869460, estimatedEnd = 1797879300;
  constexpr uint32_t firstPrice = 1797868800;  // 17:00 CET, SE3 spot prices as displayed on the board.
  constexpr double prices[] = {1.88, 1.84, 1.85, 1.89, 2.00, 1.86, 1.84, 1.84, 1.90, 1.82, 1.79, 1.69};
  for (auto& session : journal.sessions) {
    if (session.start < start || session.start >= start + 60 || !session.partial ||
        session.end <= session.start || session.end >= estimatedEnd || session.watts <= 0) continue;

    Session extension = session;
    const bool hasRecordedCost = session.pricedSeconds == session.end - session.start;
    extension.start = hasRecordedCost ? session.end : session.start;
    extension.end = estimatedEnd;
    double cost = hasRecordedCost ? session.cost : 0;
    for (auto cursor = extension.start; cursor < estimatedEnd;) {
      const auto quarter = (cursor - firstPrice) / EnergyHistory::QUARTER_SECONDS;
      const auto until = min(estimatedEnd, firstPrice + (quarter + 1) * EnergyHistory::QUARTER_SECONDS);
      cost += energyWh(extension, cursor, until) * prices[quarter] / 1000;
      cursor = until;
    }
    session.end = estimatedEnd;
    session.pricedSeconds = session.end - session.start;
    session.cost = cost;
    session.partial = false;
    session.recovery = Reconstructed;
    return true;
  }
  return false;
}

inline void begin(bool mounted) {
  lock = xSemaphoreCreateMutex();
  if (!lock) return;
  filesystemReady = mounted;
  if (filesystemReady) {
    for (unsigned slot = 0; slot < 2; ++slot) {
      Header header;
      if (!readSlot(slot, header) || (generation && int32_t(header.generation - generation) <= 0)) continue;
      journal = scratch;
      generation = header.generation;
      currentSlot = slot;
    }
  }
  const bool loaded = generation || loadLegacy();
  if (!loaded) {
    journal = {};
    // The verified Kia test in Emulator/p1-phase-test.sqlite3 on 16 December 2026.
    auto& test = journal.sessions[0];
    test.start = 1797436162;
    test.end = 1797436282;
    test.watts = 2706 - 44;
    test.pricedSeconds = test.end - test.start;
    test.cost = energyWh(test, test.start, test.end) * 1.54212 / 1000;
    test.test = true;
    journal.next = journal.count = 1;
  }
  dirty = !generation;
  dirty |= restoreDecemberSession();
  dirty |= reconstructDecemberEvening();
  awaitingSample = journal.active.start != 0;
  if (dirty) save(time(nullptr));
}

inline void recover(time_t now, const CarCharging::Power& power, uint32_t receivedAt,
                    CarCharging::Detector& detector) {
  if (!lock || now < EnergyHistory::VALID_CLOCK || now > UINT32_MAX) return;
  const uint32_t stamp = now;
  xSemaphoreTake(lock, portMAX_DELAY);
  auto& active = journal.active;
  const auto phase = journal.activePhase;
  const bool resumed = active.start && stamp >= active.end && stamp >= active.start &&
      (awaitingSample || stamp - active.end >= MAX_GAP) &&
      stamp - active.end <= MAX_RECOVERY_GAP &&
      stamp - active.start < CarCharging::MAX_SESSION_SECONDS &&
      phase >= 1 && phase <= 3 &&
      CarCharging::Detector::matchesPhasePower(journal.activePhaseWatts, power.phase[phase - 1]);
  if (resumed) {
    detector.restore({active.watts, int(phase), active.manual}, power, receivedAt, stamp - active.start);
    awaitingSample = false;
    lastSample = stamp;
    active.end = stamp;
    active.recovery = Recovered;
    journal.activePhaseWatts = lround(power.phase[phase - 1]);
    save(stamp);
  }
  xSemaphoreGive(lock);
}

inline void record(time_t now, double watts, bool manual, uint32_t delay = 0,
                   int phase = 0, double phaseWatts = NAN) {
  if (!lock || now < EnergyHistory::VALID_CLOCK || now > UINT32_MAX) return;
  const uint32_t stamp = now;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (stamp < lastSample || (awaitingSample && stamp < journal.active.end)) {
    xSemaphoreGive(lock);
    return;
  }
  bool changed = false;
  if (!journal.since) {
    journal.since = stamp;
    changed = true;
  }
  auto& active = journal.active;
  if (active.start && (awaitingSample || stamp - active.end >= MAX_GAP)) {
    close(active.end, true);
    changed = true;
  }
  const uint32_t effective = max(journal.since, stamp - min(delay, stamp));
  if (watts > 0) {
    if (!active.start) {
      active.start = effective;
      active.watts = watts;
      changed = true;
    }
    active.manual |= manual;
    active.end = active.start + min(stamp - active.start, CarCharging::MAX_SESSION_SECONDS);
    if (phase >= 1 && phase <= 3 && isfinite(phaseWatts) && fabs(phaseWatts) < 1e6) {
      journal.activePhase = phase;
      journal.activePhaseWatts = lround(phaseWatts);
    }
    dirty = true;
  } else if (active.start) {
    close(max(active.start, effective), false);
    changed = true;
  }
  lastSample = stamp;
  if ((changed && !storageError) || (dirty && stamp - lastSave >= ACTIVE_SAVE_SECONDS))
    save(stamp);
  if (changed && storageError) dirty = true;
  xSemaphoreGive(lock);
}

inline void snapshot(Journal& result, bool& failed) {
  failed = !lock;
  if (!lock) {
    result = {};
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  result = journal;
  failed = storageError;
  xSemaphoreGive(lock);
}

inline double dayWh(const Journal& data, uint32_t start, uint32_t end, bool& partial) {
  double wh = energyWh(data.active, start, end);
  partial = !data.since || data.since > start ||
      (data.count == LIMIT && data.sessions[data.next].start > start);
  for (unsigned i = 0; i < data.count; ++i) {
    const auto& session = data.sessions[i];
    const auto amount = energyWh(session, start, end);
    wh += amount;
    partial |= amount > 0 && (session.partial || session.recovery == Reconstructed);
  }
  return wh;
}

}  // namespace CarChargeHistory
