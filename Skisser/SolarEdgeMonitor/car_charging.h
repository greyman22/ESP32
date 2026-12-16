#pragma once

#include <math.h>
#include <stdint.h>

namespace CarCharging {

struct Power {
  double grid = 0;
  double phase[3] = {NAN, NAN, NAN};
};

struct Indication {
  Indication(double watts = 0, int phase = 0) : watts(watts), phase(phase) {}
  double watts;
  int phase;  // 0 means detected from total grid power.
};

class Detector {
 public:
  Indication observe(const Power& power, uint32_t now, uint32_t maxGap) {
    if (!hasPrevious || now - previousAt >= maxGap) {
      active = {};
      pending = {};
    } else {
      const int direction = active.watts ? -1 : 1;
      const auto step = findStep(baseline, power, direction);
      if (pending.watts && step.phase == pending.phase && fabs(step.watts - pending.watts) <= 800) {
        active = direction > 0 ? pending : Indication{};
        pending = {};
      } else {
        pending = findStep(previous, power, direction);
        if (active.phase && pending.phase && active.phase != pending.phase) pending = {};
        baseline = previous;
      }
    }
    previous = power;
    previousAt = now;
    hasPrevious = true;
    return active;
  }

 private:
  static bool looksLikeCharging(double watts) { return watts >= 5000 && watts <= 6200; }

  static Indication findStep(const Power& before, const Power& after, int direction) {
    double delta[3];
    for (int i = 0; i < 3; ++i) delta[i] = after.phase[i] - before.phase[i];
    if (!isfinite(delta[0]) || !isfinite(delta[1]) || !isfinite(delta[2])) {
      const double watts = direction * (after.grid - before.grid);
      return looksLikeCharging(watts) ? Indication{watts, 0} : Indication{};
    }
    for (int i = 0; i < 3; ++i) {
      const double watts = direction * delta[i];
      if (looksLikeCharging(watts) && fabs(delta[(i + 1) % 3]) <= 1000 && fabs(delta[(i + 2) % 3]) <= 1000)
        return {watts, i + 1};
    }
    return {};
  }

  bool hasPrevious = false;
  uint32_t previousAt = 0;
  Power previous, baseline;
  Indication pending, active;
};

}  // namespace CarCharging
