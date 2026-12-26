#pragma once

#include <math.h>
#include <stdint.h>

namespace CarCharging {

struct Power {
  double phase[3] = {NAN, NAN, NAN};
};

struct Indication {
  Indication(double watts = 0, int phase = 0, bool manual = false) : watts(watts), phase(phase), manual(manual) {}
  double watts;
  int phase;  // 1 to 3 when detected.
  bool manual;
};

constexpr double MANUAL_WATTS = 2700;  // Approximate step measured during the Kia test.
constexpr uint32_t MAX_SESSION_SECONDS = 6 * 60 * 60;

class Detector {
 public:
  Indication setManual(bool on, uint32_t now) {
    pending = {};
    if (!on) active = {};
    else if (!active.watts) {
      active = {MANUAL_WATTS, 0, true};
      activeSince = now;
    }
    else active.manual = true;
    return active;
  }

  bool expire(uint32_t now) {
    if (!active.watts || now - activeSince < MAX_SESSION_SECONDS * 1000) return false;
    active = {};
    pending = {};
    hasPrevious = false;
    transitionDelay = 0;
    return true;
  }

  void restore(Indication indication, const Power& power, uint32_t now, uint32_t elapsedSeconds) {
    active = indication;
    activeSince = now - elapsedSeconds * 1000;
    pending = {};
    previous = power;
    previousAt = now;
    hasPrevious = true;
  }

  static bool matchesPhasePower(double before, double after) {
    return fabs(after - before) <= STEP_TOLERANCE;
  }

  Indication observe(const Power& power, uint32_t now, uint32_t maxGap) {
    transitionDelay = 0;
    if (!hasPrevious || now - previousAt >= maxGap) {
      if (!active.manual) active = {};
      pending = {};
    } else {
      const int direction = active.watts ? -1 : 1;
      if (pending.phase && persists(power, direction)) {
        if (now - pendingAt >= (direction > 0 ? 60000u : 15000u)) {
          active = direction > 0 ? pending : Indication{};
          if (direction > 0) activeSince = pendingAt;
          transitionDelay = (now - pendingAt) / 1000;
          pending = {};
        }
      } else {
        pending = findStep(previous, power, active);
        pendingAt = now;
        baseline = previous;
      }
    }
    previous = power;
    previousAt = now;
    hasPrevious = true;
    return active;
  }
  uint32_t delaySeconds() const { return transitionDelay; }
  bool pendingStop() const { return active.watts && pending.phase; }

 private:
  // Kia test on 2026-12-16: L1 median 44 W before, 2706 W during, 108 W after.
  // The same charger limit is assumed for the second car. Detection works on any phase.
  static constexpr double MIN_STEP = 2100;
  static constexpr double MAX_STEP = 3300;
  static constexpr double STEP_TOLERANCE = 550;

  bool persists(const Power& power, int direction) const {
    const unsigned phase = pending.phase - 1;
    const double watts = direction * (power.phase[phase] - baseline.phase[phase]);
    return fabs(watts - pending.watts) <= STEP_TOLERANCE;
  }

  static Indication findStep(const Power& before, const Power& after, const Indication& active) {
    if (active.phase) {
      const unsigned phase = active.phase - 1;
      const double watts = before.phase[phase] - after.phase[phase];
      return fabs(watts - active.watts) <= STEP_TOLERANCE ? Indication{watts, active.phase} : Indication{};
    }

    double delta[3];
    for (int i = 0; i < 3; ++i) delta[i] = after.phase[i] - before.phase[i];
    if (!isfinite(delta[0]) || !isfinite(delta[1]) || !isfinite(delta[2])) return {};
    for (int i = 0; i < 3; ++i) {
      const double watts = active.watts ? -delta[i] : delta[i];
      const double otherPhase = fmax(fabs(delta[(i + 1) % 3]), fabs(delta[(i + 2) % 3]));
      const bool matches = active.watts ? fabs(watts - active.watts) <= STEP_TOLERANCE :
          watts >= MIN_STEP && watts <= MAX_STEP;
      if (matches && otherPhase <= watts / 2)
        return {watts, i + 1};
    }
    return {};
  }

  bool hasPrevious = false;
  uint32_t previousAt = 0, pendingAt = 0, activeSince = 0, transitionDelay = 0;
  Power previous, baseline;
  Indication pending, active;
};

}  // namespace CarCharging
