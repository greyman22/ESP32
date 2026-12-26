#pragma once

#include "energy_history.h"

namespace BatteryGapCorrections {

struct Gap {
  uint32_t day;
  uint8_t quarter;
  uint16_t watts;
};

// 19 and 20 December 2026, Swedish local dates. The discharge schedule and the
// neighbouring complete quarters identify the direction and estimated power.
constexpr uint32_t DEC_19 = 1797634800, DEC_20 = 1797721200;
constexpr Gap gaps[] = {
    {DEC_19, 64, 3184}, {DEC_19, 66, 2550}, {DEC_19, 67, 2550},
    {DEC_19, 69, 3070}, {DEC_19, 72, 3034},
    {DEC_20, 65, 3218}, {DEC_20, 72, 3490}, {DEC_20, 74, 3148},
    {DEC_20, 76, 2768},
};

constexpr bool completeDischarge(uint32_t day, unsigned quarter, EnergyHistory::Bin& bin) {
  if ((day != DEC_19 && day != DEC_20) || bin.secondSeconds >= EnergyHistory::QUARTER_SECONDS ||
      bin.first > 0) return false;
  for (const auto& gap : gaps) {
    if (gap.day != day || gap.quarter != quarter) continue;
    const auto missing = EnergyHistory::QUARTER_SECONDS - bin.secondSeconds;
    bin.second += gap.watts * missing / 3600.f;
    bin.secondSeconds = EnergyHistory::QUARTER_SECONDS;
    return true;
  }
  return false;
}

}  // namespace BatteryGapCorrections
