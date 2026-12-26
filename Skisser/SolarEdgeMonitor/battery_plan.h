#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace BatteryPlan {

constexpr unsigned LIMIT = 14;
constexpr unsigned SIZE = 2 + LIMIT * 6;
constexpr unsigned SLOTS = 96;
constexpr float SIMPLE_PLAN_MARGIN_SEK = .10f;
constexpr unsigned QUARTER_SECONDS = 900;
constexpr unsigned LAST_CHARGE_HOUR = 21;
constexpr unsigned HANDOVER_MINUTES = 10;
enum Action : uint8_t { Idle, Charge, Discharge };
enum Choice : uint8_t { Morning, Camel, Evening, Optimized, Choices };

struct Row { uint16_t start, end; uint8_t action, days; };
struct Plan { unsigned count = 0; Row rows[LIMIT] = {}; };
struct Block { uint8_t bytes[SIZE] = {}; };

inline unsigned word(const uint8_t* bytes) { return unsigned(bytes[0]) * 256 + bytes[1]; }

inline bool decode(const Block& block, Plan& plan) {
  const unsigned count = word(block.bytes);
  if (count > LIMIT) return false;
  Plan result;
  for (unsigned i = 0; i < count; ++i) {
    const auto* bytes = block.bytes + 2 + i * 6;
    const unsigned start = word(bytes), end = word(bytes + 2);
    if (start >= end || end > 1440 || bytes[4] > 1 || bytes[5] > 127) return false;
    result.rows[result.count++] = {uint16_t(start), uint16_t(end), uint8_t(bytes[4] + 1), bytes[5]};
  }
  plan = result;
  return true;
}

inline Block encode(const Plan& plan) {
  Block block;
  block.bytes[1] = plan.count;
  for (unsigned i = 0; i < plan.count; ++i) {
    const auto& row = plan.rows[i];
    auto* out = block.bytes + 2 + i * 6;
    out[0] = row.start >> 8; out[1] = row.start;
    out[2] = row.end >> 8; out[3] = row.end;
    out[4] = row.action - 1; out[5] = row.days;
  }
  return block;
}

inline bool equal(const Block& left, const Block& right) {
  return !memcmp(left.bytes, right.bytes, SIZE);
}

inline Plan preset(Choice choice) {
  constexpr uint16_t discharge[][4] = {{405, 615, 1035, 1125}, {435, 585, 990, 1155},
                                      {495, 555, 975, 1215}};
  Plan plan;
  if (choice >= Optimized) return plan;
  const auto& times = discharge[choice];
  plan.count = 4;
  plan.rows[0] = {60, 329, Charge, 0};
  plan.rows[1] = {times[0], times[1], Discharge, 0};
  plan.rows[2] = {825, 869, Charge, 0};
  plan.rows[3] = {times[2], times[3], Discharge, 0};
  return plan;
}

inline bool forDay(const Block& base, const Plan& selected, uint8_t day, Block& output) {
  Plan result;
  if (!decode(base, result)) return false;
  unsigned count = 0;
  for (unsigned i = 0; i < result.count; ++i) {
    auto row = result.rows[i];
    row.days &= ~day;
    if (row.days) result.rows[count++] = row;
  }
  result.count = count;
  for (unsigned i = 0; i < selected.count; ++i) {
    auto row = selected.rows[i];
    unsigned match = 0;
    for (; match < result.count; ++match) {
      auto& existing = result.rows[match];
      if (row.start == existing.start && row.end == existing.end && row.action == existing.action) {
        existing.days |= day;
        break;
      }
    }
    if (match < result.count) continue;
    if (result.count == LIMIT) return false;
    row.days = day;
    result.rows[result.count++] = row;
  }
  std::sort(result.rows, result.rows + result.count, [](const Row& a, const Row& b) {
    return a.start != b.start ? a.start < b.start : a.end < b.end;
  });
  output = encode(result);
  return true;
}

// Energy above the 1 kWh reserve, up to 20.7 kWh nominal.
constexpr float CHARGE_EFFICIENCY = .98f;
constexpr float DISCHARGE_EFFICIENCY = .98f;
constexpr float RESERVE_KWH = 1.f;
constexpr float CAPACITY_KWH = 20.7f;
constexpr float MAX_CHARGE_KW = 6.f;
constexpr unsigned CHARGE_STEPS = 20;
// A full charging quarter increases the modeled battery by exactly 1.47 kWh.
constexpr float STEP = MAX_CHARGE_KW / 4 * CHARGE_EFFICIENCY / CHARGE_STEPS;
constexpr unsigned LEVELS = 1 + unsigned((CAPACITY_KWH - RESERVE_KWH) / STEP);
constexpr unsigned DISCHARGE_STEPS = 15; // Upper bound for trace encoding.
constexpr float PLANNED_DISCHARGE_KW = 2.5f;
constexpr float MAX_OUTPUT_KWH = PLANNED_DISCHARGE_KW / 4;

constexpr unsigned stateCount(unsigned limit) { return (limit + 1) * LEVELS * 3; }
constexpr float dischargeLimit(float netDemand) {
  return netDemand <= 0 ? 0 : netDemand < MAX_OUTPUT_KWH ? netDemand : MAX_OUTPUT_KWH;
}

constexpr bool mayCharge(unsigned quarter) {
  return quarter < LAST_CHARGE_HOUR * 4;
}

inline float conservativeLoad(float* samples, unsigned count) {
  std::sort(samples, samples + count);
  const unsigned rank = (count - 1) / 4;
  const float fraction = (count - 1) % 4 / 4.f;
  return samples[rank] + fraction * (samples[rank + 1] - samples[rank]);
}

inline float expectedDemand(float radiation, float temperature, float measuredLoad) {
  const float solar = std::min(10.f, .0088f * radiation) / 4;
  const float load = std::isfinite(measuredLoad) ? measuredLoad :
      (.72f + .25f * std::max(0.f, 17.f - temperature)) / 4;
  return load - solar;
}

inline float remainingNet(Plan plan, uint8_t weekday, unsigned elapsed,
                          float stored, float capacity, const float* demand, const float* prices,
                          float reserveKwh = RESERVE_KWH) {
  if (plan.count > LIMIT || !std::isfinite(stored) || stored < 0 ||
      !std::isfinite(capacity) || capacity < stored || elapsed > SLOTS * QUARTER_SECONDS) return NAN;
  std::sort(plan.rows, plan.rows + plan.count, [](const Row& a, const Row& b) { return a.start < b.start; });
  float net = 0;
  unsigned cursor = elapsed;
  for (unsigned i = 0; i < plan.count; ++i) {
    const auto& row = plan.rows[i];
    if (!(row.days & weekday)) continue;
    const unsigned end = std::min(1440u, unsigned(row.end) + 1) * 60;
    cursor = std::max(cursor, unsigned(row.start) * 60);
    while (cursor < end) {
      const unsigned quarter = cursor / QUARTER_SECONDS;
      const unsigned until = std::min(end, (quarter + 1) * QUARTER_SECONDS);
      const float fraction = float(until - cursor) / QUARTER_SECONDS;
      const float price = prices[quarter];
      float energy = 0;
      if (row.action == Charge) {
        energy = std::min(MAX_CHARGE_KW / 4 * fraction, (capacity - stored) / CHARGE_EFFICIENCY);
        stored = std::min(capacity, stored + energy * CHARGE_EFFICIENCY);
      } else if (row.action == Discharge && stored > reserveKwh) {
        if (!demand || !std::isfinite(demand[quarter])) return NAN;
        const auto output = std::min(dischargeLimit(demand[quarter]) * fraction,
                                     (stored - reserveKwh) * DISCHARGE_EFFICIENCY);
        stored -= output / DISCHARGE_EFFICIENCY;
        energy = -output;
      }
      if (energy) {
        if (!std::isfinite(price)) return NAN;
        net -= energy * price;
      }
      cursor = until;
    }
  }
  return net;
}

constexpr uint8_t encodeTrace(unsigned previous, int change) {
  return uint8_t((change + int(DISCHARGE_STEPS)) * 3 + previous);
}
constexpr int levelChange(uint8_t trace) { return int(trace / 3) - int(DISCHARGE_STEPS); }
static_assert((CHARGE_STEPS + DISCHARGE_STEPS) * 3 + 2 < 255, "Trace entry must fit in one byte");
static_assert(DISCHARGE_STEPS * STEP * DISCHARGE_EFFICIENCY >= MAX_OUTPUT_KWH,
              "Trace must encode a full discharge quarter");

constexpr void addDischargeBuffer(Plan& plan, const float* prices, unsigned limit) {
  constexpr unsigned endQuarter = (SLOTS * 15 - HANDOVER_MINUTES) / 15;
  unsigned quarter = plan.count ? (plan.rows[plan.count - 1].end + 1) / 15 : LAST_CHARGE_HOUR * 4;
  while (quarter < endQuarter) {
    if (prices[quarter] < 0) {
      ++quarter;
      continue;
    }
    const unsigned start = quarter * 15;
    do { ++quarter; } while (quarter < endQuarter && prices[quarter] >= 0);
    const auto end = uint16_t(quarter * 15 - 1);
    if (plan.count && plan.rows[plan.count - 1].action == Discharge &&
        unsigned(plan.rows[plan.count - 1].end) + 1 == start) {
      plan.rows[plan.count - 1].end = end;
    } else {
      if (plan.count >= limit) return;
      plan.rows[plan.count++] = {uint16_t(start), end, Discharge, 0};
    }
  }
}

inline bool optimize(const float* prices, const float* radiation, const float* temperature,
                     const float* measuredLoad, uint8_t* trace, float* values, unsigned limit, Plan& plan) {
  if (!trace || !values || limit > LIMIT) return false;
  const unsigned states = stateCount(limit);
  std::fill_n(values, states, -INFINITY);
  values[0] = 0;
  memset(trace, 255, SLOTS * states);
  for (unsigned i = 0; i < SLOTS; ++i) {
    const float price = prices[i];
    if (!std::isfinite(price) || !std::isfinite(radiation[i]) || !std::isfinite(temperature[i])) return false;
    const float net = expectedDemand(radiation[i], temperature[i], measuredLoad[i]);
    const float output = dischargeLimit(net);
    // Round down so the model never empties the battery faster than it can deliver power.
    const unsigned dischargeSteps = unsigned(output / (STEP * DISCHARGE_EFFICIENCY));
    // Illustrative 60 ore/kWh premium on imports only.
    const auto cost = [price](float grid) { return grid * (price + (grid > 0 ? .60f : 0)); };
    const unsigned parity = i % 2;
    const float* before = values + parity * states;
    float* next = values + (1 - parity) * states;
    std::fill_n(next, states, -INFINITY);
    for (unsigned from = 0; from < states; ++from) {
      if (!std::isfinite(before[from])) continue;
      const unsigned previousAction = from % 3, level = from / 3 % LEVELS, periods = from / (3 * LEVELS);
      const auto save = [&](Action action, unsigned nextLevel, float flow) {
        const unsigned count = periods + (action != Idle && action != previousAction);
        if (count > limit) return;
        const unsigned to = (count * LEVELS + nextLevel) * 3 + action;
        const float candidate = before[from] + cost(net) - cost(net + flow) - .02f * std::fabs(flow);
        if (candidate > next[to] + .00001f) {
          next[to] = candidate;
          trace[i * states + to] = encodeTrace(previousAction, int(nextLevel) - int(level));
        }
      };
      save(Idle, level, 0);
      const unsigned charge = std::min(CHARGE_STEPS, LEVELS - 1 - level);
      if (charge && mayCharge(i)) save(Charge, level + charge, STEP * charge / CHARGE_EFFICIENCY);
      const unsigned discharge = std::min(level, dischargeSteps);
      if (discharge) save(Discharge, level - discharge,
                          -std::min(output, STEP * discharge * DISCHARGE_EFFICIENCY));
    }
  }
  unsigned best = 0, upToEight = 0, upToTen = 0;
  for (unsigned i = 1; i < states; ++i) {
    if (i / 3 % LEVELS != 0) continue;
    const unsigned periods = i / (3 * LEVELS);
    if (values[i] > values[best] + .00001f) best = i;
    if (periods <= 8 && values[i] > values[upToEight] + .00001f) upToEight = i;
    if (periods <= 10 && values[i] > values[upToTen] + .00001f) upToTen = i;
  }
  if (values[best] - values[upToEight] <= SIMPLE_PLAN_MARGIN_SEK + .00001f) best = upToEight;
  else if (values[best] - values[upToTen] <= SIMPLE_PLAN_MARGIN_SEK + .00001f) best = upToTen;
  uint8_t actions[SLOTS];
  for (int i = SLOTS - 1; i >= 0; --i) {
    const auto action = actions[i] = best % 3;
    const uint8_t predecessor = trace[i * states + best];
    if (predecessor == 255) return false;
    const unsigned count = best / (3 * LEVELS) - (action != Idle && action != predecessor % 3);
    const int level = int(best / 3 % LEVELS) - levelChange(predecessor);
    best = (count * LEVELS + unsigned(level)) * 3 + predecessor % 3;
  }
  plan = {};
  for (unsigned first = 0; first < SLOTS;) {
    unsigned end = first + 1;
    while (end < SLOTS && actions[end] == actions[first]) ++end;
    if (actions[first]) {
      if (plan.count == LIMIT) return false;
      plan.rows[plan.count++] = {uint16_t(first * 15), uint16_t(end * 15 - 1), actions[first], 0};
    }
    first = end;
  }
  addDischargeBuffer(plan, prices, limit);
  return true;
}

}  // namespace BatteryPlan
