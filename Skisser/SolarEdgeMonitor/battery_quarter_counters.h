#pragma once

#include <stdint.h>

namespace BatteryQuarterCounters {

constexpr uint32_t QUARTER = 900;
constexpr unsigned QUARTERS = 100;
constexpr uint32_t BOUNDARY_WINDOW = 60, BEFORE_MIDNIGHT = 30, PRECISE_WINDOW = 15;
enum Source : uint8_t { Power, Counter, Estimated, Backfilled };

constexpr bool isEstimated(uint8_t source) { return source == Estimated || source == Backfilled; }

struct Bin {
  uint32_t inWh = 0, outWh = 0;
  Source source = Power;
};

struct Day {
  uint32_t start = 0;
  Bin bins[QUARTERS];
};

struct Reading {
  uint32_t stamp = 0, boundary = 0, inWh = 0, outWh = 0;
};

struct State {
  Day today, yesterday;
  Reading last;
};

constexpr uint32_t scheduledBoundary(uint32_t stamp, uint32_t nextDay) {
  if (stamp < nextDay && nextDay - stamp <= BEFORE_MIDNIGHT) return nextDay;
  return stamp % QUARTER < BOUNDARY_WINDOW ? stamp - stamp % QUARTER : 0;
}

constexpr bool withinPrecision(uint32_t stamp, uint32_t boundary) {
  const auto error = stamp > boundary ? stamp - boundary : boundary - stamp;
  return error <= PRECISE_WINDOW;
}

constexpr bool observe(State& state, uint32_t day, uint32_t end, const Reading& reading) {
  if (!day || reading.stamp < day || reading.stamp >= end || reading.boundary < day ||
      reading.boundary > end || (reading.boundary - day) % QUARTER || (end - day) / QUARTER > QUARTERS)
    return false;
  if (state.today.start > day) return false;
  if (state.today.start != day) {
    const auto age = day - state.today.start;
    const bool continuing = state.today.start && age >= 23 * 3600 && age <= 25 * 3600;
    state.yesterday = state.today;
    state.today = {};
    state.today.start = day;
    state.last = {};
    if (continuing && reading.boundary > day) {
      state.last.stamp = day;
      state.last.boundary = day;
    }
  }
  auto previous = state.last;
  if (reading.boundary <= previous.boundary || reading.stamp <= previous.stamp) return false;
  state.last = reading;
  // The documented day counters start at zero. Readings at midnight anchor that baseline.
  if (reading.boundary == day) {
    state.last.stamp = day;
    state.last.inWh = state.last.outWh = 0;
    return true;
  }
  if (!previous.boundary || reading.inWh < previous.inWh || reading.outWh < previous.outWh) return true;
  const auto inWh = reading.inWh - previous.inWh;
  const auto outWh = reading.outWh - previous.outWh;
  const auto seconds = reading.stamp - previous.stamp;
  // Reject counter resets and implausible jumps without attributing them to battery operation.
  const auto maxWh = uint64_t(seconds) * 16000 / 3600 + 30;
  if (inWh > maxWh || outWh > maxWh) return true;
  const auto first = (previous.boundary - day) / QUARTER;
  const auto count = (reading.boundary - previous.boundary) / QUARTER;
  const auto source = count > 1 || !withinPrecision(previous.stamp, previous.boundary) ||
      !withinPrecision(reading.stamp, reading.boundary) ? Estimated : Counter;
  for (uint32_t i = 0; i < count; ++i) {
    auto& bin = state.today.bins[first + i];
    bin.inWh = uint64_t(inWh) * (i + 1) / count - uint64_t(inWh) * i / count;
    bin.outWh = uint64_t(outWh) * (i + 1) / count - uint64_t(outWh) * i / count;
    bin.source = source;
  }
  return true;
}

}  // namespace BatteryQuarterCounters
