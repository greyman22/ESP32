#pragma once

// Read-only projection of already collected ESP32 measurements. No polling here.
namespace BadgerData {
inline void number(String& json, double value) {
  json += isfinite(value) ? String(value, 0) : String("null");
}

inline void prices(String& json, const SpotPrices::Snapshot& source, uint32_t today) {
  // Use 24 local-clock bins even on a 23/25-hour day. Repeated hours are averaged;
  // a skipped/missing hour is null. Statistics use the original quarter prices.
  double sum[24] = {};
  unsigned samples[24] = {}, expected[24] = {};
  double minimum = INFINITY, maximum = -INFINITY, total = 0;
  unsigned seen = 0, count = 0;
  if (today && source.start == today) {
    count = (EnergyHistory::nextMidnight(today) - today) / EnergyHistory::QUARTER_SECONDS;
    if (count > EnergyHistory::QUARTERS) count = 0;
    for (unsigned i = 0; i < count; ++i) {
      const time_t stamp = time_t(today) + i * EnergyHistory::QUARTER_SECONDS;
      tm local = {};
      if (!localtime_r(&stamp, &local) || local.tm_hour < 0 || local.tm_hour > 23) continue;
      const unsigned hour = local.tm_hour;
      ++expected[hour];
      const double price = source.prices[i] * 100.0; // SEK/kWh -> ore/kWh, spot only
      if (!isfinite(price)) continue;
      sum[hour] += price;
      ++samples[hour];
      total += price;
      ++seen;
      minimum = fmin(minimum, price);
      maximum = fmax(maximum, price);
    }
  }
  json += ",\"price_hourly\":[";
  for (unsigned h = 0; h < 24; ++h) {
    if (h) json += ',';
    number(json, samples[h] && samples[h] == expected[h] ? sum[h] / samples[h] : NAN);
  }
  const bool complete = count && seen == count;
  json += "],\"price_min\":"; number(json, complete ? minimum : NAN);
  json += ",\"price_mean\":"; number(json, complete ? total / seen : NAN);
  json += ",\"price_max\":"; number(json, complete ? maximum : NAN);
  json += ",\"price_partial\":"; json += complete ? "false" : "true";
}

// Day totals share the same source and balance formula as the ESP32 daily overview.
inline void daily(String& json, const SolarHistory::Snapshot& solar, const EnergyHistory::View& grid,
                  const EnergyHistory::View& battery, uint32_t today, time_t now) {
  Dashboard::OverviewCell cells[Dashboard::MetricCount];
  static CarChargeHistory::Journal car;
  bool carStorageError = false;
  double batteryIn = NAN, batteryOut = NAN;
  bool batteryInPartial = false, batteryOutPartial = false;
  if (today && now >= today) {
    CarChargeHistory::snapshot(car, carStorageError);
    const bool hasSolar = solar.day == SolarHistory::calendarDay(today);
    const bool hasGrid = grid.today.start == today;
    const bool hasBattery = battery.today.start == today;
    const auto& batteryDay = battery.days[EnergyHistory::DAYS - 1];
    Dashboard::overviewEnergy(cells, hasSolar, hasGrid, hasBattery,
        solar.days[SolarHistory::DAYS - 1], grid.days[EnergyHistory::DAYS - 1], batteryDay, car, today, uint32_t(now));
    if (hasBattery && batteryDay.seconds) { batteryIn = batteryDay.first; batteryInPartial = batteryDay.seconds + 60 < now - today; }
    if (hasBattery && batteryDay.secondSeconds) { batteryOut = batteryDay.second; batteryOutPartial = batteryDay.secondSeconds + 60 < now - today; }
  }
  const char* names[] = {"solar_day_wh", "grid_in_day_wh", "grid_out_day_wh", "battery_in_day_wh", "battery_out_day_wh", "car_day_wh", "house_day_wh"};
  const double values[] = {cells[Dashboard::SolarProduction].value, cells[Dashboard::GridImport].value,
      cells[Dashboard::GridExport].value, batteryIn, batteryOut, cells[Dashboard::CarDemand].value, cells[Dashboard::HouseDemand].value};
  const bool partial[] = {cells[Dashboard::SolarProduction].partial, cells[Dashboard::GridImport].partial,
      cells[Dashboard::GridExport].partial, batteryInPartial, batteryOutPartial,
      cells[Dashboard::CarDemand].partial || carStorageError, cells[Dashboard::HouseDemand].partial || carStorageError};
  for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
    json += ",\""; json += names[i]; json += "\":"; number(json, values[i]);
  }
  json += ",\"day_partial\":[";
  bool first = true;
  for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
    if (!partial[i] || !isfinite(values[i])) continue;
    if (!first) json += ',';
    first = false;
    json += '"'; json += names[i]; json += '"';
  }
  json += ']';
}

inline String json(double solar, const P1Meter::Reading& grid, const EnergyHistory::View& battery,
                   const SpotPrices::Snapshot& spot, uint32_t today, time_t now, bool emulated,
                   const SolarHistory::Snapshot& solarHistory, const EnergyHistory::View& gridEnergy) {
  const bool gridFresh = grid.available && !grid.stale && isfinite(grid.watts);
  const double gridW = gridFresh ? grid.watts : NAN;
  const double car = gridFresh || grid.carCharging.manual ? grid.carCharging.watts : NAN;
  const double total = Dashboard::houseBalance(solar, battery.watts, gridW);
  const double house = isfinite(total) && round(total) >= 0 && isfinite(car) ? fmax(0.0, total - car) : NAN;
  String result;
  result.reserve(700);
  result = "{\"schema\":1,\"simulated\":";
  result += emulated ? "true" : "false";
  result += ",\"timestamp\":"; number(result, now >= EnergyHistory::VALID_CLOCK ? double(now) : NAN);
  result += ",\"solar_w\":"; number(result, solar);
  result += ",\"grid_w\":"; number(result, gridW);
  result += ",\"battery_w\":"; number(result, battery.watts);
  result += ",\"battery_soc\":"; number(result, battery.batterySoc);
  result += ",\"car_w\":"; number(result, car);
  result += ",\"house_w\":"; number(result, house);
  prices(result, spot, today);
  daily(result, solarHistory, gridEnergy, battery, today, now);
  result += '}';
  return result;
}
} // namespace BadgerData
