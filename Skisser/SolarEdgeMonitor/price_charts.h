#pragma once

#include "spot_prices.h"

namespace Dashboard {

inline String priceLabel(float price) {
  if (!isfinite(price)) return "–";
  String label(price, 2);
  label.replace('.', ',');
  return label;
}

inline String priceGauge(time_t now) {
  constexpr auto quarter = EnergyHistory::QUARTER_SECONDS;
  const auto current = now - now % quarter;
  float prices[9], low = 0, high = 0;
  uint32_t cachedDay = 0;
  bool stored = false;
  SpotPrices::Snapshot cache = {};
  for (int i = 0; i < 9; ++i) {
    const time_t stamp = current + (i - 4) * int(quarter);
    const auto day = EnergyHistory::midnight(stamp);
    if (day != cachedDay) {
      cache = {};
      SpotPrices::snapshotForDay(day, cache);
      cachedDay = day;
    }
    const float price = prices[i] = SpotPrices::priceAt(cache, stamp);
    if (i == 4 && isfinite(price)) stored = SpotPrices::state(cache, now) == ForecastData::Stored;
    if (isfinite(price)) {
      low = fminf(low, price);
      high = fmaxf(high, price);
    }
  }
  if (high == low) high = 1;
  const auto y = [=](float price) { return 27 - (price - low) * 22 / (high - low); };
  String html;
  html.reserve(740);
  html += "<svg viewBox='0 0 90 32' role='img' aria-label='Spotpris fyra kvartar före och efter nu'>";
  html += "<rect class='price-tray' x='1' y='1' width='88' height='30' rx='5'/>";
  html += "<path class='price-zero' d='M4 " + String(y(0), 1) + "H86'/>";
  for (int i = 0; i < 9; ++i) {
    const int x = 7 + 9 * i;
    if (isfinite(prices[i])) {
      const auto top = fminf(y(0), y(prices[i]));
      const auto height = fmaxf(1, fabsf(y(prices[i]) - y(0)));
      html += i == 4 ? "<rect class='price-now'" : "<rect class='price-bar'";
      html += " x='" + String(x - 3) + "' y='" + String(top, 1) + "' width='6' height='" + String(height, 1) + "'/>";
    } else {
      html += "<circle class='price-gap' cx='" + String(x) + "' cy='16' r='1'/>";
    }
  }
  html += "</svg><small title='Aktuellt spotpris'>" + priceLabel(prices[4]) + "&nbsp;kr/kWh";
  if (stored) html += '*';
  html += "</small>";
  return html;
}

inline String priceChart(uint32_t day, time_t now, bool tomorrow) {
  SpotPrices::Snapshot prices;
  if (!SpotPrices::snapshotForDay(day, prices) || !prices.count) {
    return tomorrow ? "<p>Morgondagens spotpriser är ännu inte tillgängliga.</p>"
                    : "<p>Hämtar dagens spotpriser …</p>";
  }
  constexpr auto quarter = EnergyHistory::QUARTER_SECONDS;
  const unsigned slots = (EnergyHistory::nextMidnight(day) - day) / quarter;
  if (!slots || slots > EnergyHistory::QUARTERS) return "";
  float low = 0, high = 0;
  for (unsigned i = 0; i < slots; ++i) {
    if (!isfinite(prices.prices[i])) continue;
    low = fminf(low, prices.prices[i]);
    high = fmaxf(high, prices.prices[i]);
  }
  if (high == low) high = 1;
  const auto y = [=](float price) { return 108 - (price - low) * 96 / (high - low); };
  const auto x = [=](unsigned i) { return 43 + 258.f * i / slots; };
  String html;
  html.reserve(3000);
  html += "<figure class='energy-chart price-chart'><figcaption>Spotpris SE3 · kr/kWh";
  const bool stored = SpotPrices::state(prices, now) == ForecastData::Stored;
  if (stored) html += '*';
  html += "</figcaption>";
  html += "<svg viewBox='0 0 314 130' role='img' aria-label='Spotpris per kvart'>";
  const auto axis = [&](float price, const char* style) {
    const String pos(y(price), 1);
    html += "<path class='" + String(style) + "' d='M43 " + pos + "H301'/>";
    html += "<text x='39' y='" + String(y(price) + 3, 1) + "' text-anchor='end'>" + priceLabel(price) + "</text>";
  };
  axis(0, "price-zero");
  if (low < 0) axis(low, "energy-axis");
  if (high > 0) axis(high, "energy-axis");
  if (low == 0 || high == 0) axis((low + high) / 2, "energy-axis");
  String bars, active, values;
  bars.reserve(slots * 18);
  values.reserve(slots * 65);
  for (unsigned i = 0; i < slots; ++i) {
    const time_t stamp = day + i * quarter;
    tm local = {};
    char label[16] = {};
    localtime_r(&stamp, &local);
    if (local.tm_min == 0 && local.tm_hour % 6 == 0) {
      html += "<text text-anchor='middle' x='" + String(x(i), 1) + "' y='123'>";
      if (local.tm_hour < 10) html += '0';
      html += local.tm_hour;
      html += "</text>";
    }
    const float price = prices.prices[i];
    const bool current = !tomorrow && stamp <= now && now < stamp + quarter;
    strftime(label, sizeof(label), slots == 100 && local.tm_hour == 2 ? "%H:%M %Z" : "%H:%M", &local);
    values += current ? "<div class='current' aria-current='time'><dt>" : "<div><dt>";
    values += String(label) + "</dt><dd>" + priceLabel(price) + "</dd></div>";
    if (!isfinite(price)) continue;
    auto& path = current ? active : bars;
    path += "M" + String(x(i) + 129.f / slots, 1) + " " + String(y(0), 1) + "v" +
        String(price == 0 ? -1.f : y(price) - y(0), 1);
  }
  const String width(245.f / slots, 2);
  html += "<path class='price-bars' stroke-width='" + width + "' d='" + bars + "'/>";
  if (!active.isEmpty()) html += "<path class='price-current' stroke-width='" + width + "' d='" + active + "'/>";
  html += "<text x='301' y='123' text-anchor='middle'>24</text></svg>";
  html += "<dl class='price-values' aria-label='Spotpris per kvart i kronor per kWh'>" + values + "</dl>";
  if (prices.count < slots) html += "<small>Vissa kvartspriser saknas.</small>";
  if (stored) html += "<small>* Sparade prisuppgifter.</small>";
  return html + "</figure>";
}

}  // namespace Dashboard
