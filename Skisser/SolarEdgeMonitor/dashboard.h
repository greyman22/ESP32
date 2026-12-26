#pragma once

#include <Arduino.h>
#include <math.h>
#include "news.h"
#include "p1_meter.h"
#include "solar_history.h"
#include "energy_charts.h"
#include "price_charts.h"
#include "quarter_archive.h"

namespace Dashboard {

inline String wholeNumber(double number) {
  if (!isfinite(number)) return "—";
  String digits(number, 0);
  const int first = digits.startsWith("-") ? 1 : 0;
  for (int position = int(digits.length()) - 3; position > first; position -= 3) {
    digits = digits.substring(0, position) + "&nbsp;" + digits.substring(position);
  }
  return digits;
}

inline String kwh(double number) {
  if (!isfinite(number)) return "—";
  String label(number, 1);
  label.replace('.', ',');
  return label;
}

inline String gridSummary(const P1Meter::Reading& grid) {
  if (!grid.available) return grid.stale ? "Mätaren svarar inte" : "Väntar på mätdata";
  const double watts = round(grid.watts);
  String label = "<strong>" + wholeNumber(fabs(watts)) + "&nbsp;W</strong>";
  if (watts != 0) label += watts < 0 ? " ut till nätet" : " från nätet";
  if (grid.stale) label += "<small class=\"grid-stale\">Inaktuellt värde</small>";
  if (grid.simulated) label += "<small>Simulerat</small>";
  return label;
}

inline String gridTotals(const P1Meter::Reading& grid) {
  if (!grid.available) return "<p>Mätarställning saknas.</p>";
  String imported(grid.imported, 3);
  String exported(grid.exported, 3);
  imported.replace('.', ',');
  exported.replace('.', ',');
  return "<table><tr><th>Totalt från nätet</th><td>" + imported
      + "&nbsp;kWh</td></tr><tr><th>Totalt ut till nätet</th><td>" + exported + "&nbsp;kWh</td></tr></table>";
}

inline String carChargingIcon(const CarCharging::Indication& charging, bool fresh) {
  const bool active = charging.watts > 0;
  String label = "Ingen billaddning upptäckt";
  if (charging.manual) label = "Billaddning manuellt på";
  else if (!fresh) label = "Billaddning · mätdata saknas";
  else if (active) label = "Trolig billaddning på L" + String(charging.phase);
  if (active) label += " · " + kwh(charging.watts / 1000) + " kW";
  String icon = active ? "<span class='charge-symbol charging' role='img' title='" :
      "<span class='charge-symbol waiting' role='img' title='";
  return icon + label + "' aria-label='" + label + "'>&#9889;&#65038;</span>";
}

inline String dataIcon(const char* symbol, const char* name, ForecastData::State state,
                       const char* missing = " · saknas") {
  const String label = String(name) + (state == ForecastData::Stored ? " · sparade uppgifter" :
      state == ForecastData::Fresh ? " · tillgängligt" : missing);
  String html = "<span class='house-data-icon";
  if (state == ForecastData::Stored) html += " stored";
  else if (state == ForecastData::Fresh) html += " ready";
  html += "' role='img' data-source='" + String(name) + "' title='" + label + "' aria-label='" + label + "'>";
  html += symbol;
  return html + "</span>";
}

inline String solarToday(const SolarHistory::Snapshot& energy) {
  const auto today = energy.days[SolarHistory::DAYS - 1];
  if (!energy.day || !isfinite(today.kwh)) return "Idag —";
  const String production = today.kwh < 1 ? wholeNumber(today.kwh * 1000) + "&nbsp;Wh" :
      kwh(today.kwh) + "&nbsp;kWh";
  return "Idag " + production + (today.partial ? "*" : "");
}

inline String solarGauge(double watts) {
  const double maxWatts = 10000;
  const bool available = isfinite(watts);
  const double level = available ? fmin(maxWatts, fmax(0.0, watts)) / maxWatts : 0;
  const String label = available ? "Soleffekt " + wholeNumber(watts) + " W, skala upp till 10 kW" :
      String("Soleffekt saknas");
  String html = "<svg viewBox='0 0 96 53' role='img' aria-label='" + label + "'>";
  html += "<rect class='solar-gauge-tray' x='5' y='4' width='86' height='40' rx='4'/>";
  if (level > 0) {
    const double height = level * 38;
    html += "<rect class='solar-gauge-fill' x='6' y='" + String(43 - height, 2) +
        "' width='84' height='" + String(height, 2) + "' rx='2'/>";
  }
  html += "<path class='solar-gauge-lines' d='M48 4V44M5 12H91M5 20H91M5 28H91M5 36H91M48 44V49M35 49H61'/></svg>";
  return html;
}

inline String batterySummary(const EnergyHistory::View& view) {
  String label;
  if (!isfinite(view.watts)) label = view.today.start ? "Effekt saknas" : "Väntar på batteridata";
  else {
    label = "<strong>" + wholeNumber(fabs(view.watts)) + "&nbsp;W</strong>";
    if (view.watts != 0) label += view.watts > 0 ? " laddning" : " urladdning";
  }
  if (view.simulated) label += "<small>Testdata</small>";
  return label;
}

inline String batteryGauge(const EnergyHistory::View& view) {
  const bool available = isfinite(view.batterySoc);
  const String percent = available ? wholeNumber(view.batterySoc) + " %" : String("—");
  const String label = available ? "Laddningsnivå " + percent : String("Laddningsnivå saknas");
  String html = "<svg viewBox='0 0 96 34' role='img' aria-label='" + label + "'>";
  html += "<rect class='battery-gauge-tray' x='4' y='3' width='82' height='28' rx='5'/>";
  html += "<path class='battery-gauge-tip' d='M86 11H91V23H86'/>";
  if (available && view.batterySoc > 0)
    html += "<rect class='battery-gauge-fill' x='7' y='6' width='" + String(view.batterySoc * .76, 2) + "' height='22' rx='3'/>";
  html += "<text class='battery-gauge-percent' x='45' y='21'>" + percent + "</text></svg>";
  if (isfinite(view.batteryStoredKwh))
    html += "<small title='Uppskattad lagrad energi'>≈ " + kwh(view.batteryStoredKwh) + "&nbsp;kWh</small>";
  else if (available) html += "<small title='Lagrad energi saknas'>— kWh</small>";
  else html += "<small>Nivå saknas</small>";
  return html;
}

inline double houseBalance(double solar, double battery, double grid) {
  // P1 is positive for import. Battery power is positive while charging.
  return solar + grid - battery;
}

inline String flowWatts(double watts) {
  return isfinite(watts) ? wholeNumber(fabs(watts)) + "&nbsp;W" : "—";
}

inline String flowConnection(const char* label, const char* path, int x, int y, double towardHouse) {
  const bool measured = isfinite(towardHouse);
  const double watts = round(towardHouse);
  const char* direction = !measured ? "unknown" : watts > 0 ? "inward" : watts < 0 ? "outward" : "idle";
  String html = "<g class='flow-route " + String(direction) + "'><title>" + label;
  html += " · " + flowWatts(towardHouse);
  if (measured && watts != 0) html += watts > 0 ? " mot huset" : " från huset";
  html += "</title><path class='flow-wire' d='" + String(path) + "'/><path class='flow-motion' d='" + path + "'/>";
  html += "<rect class='flow-value' x='" + String(x - 31) + "' y='" + String(y - 12) + "' width='62' height='18' rx='5'/>";
  html += "<text class='flow-watts' x='" + String(x) + "' y='" + String(y + 1) + "'>" + flowWatts(towardHouse) + "</text></g>";
  return html;
}

inline String powerFlow(double solar, double battery, const P1Meter::Reading& grid, const CarCharging::Indication& charging) {
  const double gridWatts = grid.available && !grid.stale ? grid.watts : NAN;
  const double total = houseBalance(solar, battery, gridWatts);
  const bool balanced = isfinite(total) && round(total) >= 0;
  String html = R"SVG(<svg class="flow-diagram" viewBox="0 0 336 150" role="img" aria-labelledby="flow-title">
<title id="flow-title">Effektflöde mellan solpaneler, batteri, hus och elnät</title>
<defs><marker id="flow-arrow" markerWidth="7" markerHeight="7" refX="5" refY="3" orient="auto-start-reverse"><path d="M1 1L5 3 1 5" fill="none" stroke="#dcf6e5" stroke-width="1.25"/></marker></defs>
)SVG";
  html += flowConnection("Solpaneler", "M45 31H105Q118 31 123 46L133 65", 82, 24, solar);
  html += flowConnection("Batteri", "M45 117H105Q118 117 123 103L133 84", 82, 110, -battery);
  html += flowConnection("Elnät", "M291 31H231Q218 31 213 46L203 65", 254, 24, gridWatts);
  constexpr auto carPath = "M291 117H231Q218 117 213 103L203 84";
  const bool carActive = charging.watts > 0;
  if (carActive) html += flowConnection("Billaddning, uppskattad effekt", carPath, 254, 110, -charging.watts);
  else html += "<path class='flow-wire flow-car-wire' d='" + String(carPath) + "'/>";
  html += R"SVG(<g class="flow-node" transform="translate(24 31)"><circle r="17"/><path d="M-9-6H9L11 5H-11ZM-3-6L-4 5M3-6L4 5M-10-.5H10M0 5V9M-6 9H6"/><text y="30">Solpaneler</text></g>
<g class="flow-node" transform="translate(24 117)"><circle r="17"/><rect x="-10" y="-6" width="18" height="12" rx="2"/><path d="M8-2H11V2H8M-5 0H3M-1-3V3"/><text y="30">Batteri</text></g>
<g class="flow-node" transform="translate(312 31)"><circle r="17"/><path d="M-8 9L-3-9H3L8 9M-6-4H6M-8 1H8M-5 0L6 7M5 0L-6 7"/><text y="30">Elnät</text></g>
)SVG";
  html += carActive ? "<g class='flow-node flow-car-active'" : "<g class='flow-node flow-car'";
  html += R"SVG( transform="translate(312 117)"><circle r="17"/><path d="M-10 4V0L-7-2L-5-6H5L7-2L10 0V4ZM-7-2H7M-7 4V7M7 4V7"/><text y="30">Bil</text></g>
<rect class="flow-home" x="133" y="46" width="70" height="59" rx="12"/>
<g class="flow-house" transform="translate(168 66)"><path d="M-10 0L0-9 10 0M-7-2V8H7V-2M-2 8V2H2V8"/></g>
<text class="flow-total" x="168" y="94">)SVG";
  html += flowWatts(balanced ? round(fmax(0.0, total - charging.watts)) : NAN);
  html += "</text></svg>";
  if (!balanced) html += isfinite(total) ? "<small>Effektvärdena går inte ihop just nu.</small>" :
      "<small>Husets effekt visas när alla tre mätvärden finns.</small>";
  return html;
}

inline String chargingControls(bool active) {
  const char* names[] = {"På", "Av"};
  const char* modes[] = {"on", "off"};
  String html;
  for (int i = 0; i < 2; ++i) {
    html += "<button type='button' data-charging-mode='" + String(modes[i]) + "' aria-pressed='" +
        (active == (i == 0) ? "true" : "false") + "'>" + names[i] + "</button>";
  }
  return html;
}

inline String solarPower(double watts) {
  if (!isfinite(watts)) return "—";
  return wholeNumber(watts) + "&nbsp;W";
}

enum OverviewMetric { SolarProduction, GridImport, GridExport, CarDemand, HouseDemand, MeanTemperature, GridCost, GridIncome, BatteryNet, MetricCount };

struct OverviewCell {
  OverviewCell(double value = NAN, bool partial = false) : value(value), partial(partial) {}
  double value;
  bool partial;
};

struct OverviewDay {
  uint32_t start = 0;
  OverviewCell cells[MetricCount];
};

constexpr int OVERVIEW_DAYS = EnergyHistory::OVERVIEW_PAST_DAYS + 1;

// Shared by the daily dashboard and the compact Badger projection.
inline void overviewEnergy(OverviewCell (&cells)[MetricCount], bool hasSolar, bool hasGrid, bool hasBattery,
                           const SolarHistory::Energy& solarDay, const EnergyHistory::Bin& gridDay,
                           const EnergyHistory::Bin& batteryDay, const CarChargeHistory::Journal& car,
                           uint32_t start, uint32_t end) {
  const uint32_t elapsed = end - start;
  if (hasSolar && isfinite(solarDay.kwh)) cells[SolarProduction] = {solarDay.kwh * 1000, solarDay.partial};
  if (hasGrid && gridDay.seconds) cells[GridImport] = {gridDay.first, gridDay.seconds + 60 < elapsed};
  if (hasGrid && gridDay.secondSeconds) cells[GridExport] = {gridDay.second, gridDay.secondSeconds + 60 < elapsed};
  bool carPartial = false;
  const double carWh = CarChargeHistory::dayWh(car, start, end, carPartial);
  if (carWh > 0 || (car.since && car.since < end)) {
    cells[CarDemand] = {carWh, carPartial};
  }
  if (hasBattery && batteryDay.seconds && batteryDay.secondSeconds) {
    const auto demand = houseBalance(cells[SolarProduction].value, batteryDay.first - batteryDay.second,
                                     cells[GridImport].value - cells[GridExport].value) - carWh;
    if (isfinite(demand) && demand >= 0) {
      cells[HouseDemand] = {demand, cells[SolarProduction].partial || cells[GridImport].partial ||
          cells[GridExport].partial || (isfinite(cells[CarDemand].value) && carPartial) ||
          min(batteryDay.seconds, batteryDay.secondSeconds) + 60 < elapsed};
    }
  }
}

inline void overviewDays(OverviewDay (&days)[OVERVIEW_DAYS], const SolarHistory::Snapshot& solar,
                         const EnergyHistory::View& grid, const EnergyHistory::View& battery,
                         const SpotPrices::Value& gridToday, const SpotPrices::Value& batteryToday,
                         const CarChargeHistory::Journal& car, time_t now) {
  const auto today = EnergyHistory::midnight(now);
  if (!today) return;
  const bool hasSolar = solar.day == SolarHistory::calendarDay(today);
  const bool hasGrid = grid.today.start == today;
  const bool hasBattery = battery.today.start == today;
  uint32_t start = today;
  for (int i = OVERVIEW_DAYS - 1; i >= 0; --i) {
    const bool current = i == OVERVIEW_DAYS - 1;
    const uint32_t end = current ? now : EnergyHistory::nextMidnight(start);
    const uint32_t elapsed = end - start;
    const int index = EnergyHistory::DAYS - OVERVIEW_DAYS + i;
    const auto& solarDay = solar.days[SolarHistory::DAYS - OVERVIEW_DAYS + i];
    const auto& gridDay = grid.days[index];
    const auto& batteryDay = battery.days[index];
    auto& cells = days[i].cells;
    days[i].start = start;
    overviewEnergy(cells, hasSolar, hasGrid, hasBattery, solarDay, gridDay, batteryDay, car, start, end);
    const auto temp = QuarterArchive::temperatureAverage(start, now);
    if (temp.hours) cells[MeanTemperature] = {temp.degrees, temp.hours < temp.expected};
    if (hasGrid) {
      const auto& money = current ? gridToday : grid.pastMoney[index];
      if (money.hasCost) cells[GridCost] = {money.cost, money.partial || cells[GridImport].partial};
      if (money.hasIncome) cells[GridIncome] = {money.income, money.partial || cells[GridExport].partial};
    }
    if (hasBattery) {
      const auto& money = current ? batteryToday : battery.pastMoney[index];
      if (money.hasCost && money.hasIncome) cells[BatteryNet] = {money.income - money.cost,
          money.partial || money.estimated || min(batteryDay.seconds, batteryDay.secondSeconds) + 60 < elapsed};
    }
    if (i) start = EnergyHistory::midnight(start - 1);
  }
}

inline String dailyOverview(const SolarHistory::Snapshot& solar, const EnergyHistory::View& grid,
                            const EnergyHistory::View& battery, const SpotPrices::Value& gridToday,
                            const SpotPrices::Value& batteryToday, time_t now) {
  OverviewDay days[OVERVIEW_DAYS];
  static CarChargeHistory::Journal car;
  bool storageError;
  CarChargeHistory::snapshot(car, storageError);
  overviewDays(days, solar, grid, battery, gridToday, batteryToday, car, now);
  constexpr const char* labels[MetricCount] = {"Solproduktion", "Från elnätet", "Till elnätet", "Billaddning", "Husets behov",
      "Medeltemp", "Kostnad elnät", "Intäkt elnät", "Batteri netto"};
  constexpr const char* headings[OVERVIEW_DAYS] = {"−3", "−2", "−1", "Idag"};
  String html = "<table class='overview-table' aria-label='Energi, temperatur och ekonomi per dag'><thead><tr><th scope='col'>Namn</th>";
  for (int i = 0; i < OVERVIEW_DAYS; ++i) {
    html += "<th scope='col' title='" + (days[i].start ? periodLabel(days[i].start, "%Y-%m-%d") : String()) +
        "'>" + headings[i] + "</th>";
  }
  html += "</tr></thead><tbody>";
  bool partial = false;
  for (int metric = 0; metric < MetricCount; ++metric) {
    const bool money = metric >= GridCost;
    const bool temperature = metric == MeanTemperature;
    html += "<tr class='" + String(money ? "overview-money" : temperature ? "overview-temperature" : "overview-energy") +
        "'><th scope='row'>" + labels[metric] + "</th>";
    for (const auto& day : days) {
      const auto& cell = day.cells[metric];
      html += "<td>";
      if (!isfinite(cell.value)) html += "—";
      else {
        if (money) html += kronor(cell.value);
        else if (temperature) html += QuarterArchive::temperatureText(cell.value) + "&nbsp;°C";
        else if (metric == SolarProduction) html += energyLabel(cell.value) + "&nbsp;kWh";
        else html += kwh(cell.value / 1000) + "&nbsp;kWh";
        if (cell.partial) {
          html += "<sup>*</sup>";
          partial = true;
        }
      }
      html += "</td>";
    }
    html += "</tr>";
  }
  html += "</tbody></table><small>Billaddningen uppskattas och dras av från huset när den har registrerats. "
          "För äldre dagar kan billaddning ingå i husets behov. Spotpris SE3, exkl. moms och avgifter. - saknas.";
  if (car.since && storageError) html += " Billaddningsloggen kunde inte sparas.";
  if (partial) html += " * Delvärde eller uppskattning.";
  html += "</small>";
  return html;
}

inline String carChargeTable() {
  static CarChargeHistory::Journal car;
  bool storageError;
  CarChargeHistory::snapshot(car, storageError);
  String html;
  if (storageError) html += "<p>Billaddningsloggen kunde inte sparas.</p>";
  if (!car.count && !car.active.start) return html + "<p>Inga laddtillfällen registrerade.</p>";
  html += "<table class='car-sessions'><thead><tr><th>Start</th><th>Tid</th><th>kWh</th><th>Kostnad</th></tr></thead><tbody>";
  SpotPrices::Snapshot prices = {};
  const auto append = [&](const CarChargeHistory::Session& session, bool active) {
    const auto seconds = session.end - session.start;
    uint32_t coverage = session.pricedSeconds;
    double cost = session.cost;
    if (coverage < seconds) {
      uint32_t archivedCoverage;
      double archivedCost;
      CarChargeHistory::spotCost(session, prices, QuarterArchive::fillSpotPrices, archivedCost, archivedCoverage);
      if (archivedCoverage > coverage) {
        cost = archivedCost;
        coverage = archivedCoverage;
      }
    }
    const unsigned minutes = seconds / 60;
    html += "<tr><th scope='row'>" + periodLabel(session.start, "%d/%m/%Y %H:%M") + "<small>";
    html += active ? (time(nullptr) - session.end >= CarChargeHistory::MAX_GAP
        ? "Väntar på mätdata · " : "Pågående · ") : "";
    html += session.test ? "Kia-test" : session.manual ? "Manuell" : "Automatisk";
    if (session.recovery == CarChargeHistory::Recovered) html += " · återställd";
    if (session.recovery == CarChargeHistory::Reconstructed) html += " · uppskattad fortsättning";
    if (session.partial) html += " · avbruten mätning";
    if (!active && seconds == CarCharging::MAX_SESSION_SECONDS) html += " · 6-timmarsgräns";
    html += "</small>";
    if (!active) {
      html += session.partial ? "<small>Senast loggat " : "<small>Slut cirka ";
      html += periodLabel(session.end, EnergyHistory::midnight(session.start) == EnergyHistory::midnight(session.end)
          ? "%H:%M" : "%d/%m %H:%M");
      html += "</small>";
    }
    html += "</th><td>";
    if (minutes >= 60) html += String(minutes / 60) + " t ";
    html += minutes ? String(minutes % 60) + " min" : String("&lt;1 min");
    html += "</td><td>" + energyLabel(CarChargeHistory::energyWh(session, session.start, session.end)) +
        "</td><td>";
    html += coverage ? kronor(cost) : String("–");
    if (coverage && (coverage < seconds || session.partial ||
        session.recovery == CarChargeHistory::Reconstructed)) html += '*';
    html += "</td></tr>";
  };
  if (car.active.start) append(car.active, true);
  for (unsigned i = 0; i < car.count; ++i)
    append(car.sessions[(car.next + CarChargeHistory::LIMIT - 1 - i) % CarChargeHistory::LIMIT], false);
  return html + "</tbody></table><small>Uppskattad energi × kvartens spotpris, exkl. moms och avgifter. "
      "* Delbelopp eller uppskattning. Vid avbruten mätning är sluttiden okänd. Korta avbrott kan räknas in "
      "när mätningen på samma fas tyder på fortsatt laddning.</small>";
}

inline String solarChart(const SolarHistory::Snapshot& energy) {
  double highest = 0;
  bool partial = false;
  for (const auto& day : energy.days) {
    if (!energy.day || !isfinite(day.kwh)) continue;
    if (day.kwh > highest) highest = day.kwh;
    partial |= day.partial;
  }
  String html = "<figure class=\"solar-history\"><figcaption>Producerad energi · kWh</figcaption><div class=\"solar-bars\">";
  for (int i = 0; i < SolarHistory::DAYS; ++i) {
    const auto sample = energy.days[i];
    const int ago = SolarHistory::DAYS - 1 - i;
    const bool present = energy.day && isfinite(sample.kwh);
    const unsigned height = present && highest > 0 ? unsigned(lround(sample.kwh / highest * 100)) : 0;
    const String day = ago ? "−" + String(ago) : String("Idag");
    html += "<div class=\"solar-day";
    if (sample.partial && present) html += " partial";
    if (!ago) html += " current";
    if (!present) html += " missing";
    html += "\" style=\"--bar:" + String(height) + "%\"><div class=\"plot\"><i></i></div><b>";
    html += present ? kwh(sample.kwh) : "—";
    html += "</b><span>" + day + "</span></div>";
  }
  html += "</div>";
  if (partial) html += "<small>* Gula staplar visar del av dygnet.</small>";
  html += "</figure>";
  return html;
}

inline String change24h(double first, double last) {
  if (!isfinite(first) || first <= 0 || !isfinite(last) || last <= 0) return "24 h · förändring saknas";
  const double change = last - first;
  const char* kind = change > 0 ? "gain" : change < 0 ? "loss" : "flat";
  const char* sign = change > 0 ? "+" : change < 0 ? "−" : "";
  String percent(fabs(change / first * 100), 2);
  percent.replace('.', ',');
  return String("24 h · <span class=\"") + kind + "\">" + sign + percent + "&nbsp;% · " + sign
      + wholeNumber(fabs(change)) + "&nbsp;USD</span>";
}

inline String marketChart(const double* closing, int count, int days, double latest) {
  const int begin = count - days;
  double low = HUGE_VAL, high = 0;
  int samples = 0;
  for (int i = begin; i <= count; ++i) {
    const double price = i == count ? latest : closing[i];
    if (!isfinite(price) || price <= 0) continue;
    if (price < low) low = price;
    if (price > high) high = price;
    if (i < count) ++samples;
  }
  if (samples < 2) return "<small>Kurshistorik saknas för den här perioden.</small>";

  String curve;
  curve.reserve(400);
  bool connected = false;
  for (int i = begin; i <= count; ++i) {
    const double price = i == count ? latest : closing[i];
    if (!isfinite(price) || price <= 0) {
      connected = false;
      continue;
    }
    const int x = 8 + (i - begin) * 235 / days;
    const int y = high == low ? 52 : 96 - int((price - low) * 84 / (high - low));
    curve += connected ? 'L' : 'M';
    curve += String(x);
    curve += ',';
    curve += String(y);
    connected = true;
  }
  String html = "<svg viewBox=\"0 0 320 107\" role=\"img\" aria-label=\"BTC/USD senaste " + String(days) + " dagar\">";
  html += "<path class=\"btc-grid\" d=\"M8,12H243M8,54H243M8,96H243\"/>";
  html += "<text x=\"250\" y=\"16\">" + wholeNumber(high) + "</text>";
  if (low != high) html += "<text x=\"250\" y=\"100\">" + wholeNumber(low) + "</text>";
  html += "<path class=\"btc-line\" d=\"" + curve + "\"/></svg>";
  html += "<div class=\"btc-axis\"><span>" + String(days) + " dagar sedan</span><span>Nu</span></div>";
  return html;
}

inline String newsTicker(const News::Headlines& news) {
  if (!news.count) return news.unavailable ? "Nyheter tillfälligt otillgängliga" : "Hämtar nyheter från SVT…";
  String headlines;
  unsigned durationMs = 0;
  for (unsigned i = 0; i < news.count && i < 5; ++i) {
    headlines += "<span>" + News::escapeHtml(news.items[i].title) + "</span>";
    durationMs += ((news.items[i].title.length() + 8) / 3) * 500;
  }
  durationMs = (durationMs < 14000 ? 14000 : durationMs) * 5 / 9;
  return "<span class=\"news-track\" style=\"--news-duration:" + String(durationMs)
      + "ms\"><span class=\"news-group\">" + headlines
      + "</span><span class=\"news-group\" aria-hidden=\"true\">" + headlines + "</span></span>";
}

inline String newsList(const News::Headlines& news) {
  if (!news.count) return "";
  String html;
  for (unsigned i = 0; i < news.count; ++i) {
    const auto& item = news.items[i];
    html += "<li><a target=\"_blank\" rel=\"noopener noreferrer\" href=\""
        + News::escapeHtml(item.link) + "\">" + News::escapeHtml(item.title) + "</a></li>";
  }
  return html;
}

inline String page(const String& release, const String& history, double watts,
                   const String& solar, const String& bitcoin, const String& source,
                   const String& bitcoinStatus, const String& change, const String& charts,
                   const SolarHistory::Snapshot& solarEnergy, const EnergyHistory::Day& solarDay,
                   const P1Meter::Reading& grid, const News::Headlines& news,
                   const EnergyHistory::View& gridEnergy, const EnergyHistory::View& battery,
                   const SpotPrices::Snapshot& spotPrices, bool physical, double forecast,
                   bool forecastPartial, const char* forecastMissing,
                   ForecastData::State weatherState) {
  const auto gridMoney = SpotPrices::value(gridEnergy, spotPrices);
  const auto batteryMoney = SpotPrices::batteryValue(battery, spotPrices, time(nullptr));
  const auto priceTime = SpotPrices::displayTime();
  const auto priceDay = EnergyHistory::midnight(priceTime);
  const bool gridFresh = grid.available && !grid.stale && isfinite(grid.watts);
  const bool batteryPowerAvailable = !battery.simulated && isfinite(battery.watts);
  const bool batteryReady = batteryPowerAvailable && isfinite(battery.batterySoc);
  const auto charging = gridFresh || grid.carCharging.manual ? grid.carCharging : CarCharging::Indication{};
  String html;
  html.reserve(12600);
  html = R"HTML(<!doctype html><html lang="sv"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="color-scheme" content="light"><title>Solpaneler</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f1f4ef;color:#19352e;font:16px/1.35 system-ui,sans-serif}
main{max-width:430px;margin:auto;padding:0 12px 12px}summary{cursor:pointer;list-style:none}summary::-webkit-details-marker{display:none}
summary:focus-visible{outline:2px solid #a34a15;outline-offset:2px}small{font-size:.77rem}
.release{margin:8px 0 0;font-size:.72rem;color:#3e554c}.release summary{display:flex;align-items:center;justify-content:space-between;gap:8px;min-height:32px}
.release ol{margin:0 0 7px;padding-left:22px}.release li{padding-bottom:4px}
.news{margin:8px 0;background:#fff7f5;border:1px solid #e8c8c0;border-radius:12px;color:#42251f}
.news>summary{display:flex;align-items:center;gap:8px;padding:0 10px;height:7.2vh;height:7.2svh;min-height:38.4px;max-height:50.4px;font-size:.875rem;font-weight:600}
.news-icon{position:relative;flex:none;width:16px;height:14px;border:1.5px solid #a32b23;border-radius:2px}
.news-icon:before{content:'';position:absolute;top:3px;left:2px;right:2px;height:1px;background:#a32b23;box-shadow:0 2px #a32b23,0 4px #a32b23}
.news summary:after{content:'+';color:#a32b23}.news[open] summary:after{content:'−'}
.news-window{min-width:0;overflow:hidden;white-space:nowrap;flex:1}
.news-track,.news-group{display:inline-flex;align-items:center;width:max-content}
.news-track{animation:news-scroll var(--news-duration) linear infinite}
.news-group>span:after{content:'·';margin:0 1.15em;color:#a32b23}
.news[open] .news-track{animation-play-state:paused}
@media(hover:hover){.news:hover .news-track{animation-play-state:paused}}
@keyframes news-scroll{from{transform:translateX(0)}to{transform:translateX(-50%)}}
@media(prefers-reduced-motion:reduce){.news-track{animation:none}}
.news ol{margin:0;padding:0 12px 0 31px;font-size:.875rem}
.news li{padding:7px 0;border-top:1px solid #e8c8c0}.news a{color:#792720;overflow-wrap:anywhere}
.tile{margin-top:8px;border-radius:14px}
.tile>summary{position:relative;display:flex;flex-direction:column;justify-content:center;align-items:flex-start;
gap:3px;padding:8px 32px 8px 14px;height:120px;height:clamp(116px,18svh,132px);border-radius:14px}
.tile>summary:after{content:'+';position:absolute;right:13px;top:10px}
.tile[open]>summary:after{content:'-'}
.tile h2{margin:0;font-size:.84rem;font-weight:600}
.tile-meta{font-size:.73rem;font-variant-numeric:tabular-nums}
.tile-meta:empty{display:none}.tile-meta span{display:inline-block}
.tile-detail{padding:0 12px 10px}
.flow-card{margin:8px 0;padding:10px 10px 7px;border-radius:14px;background:#153e32;color:#f1fff5}
.flow-card h2{margin:0 4px 2px;font-size:.86rem;font-weight:650}
.flow-card small{display:block;color:#d1e5d7;margin:4px 4px 0}
.house-data-status{display:flex;justify-content:center;gap:8px;margin:2px 0 0}
.house-data-icon{position:relative;display:inline-grid;place-items:center;width:25px;height:25px;border-radius:50%;
background:#52655d;color:#c0cbc4;font-size:.73rem;font-weight:650;line-height:1}
.house-data-icon.ready,.house-data-icon.stored{background:#c9ebd3;color:#193e2e}
.house-data-icon.stored::after{content:'*';position:absolute;top:-2px;right:-3px;border-radius:50%;
background:#f4cd75;color:#523300;width:11px;height:11px;line-height:13px;font-size:.76rem;text-align:center}
.house-glyph{display:block;position:relative}
.house-glyph::before,.house-glyph::after{content:'';position:absolute;display:block;background:currentColor}
.house-glyph.cloud{width:17px;height:7px;margin-top:5px;border-radius:6px;background:currentColor}
.house-glyph.cloud::before{width:9px;height:9px;left:2px;bottom:2px;border-radius:50%}
.house-glyph.cloud::after{width:7px;height:7px;right:2px;bottom:2px;border-radius:50%}
.house-glyph.sun{width:8px;height:8px;border-radius:50%;background:currentColor}
.house-glyph.sun::before{width:2px;height:2px;top:3px;left:3px;border-radius:50%;
box-shadow:0 -8px,0 8px,-8px 0,8px 0,-6px -6px,6px -6px,-6px 6px,6px 6px}
.house-glyph.battery{box-sizing:border-box;width:15px;height:10px;margin-right:2px;border:1.5px solid currentColor;border-radius:2px}
.house-data-icon.ready .house-glyph.battery::before{inset:1px 3px 1px 1px;border-radius:1px}
.house-glyph.battery::after{width:2px;height:4px;top:2px;right:-4px;border-radius:0 1px 1px 0}
.flow-diagram{display:block;width:100%;height:auto;overflow:visible}
.flow-diagram text{text-anchor:middle;fill:#edf8ef;font:11px system-ui,sans-serif}
.flow-diagram .flow-watts,.flow-diagram .flow-total{font-weight:650;font-variant-numeric:tabular-nums}
.flow-diagram .flow-total{font-size:13px}
.flow-node circle,.flow-home{fill:#285346;stroke:#759a87;stroke-width:1}
.flow-node path,.flow-node rect,.flow-house path{fill:none;stroke:#e9f8ed;stroke-width:1.55;stroke-linecap:round;stroke-linejoin:round}
.flow-value{fill:#284f41}.flow-wire,.flow-motion{fill:none;stroke-linecap:round}
.flow-wire{stroke:#87a798;stroke-width:1.6}.flow-motion{visibility:hidden;stroke:#d9f6e0;stroke-width:2.6;stroke-dasharray:2 6}
.flow-route.inward .flow-wire{marker-end:url(#flow-arrow)}.flow-route.outward .flow-wire{marker-start:url(#flow-arrow)}
.flow-route.inward .flow-motion,.flow-route.outward .flow-motion{visibility:visible;animation:power-motion .85s linear infinite}
.flow-route.outward .flow-motion{animation-direction:reverse}
.flow-route.unknown .flow-wire,.flow-car-wire{stroke-dasharray:3 4;opacity:.55}.flow-car{opacity:.55}
.flow-car-active circle{fill:#326951;stroke:#9dd6aa}
.charging-settings{margin:5px 3px 1px;border-top:1px solid #477160;padding-top:5px}
.charging-settings summary{font-size:.77rem;color:#e0f1e6}
.charging-settings summary::after{content:' +';margin-left:3px}
.charging-settings[open] summary::after{content:' −'}
.charging-controls{display:flex;gap:6px;margin-top:6px}
.charging-controls button{font:inherit;font-size:.78rem;color:#f1fff5;background:#285346;border:1px solid #759a87;border-radius:6px;padding:5px 12px}
.charging-controls button[aria-pressed=true]{background:#e2f5e8;color:#153e32;font-weight:650}
.charging-settings [role=status]:empty{display:none}
.car-sessions th,.car-sessions td{font-size:.72rem;padding:4px 2px}
.car-sessions small{margin:0;font-size:.66rem}
.car-sessions td{white-space:nowrap}
@keyframes power-motion{to{stroke-dashoffset:-16}}
@media(prefers-reduced-motion:reduce){.flow-route.inward .flow-motion,.flow-route.outward .flow-motion{animation:none}}
.solar,.solar>summary{background:#fff3cb;color:#493b14}
.solar-heading{color:#634c21;font-size:.84rem}.solar-today{color:#6b4c15;font-variant-numeric:tabular-nums}
.tile.solar>summary,.tile.battery>summary,.tile.grid-prices>summary{padding-right:126px}
.tile-meter{position:absolute;right:32px;top:50%;transform:translateY(-50%);width:84px;text-align:center}
.tile-meter svg{display:block;width:100%;height:auto}
.solar-gauge-tray{fill:#fff9e6;stroke:#997036;stroke-width:1.4}
.solar-gauge-fill{fill:#efbc51}.solar-gauge-lines{fill:none;stroke:#997036;stroke-linecap:round}
.battery-gauge-tray{fill:#f4f4fa;stroke:#586794;stroke-width:1.4}
.battery-gauge-tip{fill:#586794}.battery-gauge-fill{fill:#aebde6}
.battery-gauge-percent{font:650 13px system-ui;fill:#26365e;text-anchor:middle}
.tile-meter small{display:block;color:#435274;font-variant-numeric:tabular-nums}
.price-tray{fill:#fff;stroke:#82a794}
.price-zero{stroke:#668478;stroke-width:.7}.price-bar{fill:#54816e}.price-now{fill:#a65a12}.price-gap{fill:#b7c8c0}
.price-bars,.price-current{fill:none}.price-bars{stroke:#54816e}.price-current{stroke:#a65a12}
.price-values{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:2px 6px;margin:6px 0;font-size:.68rem;font-variant-numeric:tabular-nums}
.price-values div{display:flex;justify-content:space-between;align-items:center;gap:2px;padding:2px 3px;border-bottom:1px solid #e1e9e3}
.price-values dd{margin:0;white-space:nowrap}.price-values .current{background:#f9efda;color:#634817;font-weight:650}
@media(max-width:345px){.price-values{grid-template-columns:repeat(2,minmax(0,1fr))}}
.price-meter small{color:#234c3a;font-size:.7rem;font-weight:650}
.metrics{background:#fff;border-radius:14px;padding:10px 14px;margin-top:8px}.metrics p{margin:0 0 5px;font-size:.8rem}
.grid{background:#e2eee8}
.grid-reading{font-size:.84rem}.solar strong,.grid-reading strong{font-size:1.35rem;font-variant-numeric:tabular-nums}
.grid-reading small{display:inline-block;margin-left:.4em;color:#43594e}.grid-reading .grid-stale{color:#8b3614;font-weight:600}
.grid-cost-row{display:flex;align-items:center;justify-content:space-between;gap:6px;width:100%;min-height:1.2rem}
.car-charging{margin-left:auto;line-height:1}
.charge-symbol{display:inline-grid;place-items:center;width:1.25rem;height:1.25rem;border-radius:50%;font-size:.87rem;font-weight:700;color:#205443;background:#cbe1d2}
.charge-symbol.charging{color:#fff;background:#176047}
.charge-symbol.waiting{animation:charge-pulse 10s infinite}
@keyframes charge-pulse{0%,6%,100%{opacity:.55}2%{opacity:1}}
@media(prefers-reduced-motion:reduce){.charge-symbol.waiting{animation:none}}
.grid table,.grid p{margin:6px 0 0;font-size:.82rem}.grid .solar-tech{margin-top:7px}
.grid.battery{background:#e8eaf4}.energy-periods{font-size:.8rem}
.energy-periods label{margin-right:8px}.energy-chart{background:#fff;margin:6px 0 0;padding:8px;border-radius:10px}
.energy-chart svg{display:block;width:100%;margin-top:5px}.energy-chart text{font:8px system-ui;fill:#3e554c}
.solar-day-line{fill:none;stroke:#98711a;stroke-width:1.75;stroke-linecap:round;stroke-linejoin:round}
.energy-spot{white-space:nowrap;color:#52685f}
.energy-axis{stroke:#dbe5de}.energy-charge{fill:#287552}.energy-discharge{fill:#3c5a9c;color:#334d8a}
.energy-chart figcaption span:before{content:'';display:inline-block;width:.65em;height:.65em;margin:0 .25em 0 .4em;border-radius:2px;background:#287552}
.energy-chart figcaption .energy-discharge:before{background:#3c5a9c}
.energy-chart rect.partial{opacity:.55}.energy-values{margin-top:4px}.energy-values summary:after{content:'  +'}
.energy-values[open] summary:after{content:'  -'}.energy-values th:not(:first-child){text-align:right}
.energy-periods input:first-child:checked~.energy-daily,.energy-periods input:nth-of-type(2):checked~.energy-quarter{display:none}
.solar-history{background:#fff;border-radius:14px;margin:8px 0 0;padding:10px 10px 8px;font-size:.8rem;color:#3e554c}
.solar-bars{display:grid;grid-template-columns:repeat(10,minmax(0,1fr));gap:2px;margin:7px 0 4px;font-size:clamp(.53rem,2.4vw,.65rem);text-align:center;font-variant-numeric:tabular-nums}
.solar-day .plot{height:62px;display:flex;align-items:flex-end;justify-content:center;border-bottom:1px solid #dbe5de}.solar-day i{display:block;width:70%;height:max(2px,var(--bar));background:#438364;border-radius:3px 3px 0 0}
.solar-day.current i{background:#184e3a}.solar-day.partial i{background:#b57924}.solar-day.missing i{visibility:hidden}.solar-day b,.solar-day span{display:block}.solar-day span{color:#52685f}
.solar-tech{padding:7px 2px;font-size:.84rem}.solar-tech>summary:after{content:'  +'}.solar-tech[open]>summary:after{content:'  −'}
table{width:100%;border-collapse:collapse;font-size:.82rem}th,td{padding:5px 0;border-top:1px solid #e1e9e3}th{text-align:left;font-weight:500}td{text-align:right;font-variant-numeric:tabular-nums}
.btc{background:#fff}.btc h2{color:#43594e}.btc strong{font-size:1.45rem;font-variant-numeric:tabular-nums}.btc small{color:#43594e}
.btc-trend{font-size:.76rem;font-weight:600}.gain{color:#17643e}.loss{color:#a62339}.flat{color:#43594e}
.btc-chart{margin-top:9px;padding-top:8px;border-top:1px solid #e1e9e3;font-size:.82rem}.btc-chart label{padding-right:10px}
.btc-chart svg{display:block;width:100%;margin-top:5px}.btc-chart text{font:11px system-ui;fill:#43594e}
.btc-grid,.btc-line{fill:none}.btc-grid{stroke:#dbe5de}.btc-line{stroke:#246c54;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.btc-axis{display:flex;justify-content:space-between;margin-right:24%;font-size:.72rem;color:#43594e}
#btc-7:checked~#btc-charts .month,#btc-30:checked~#btc-charts .week{display:none}
.overview{min-height:240px;min-height:clamp(232px,36svh,264px);padding:10px 8px;background:#fff}
.overview h2{margin:0 2px 6px}
.overview-table{table-layout:fixed;font-size:clamp(.65rem,2.95vw,.75rem)}
.overview-table th:first-child{width:30%;text-align:left}
.overview-table thead th{text-align:right;font-weight:650}
.overview-table th,.overview-table td{padding:4px 2px;border-top:0;border-bottom:1px solid #fff}
.overview-table td{white-space:nowrap;letter-spacing:-.02em}
.overview-energy td{background:#e8f3eb;color:#254938}
.overview-money td{background:#f9efda;color:#634817}
.overview-temperature td{background:#e8eefb;color:#304876}
.overview-table sup{font-size:.65em}
.overview small{display:block;color:#43594e;margin:6px 2px 0;font-size:.66rem}
.overview-export{display:flex;align-items:center;flex-wrap:wrap;gap:4px 8px;margin:6px 2px 0;font-size:.7rem}
.overview-export input,.overview-export button{font:inherit}
.flow-card>summary{position:relative}
.flow-card>summary::after{content:'+';position:absolute;right:4px;top:0}
.flow-card[open]>summary::after{content:'−'}
.house-tabs{display:flex;flex-wrap:wrap;gap:4px;margin-top:8px;color:#19352e}
.house-tabs>input{position:absolute;width:1px;height:1px;opacity:0}
.house-tabs>label{padding:5px 7px;border-radius:6px;background:#d3e6db;font-size:.72rem;cursor:pointer}
.house-tabs>input:checked+label{background:#fff;font-weight:650}
.house-tabs>input:focus-visible+label{outline:2px solid #efbc51}
.house-panel{display:none;width:100%;margin:2px 0 0;padding:8px;border-radius:8px;background:#fff}
#house-charge-tab:checked~.house-charge-panel,#house-day-tab:checked~.house-day-panel,#house-tax-tab:checked~.house-tax-panel{display:block}
.house-panel small{color:#43594e}
.energy-tabs{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:5px}
.energy-tabs>input{position:absolute;width:1px;height:1px;opacity:0}
.energy-tabs>label,.battery-proposals button,.battery-apply,.battery-automatic{font:inherit;font-size:.78rem;padding:6px;border:1px solid #939dbc;border-radius:6px;background:#edf0fa;color:#283654;text-align:center;cursor:pointer}
.grid-prices .energy-tabs>label{border-color:#9bb8a9;background:#d9ebe1;color:#234c3a}
.energy-tabs>input:checked+label,.battery-proposals button[aria-pressed=true]{background:#fff;font-weight:650}
.energy-tabs>input:focus-visible+label{outline:2px solid #465d9c}
.energy-panel{display:none;grid-column:1/-1}
.battery-value-note{grid-column:1/-1;color:#43594e}
#battery-charts-tab:checked~.battery-charts-panel,#battery-schedule-tab:checked~.battery-schedule-panel,
#grid-history-tab:checked~.grid-history-panel,#grid-prices-tab:checked~.grid-prices-panel{display:block}
.battery-proposals{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:5px}
.battery-apply{background:#374a79;color:white;margin-top:8px;width:100%}
.battery-automatic{display:flex;justify-content:space-between;align-items:center;width:100%;margin-top:5px}
.battery-automatic[aria-pressed=true]{background:#e2f5e8;color:#153e32;font-weight:650}
.battery-apply:disabled,.battery-automatic:disabled{opacity:.55;cursor:default}
.battery-schedule-panel table{width:100%;margin:4px 0 8px;font-size:.74rem}
.battery-schedule-panel th,.battery-schedule-panel td{text-align:left;padding:3px;white-space:normal}
.battery-schedule-panel h3{font-size:.84rem;margin:10px 0 4px}
.battery-schedule-day{display:inline-flex;align-items:center;gap:6px;margin:2px 0 4px;font-size:.74rem}
.battery-schedule-day select{font:inherit;color:#283654;background:#fff;border:1px solid #939dbc;border-radius:6px;padding:4px}
.house-tax-total{margin:0 0 6px;font-size:.83rem}
.house-tax-total strong{font-size:1.04rem}
.house-tax-total small{display:inline;margin:0 0 0 5px}
.tax-days{margin:8px 0 0;font-size:.75rem}
.tax-days summary{display:flex;justify-content:space-between;gap:6px;padding:4px 0}
.tax-days details{border-top:1px solid #e1e9e3}
.tax-days table{font-size:.7rem;white-space:nowrap}
.tax-days label,.tax-download{display:inline-block;margin:4px 4px 4px 0;font-size:.72rem}
</style></head><body><main><details class="news"><summary aria-label="Senaste nyheter"><span class="news-icon" aria-hidden="true"></span><span id="news-ticker" class="news-window" data-live>)HTML";
  html += newsTicker(news);
  html += R"HTML(</span></summary><ol id="news-list" data-live>)HTML";
  html += newsList(news);
  html += R"HTML(</ol></details><details class="flow-card"><summary><h2>Husets förbrukning</h2><div id="power-flow" data-live>)HTML";
  html += powerFlow(watts, battery.watts, grid, charging);
  html += "</div><div id='house-data-status' class='house-data-status' data-live aria-label='Datakällor'>";
  const auto priceState = spotPrices.start == priceDay && isfinite(SpotPrices::priceAt(spotPrices, priceTime))
      ? SpotPrices::state(spotPrices, priceTime) : ForecastData::Missing;
  html += dataIcon("kr", "Elpriser", priceState);
  html += dataIcon("<span class='house-glyph cloud' aria-hidden='true'></span>", "Väderprognos", weatherState);
  html += dataIcon("<span class='house-glyph sun' aria-hidden='true'></span>", "Solpaneler",
                   physical && isfinite(watts) ? ForecastData::Fresh : ForecastData::Missing);
  html += dataIcon("<span class='house-glyph battery' aria-hidden='true'></span>", "Batteri",
                   batteryReady ? ForecastData::Fresh : ForecastData::Missing,
                   batteryPowerAvailable ? " · väntar på laddningsnivå" : " · aktuell effekt saknas");
  html += dataIcon("&#9889;&#65038;", "Elnät", gridFresh && !grid.simulated ? ForecastData::Fresh : ForecastData::Missing);
  html += R"HTML(</div></summary><div class="house-tabs">
<input id="house-day-tab" type="radio" name="house-tab" checked><label for="house-day-tab">Dagsöversikt</label>)HTML";
  if (physical) {
    html += R"HTML(<input id="house-tax-tab" type="radio" name="house-tab"><label for="house-tax-tab">Skatteunderlag</label>
<input id="house-charge-tab" type="radio" name="house-tab"><label for="house-charge-tab">Billaddning</label>
<div class="house-panel house-charge-panel"><div id="charging-controls" class="charging-controls" data-live role="group" aria-label="Billaddningsstatus">)HTML";
    html += chargingControls(charging.watts > 0);
    html += R"HTML(</div><small>På uppskattar 2,7 kW. Registreringen avslutas efter högst 6 timmar.</small><small id="charging-notice" role="status"></small>
<h3>Laddtillfällen</h3><div id="charging-history">Hämtar laddtillfällen …</div></div>
<div class="house-panel house-tax-panel"><p class="house-tax-total">I år <strong id="tax-this-year">—</strong><small>Förra året <span id="tax-last-year">—</span></small></p>
<small>Beräknad återförd nätel för avslutade dygn. Uppskattade batterivärden ingår.</small>
<small id="tax-status" role="status"></small>
<details class="tax-days"><summary>Dagsrapport</summary>
<label>År <input id="tax-year" type="number" min="2020" step="1"></label>
<a id="tax-download" class="tax-download">Ladda ner CSV</a><div id="tax-days"></div></details></div>)HTML";
  }
  html += "<div class='house-panel house-day-panel overview'><div id='daily-overview' data-live>";
  html += dailyOverview(solarEnergy, gridEnergy, battery, gridMoney, batteryMoney, time(nullptr));
  html += "</div>";
  if (physical) {
    const String month = periodLabel(time(nullptr), "%Y-%m");
    html += "<form class='overview-export' action='/api/temperature-history.csv' method='get'>"
        "<label>Temperatur och elkostnad <input type='month' name='month' value='" + month + "' max='" + month + "'></label>"
        "<button type='submit'>Hämta CSV</button></form>";
  }
  html += R"HTML(</div></div></details><details class="tile solar"><summary><span class="solar-heading">Solpaneler just nu</span><strong><span id="watts" data-live>)HTML";
  html += solarPower(watts);
  html += R"HTML(</span></strong><small id="solar-today" class="tile-meta solar-today" data-live>)HTML";
  html += solarToday(solarEnergy);
  html += R"HTML(</small><span id="solar-gauge" class="tile-meter" data-live>)HTML";
  html += solarGauge(watts);
  html += R"HTML(</span></summary><div id="solar-day-chart" data-live>)HTML";
  html += solarDayChart(solarDay);
  html += R"HTML(</div><div id="solar-energy-chart" data-live>)HTML";
  html += solarChart(solarEnergy);
  html += R"HTML(</div><details class="solar-tech"><summary>Tekniska värden</summary><div id="metrics" class="metrics" data-live>)HTML";
  html += solar;
  html += R"HTML(</div></details></details><details class="tile grid grid-prices"><summary><h2>Elnät just nu</h2><span id="grid-reading" class="grid-reading" data-live role="status">)HTML";
  html += gridSummary(grid);
  html += R"HTML(</span><small id="grid-today" class="tile-meta" data-live>)HTML";
  html += todayEnergy(gridEnergy, false);
  html += R"HTML(</small><span class="grid-cost-row"><small id="grid-money" class="tile-meta" data-live>)HTML";
  html += todayMoney(gridMoney, false);
  html += R"HTML(</small><span id="car-charging" class="car-charging" data-live role="status">)HTML";
  html += carChargingIcon(charging, gridFresh);
  html += R"HTML(</span></span><span id="price-gauge" class="tile-meter price-meter" data-live>)HTML";
  html += priceGauge(priceTime);
  html += R"HTML(</span></summary><div class="tile-detail energy-tabs" role="group" aria-label="Vy för elnätet">
<input id="grid-prices-tab" name="grid-view" type="radio" checked><label for="grid-prices-tab">Elpriser</label>
<input id="grid-history-tab" name="grid-view" type="radio"><label for="grid-history-tab">Historik</label>
<div class="energy-panel grid-history-panel"><div class="energy-periods" role="group" aria-label="Period för utbyte med elnätet">
<input id="grid-quarter" name="grid-period" type="radio" checked><label for="grid-quarter">Idag per kvart</label>
<input id="grid-ten" name="grid-period" type="radio"><label for="grid-ten">10 dagar</label>
<div id="grid-quarter-chart" class="energy-quarter" data-live>)HTML";
  html += energyChart(gridEnergy, false, false);
  html += R"HTML(</div><div id="grid-daily-chart" class="energy-daily" data-live>)HTML";
  html += energyChart(gridEnergy, true, false);
  html += R"HTML(</div></div><div id="grid-spot-note" data-live>)HTML";
  html += spotNote(gridMoney, false);
  html += R"HTML(</div><details class="solar-tech"><summary>Tekniska värden</summary><div id="grid-totals" data-live>)HTML";
  html += gridTotals(grid);
  html += R"HTML(</div></details></div><div class="energy-panel grid-prices-panel"><div class="energy-periods" role="group" aria-label="Prisdygn">
<input id="grid-price-today" name="grid-price-day" type="radio" checked><label for="grid-price-today">Idag</label>
<input id="grid-price-tomorrow" name="grid-price-day" type="radio"><label for="grid-price-tomorrow">Imorgon</label>
<div id="grid-price-chart-today" class="energy-quarter" data-live>)HTML";
  html += priceChart(priceDay, priceTime, false);
  html += R"HTML(</div><div id="grid-price-chart-tomorrow" class="energy-daily" data-live>)HTML";
  html += priceChart(priceDay ? EnergyHistory::nextMidnight(priceDay) : 0, priceTime, true);
  html += R"HTML(</div></div></div></div></details><details class="tile grid battery"><summary><h2>Batteri just nu</h2><span id="battery-reading" class="grid-reading" data-live role="status">)HTML";
  html += batterySummary(battery);
  html += R"HTML(</span><small id="battery-today" class="tile-meta" data-live>)HTML";
  html += todayEnergy(battery, true);
  html += R"HTML(</small><small id="battery-money" class="tile-meta" data-live
title="Mätt utfall och prognos till midnatt, värderade till spotpris.">)HTML";
  html += batteryOutcome(batteryMoney, forecast, forecastPartial, forecastMissing);
  html += R"HTML(</small><small id="battery-average-charge-price" class="tile-meta" data-live
title="Volymvägt spotpris för dagens batteriladdning, exklusive moms och avgifter.">Laddsnitt idag )HTML";
  const auto chargePrice = SpotPrices::averageChargePrice(battery, spotPrices, batteryMoney);
  if (isfinite(chargePrice)) html += priceLabel(chargePrice) + "&nbsp;kr/kWh" +
      (batteryMoney.partial || batteryMoney.estimated ? "*" : "");
  else html += "–";
  html += R"HTML(</small><span id="battery-gauge" class="tile-meter" data-live>)HTML";
  html += batteryGauge(battery);
  html += R"HTML(</span></summary><div class="tile-detail energy-tabs" role="group" aria-label="Batterivy">
<input id="battery-charts-tab" name="battery-view" type="radio" checked><label for="battery-charts-tab">Diagram</label>
<input id="battery-schedule-tab" name="battery-view" type="radio"><label for="battery-schedule-tab">Schema</label>
<div class="energy-panel battery-charts-panel"><div class="energy-periods" role="group" aria-label="Period för batteriet">
<input id="battery-quarter" name="battery-period" type="radio" checked><label for="battery-quarter">Idag per kvart</label>
<input id="battery-ten" name="battery-period" type="radio"><label for="battery-ten">10 dagar</label>
<div id="battery-quarter-chart" class="energy-quarter" data-live>)HTML";
  html += energyChart(battery, false, true, &spotPrices);
  html += R"HTML(</div><div id="battery-daily-chart" class="energy-daily" data-live>)HTML";
  html += energyChart(battery, true, true, &spotPrices);
  html += R"HTML(</div></div><div id="battery-energy-source" data-live>)HTML";
  const String batteryBreakdown = todayMoney(batteryMoney, true);
  if (!batteryBreakdown.isEmpty()) html += "<p>" + batteryBreakdown + "</p>";
  if (battery.estimated) {
    if (battery.batteryCounterDays) html += "<p>Dygnssummorna hämtas från Huawei när räknarvärden finns.</p>";
    html += "<p>Kvartsvärden hämtas från Huaweis energiräknare när mätningar finns. "
        "Övriga kvartar använder uppmätt batterieffekt. ≈ markerar uppskattade kvartsvärden.</p>";
  }
  html += spotNote(batteryMoney, true);
  html += R"HTML(</div></div><div class="energy-panel battery-schedule-panel">
<h3>Schema i dongeln</h3>
<label class="battery-schedule-day">Visa <select id="battery-schedule-day">
<option value="">Hela veckan</option><option value="1">Måndag</option><option value="2">Tisdag</option>
<option value="3">Onsdag</option><option value="4">Torsdag</option><option value="5">Fredag</option>
<option value="6">Lördag</option><option value="0">Söndag</option>
</select></label><div id="battery-current-schedule">Hämtar schema …</div>
<h3>Förslag för imorgon <span id="battery-schedule-date"></span></h3>
<div class="battery-proposals" id="battery-proposals" role="group" aria-label="Schemaförslag">
<button type="button" data-choice="0" aria-pressed="false">Morgontopp</button>
<button type="button" data-choice="1" aria-pressed="false">Kamel</button>
<button type="button" data-choice="2" aria-pressed="false">Kvällstopp</button>
<button type="button" data-choice="3" aria-pressed="false">Optimerat</button>
</div><div id="battery-proposed-schedule"></div>
<button type="button" class="battery-apply" id="battery-apply" disabled>Välj för imorgon</button>
<div id="battery-queued" hidden><h3 id="battery-queued-title"></h3><div id="battery-queued-plan"></div></div>
<button type="button" class="battery-automatic" id="battery-automatic" aria-pressed="false" disabled>
<span>Automatisk optimering kl. 21 <small>· schemabyte från 23:50</small></span><span id="battery-automatic-state" aria-hidden="true">Av</span></button>
<small id="battery-automatic-notice" role="status"></small>
<p id="battery-schedule-notice" role="status"></p>
<details class="solar-tech"><summary>Om optimeringsalgoritmen</summary>
<p>Kortet jämför laddning, urladdning och vila för varje kvart. Det använder morgondagens spotpriser och solprognos. Husets behov uppskattas från tidigare uppmätta kvartar, med en temperaturmodell när historiken saknas.</p>
<p>Modellen räknar med 20,7 kWh lagringskapacitet, 1 kWh reserv och högst 6 kW laddning. Den utgår från den nedre fjärdedelen av tidigare förbrukning vid samma klockslag och drar av registrerad billaddning. Planeringen räknar med högst 2,5 kW urladdning efter solel för att ge batteriet mer tid att bli tömt. I drift kan effekten nå 4 kW om huset behöver det.</p>
<p>Optimerade scheman kan ladda fram till kl. 21:00. Modellen börjar och slutar vid reserven. Efter den sista optimerade perioden får batteriet extra tid att försörja huset om det finns energi kvar. Reservtiden använder kvartar med noll eller positivt spotpris och slutar senast 23:44 inför schemabytet.</p>
<p>Förlusten är 2 % vid laddning och 2 % vid urladdning, vilket ger 96,04 % verkningsgrad för en hel cykel. Slitage dras av med 2 öre per kWh i vardera riktningen. Beräkningen använder också ett schablonpåslag på 60 öre per köpt kWh.</p>
<p>Med upp till 14 perioder räknar kortet fram det högsta beräknade överskottet. Därefter väljer det högst 8 perioder om skillnaden är högst 10 öre för hela dygnet. Annars prövar det högst 10 perioder med samma gräns. Om även det ger mer än 10 öre lägre överskott används det bästa förslaget med upp till 14 perioder.</p>
</details></div>
<small class="battery-value-note">* Vissa kvartsvärden saknas eller är uppskattade. En stjärna vid dygnsprognosen kan också betyda att sparade underlag används.</small>
</div></details><details class="tile btc" aria-labelledby="btc-label"><summary><h2 id="btc-label">Bitcoin (BTC)</h2><strong><span id="bitcoin" data-live>)HTML";
  html += bitcoin;
  html += R"HTML(</span> <small style="display:inline">USD</small></strong><small id="btc-trend" class="btc-trend" data-live>)HTML";
  html += change;
  html += R"HTML(</small></summary><div class="tile-detail"><small>)HTML";
  html += source;
  html += R"HTML( · <span id="btc-status" data-live>)HTML";
  html += bitcoinStatus;
  html += R"HTML(</span></small><div class="btc-chart" role="group" aria-label="Visa kurshistorik">
<input id="btc-7" name="btc-window" type="radio" checked><label for="btc-7">7 dagar</label>
<input id="btc-30" name="btc-window" type="radio"><label for="btc-30">30 dagar</label>
<div id="btc-charts" data-live>)HTML";
  html += charts;
  html += R"HTML(</div></div></div></details><details class="release"><summary><span id="release" data-live>)HTML";
  html += release;
  html += R"HTML(</span><span>Versionshistorik</span></summary><ol id="history" data-live>)HTML";
  html += history;
  html += R"HTML(</ol></details></main><script>
if (location.protocol === 'http:' || location.protocol === 'https:') {
  function reportPreview(changed) {
    if (window.parent !== window) {
      window.parent.postMessage({type:'esp32-board-view', changed}, 'http://127.0.0.1:8766');
    }
  }
  let updateSequence = 0;
  async function update(repeat = true) {
    const sequence = ++updateSequence;
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 6000);
    try {
      const response = await fetch(location.pathname, {cache:'no-store',signal:controller.signal});
      if (!response.ok) throw new Error();
      const body = await response.text();
      if (sequence !== updateSequence) return;
      const doc = new DOMParser().parseFromString(body, 'text/html');
      if (!doc.getElementById('house-data-status')) throw new Error();
      let changed = false;
      for (const element of document.querySelectorAll('[data-live]')) {
        const fresh = doc.getElementById(element.id);
        if (fresh && fresh.innerHTML !== element.innerHTML) {
          if (element.id === 'daily-overview' || element.id === 'power-flow' || element.id === 'watts' ||
              element.id === 'bitcoin' || element.id === 'solar-today' || element.id === 'solar-day-chart' || element.id.endsWith('-gauge') ||
              element.id === 'grid-reading' || element.id === 'battery-reading' || element.id === 'car-charging' ||
              element.id.endsWith('-money') || element.id.endsWith('-today') ||
              element.id === 'house-data-status') changed = true;
          const valuesOpen = element.querySelector('.energy-values')?.open;
          element.innerHTML = fresh.innerHTML;
          if (valuesOpen) element.querySelector('.energy-values')?.setAttribute('open', '');
        }
      }
      reportPreview(changed);
    } catch {
      if (sequence !== updateSequence) return;
      for (const icon of document.querySelectorAll('#house-data-status [data-source]')) {
        const label = icon.dataset.source + ' · kontakt med kortet saknas';
        icon.classList.remove('ready', 'stored');
        icon.title = label;
        icon.setAttribute('aria-label', label);
      }
    }
    finally { clearTimeout(timeout); if (repeat) setTimeout(update, 15000); }
  }
  const chargingControls = document.getElementById('charging-controls');
  const chargingNotice = document.getElementById('charging-notice');
  const chargingTab = document.getElementById('house-charge-tab');
  const chargingHistory = document.getElementById('charging-history');
  let readingChargingHistory = false;
  async function loadChargingHistory() {
    if (!chargingTab?.checked || !chargingTab.closest('details').open || readingChargingHistory) return;
    readingChargingHistory = true;
    try {
      const response = await fetch('/api/car-charging', {cache:'no-store'});
      if (!response.ok) throw new Error();
      chargingHistory.innerHTML = await response.text();
    } catch { chargingHistory.textContent = 'Kunde inte läsa laddtillfällena från kortet.'; }
    finally { readingChargingHistory = false; }
  }
  chargingTab?.addEventListener('change', loadChargingHistory);
  chargingTab?.closest('details').addEventListener('toggle', loadChargingHistory);
  if (chargingTab) setInterval(loadChargingHistory, 30000);
  let settingCharging = false;
  chargingControls?.addEventListener('click', async event => {
    const button = event.target.closest('button[data-charging-mode]');
    if (!button || settingCharging) return;
    settingCharging = true;
    chargingNotice.textContent = '';
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 6000);
    try {
      const response = await fetch('/api/car-charging?mode=' + button.dataset.chargingMode,
        {method:'POST', headers:{'X-Charging-Control':'dashboard'}, signal:controller.signal});
      if (!response.ok) throw new Error();
      await update(false);
      loadChargingHistory();
    } catch { chargingNotice.textContent = 'Kunde inte ändra billaddningsstatus.'; }
    finally { clearTimeout(timeout); settingCharging = false; }
  });
  const taxTab = document.getElementById('house-tax-tab');
  const scheduleTab = document.getElementById('battery-schedule-tab');
  const scheduleApi = '/api/battery-schedule';
  const currentSchedule = document.getElementById('battery-current-schedule');
  const scheduleDay = document.getElementById('battery-schedule-day');
  const proposedSchedule = document.getElementById('battery-proposed-schedule');
  const queued = document.getElementById('battery-queued');
  const queuedTitle = document.getElementById('battery-queued-title');
  const queuedPlan = document.getElementById('battery-queued-plan');
  const dateLabel = document.getElementById('battery-schedule-date');
  const scheduleNotice = document.getElementById('battery-schedule-notice');
  const applySchedule = document.getElementById('battery-apply');
  const automaticButton = document.getElementById('battery-automatic');
  const automaticState = document.getElementById('battery-automatic-state');
  const automaticNotice = document.getElementById('battery-automatic-notice');
  const proposals = document.getElementById('battery-proposals');
  let selectedPlan = null;
  let schedule = null;
  let loadingSchedule = false;
  let activateBusy = false;
  let automaticBusy = false;
  let requestOptimization = false;
  function scheduleTable(target, rows, weekly) {
    if (!rows.length) {
      target.textContent = 'Inga perioder.';
      return;
    }
    const table = document.createElement('table');
    table.innerHTML = '<thead><tr><th>Tid</th><th>Batteri</th>' + (weekly ? '<th>Dagar</th>' : '') + '</tr></thead>';
    const body = table.createTBody();
    const time = minutes => [Math.floor(minutes / 60), minutes % 60].map(n => String(n).padStart(2, '0')).join(':');
    const names = ['sön','mån','tis','ons','tor','fre','lör'];
    const days = [1,2,3,4,5,6,0];
    for (const [start, end, action, mask] of rows) {
      const values = [time(start) + '–' + time(end), action === 1 ? 'Laddning' : 'Urladdning'];
      if (weekly) values.push(mask === 127 ? 'Alla' : days.filter(i => mask & (1 << i)).map(i => names[i]).join(', ') || 'Inga');
      const row = body.insertRow();
      for (const value of values) row.insertCell().textContent = value;
    }
    target.replaceChildren(table);
  }
  function showCurrentSchedule() {
    if (!schedule) return;
    if (!schedule.current) {
      currentSchedule.textContent = schedule.loading ? 'Hämtar schema …' :
        schedule.live ? 'Schemat kunde inte läsas från dongeln.' : 'Dongeln kan läsas från det fysiska kortet.';
      return;
    }
    const weekly = scheduleDay.value === '';
    const dayMask = 1 << Number(scheduleDay.value);
    const rows = weekly ? schedule.current : schedule.current.filter(row => row[3] & dayMask)
      .sort((a, b) => a[0] - b[0]);
    scheduleTable(currentSchedule, rows, weekly);
  }
  function showSchedule() {
    if (!schedule) return;
    const optimizing = selectedPlan === 3 && (requestOptimization || schedule.calculating);
    const plan = selectedPlan === null || optimizing ? null : schedule.plans[selectedPlan];
    dateLabel.textContent = schedule.day;
    showCurrentSchedule();
    const storedOptimization = !!schedule.optimizedStored;
    const optimizedButton = proposals.querySelector('[data-choice="3"]');
    optimizedButton.textContent = storedOptimization ? 'Optimerat*' : 'Optimerat';
    optimizedButton.title = storedOptimization ? 'Bygger på sparade priser eller sparad väderprognos.' : '';
    optimizedButton.disabled = schedule.calculating;
    if (optimizing) proposedSchedule.textContent = 'Räknar fram morgondagens schema …';
    else if (plan) {
      if (selectedPlan === 3 && !plan.length)
        proposedSchedule.textContent = 'Ingen lönsam körning hittades. Förslaget är att låta batteriet vila.';
      else scheduleTable(proposedSchedule, plan, false);
      if (selectedPlan === 3 && storedOptimization) {
        const note = document.createElement('small');
        note.textContent = '* Beräknat med sparade eller äldre underlag.';
        proposedSchedule.append(note);
      }
    }
    else proposedSchedule.textContent = selectedPlan === 3 ?
      (!schedule.live ? 'Optimering finns på det fysiska kortet.' :
        schedule.forecastError || (schedule.forecastFailed ? 'Kunde inte räkna fram ett schema.' :
        'Hämtar priser och solprognos …')) : '';
    applySchedule.disabled = !plan || !schedule.day || !schedule.live || activateBusy || schedule.busy ||
      (selectedPlan === 3 && schedule.calculating);
    queued.hidden = !schedule.queued;
    if (schedule.queued) {
      queuedTitle.textContent = (schedule.queuedManual ? 'Manuellt valt' : 'Automatiskt valt') +
        ' för ' + schedule.day + ' · läggs in från kl. 23:50';
      if (schedule.queued.length) scheduleTable(queuedPlan, schedule.queued, false);
      else queuedPlan.textContent = 'Batteriet vilar under dygnet.';
    }
    automaticButton.setAttribute('aria-pressed', String(schedule.automatic));
    automaticButton.disabled = automaticBusy || !schedule.live || schedule.busy;
    automaticState.textContent = schedule.automatic ? 'På' : 'Av';
    if (!automaticBusy) automaticNotice.textContent = schedule.automatic && schedule.queuedManual
      ? 'Det manuella valet gäller för det här dygnet.'
      : schedule.automaticMessage || (schedule.automaticDay ? 'Förberett för ' + schedule.automaticDay + '.' : '');
    scheduleNotice.textContent = schedule.message ||
      (schedule.active ? 'Ett schema är valt för ' + schedule.active + '.' : '');
  }
  async function loadSchedule() {
    if (loadingSchedule) return;
    loadingSchedule = true;
    const optimize = requestOptimization;
    requestOptimization = false;
    try {
      const response = await fetch(scheduleApi + (optimize ? '?optimize=1' : ''), {cache:'no-store'});
      if (!response.ok) throw new Error();
      schedule = await response.json();
      showSchedule();
    } catch { scheduleNotice.textContent = 'Kunde inte nå kortets schemavy.'; }
    finally {
      loadingSchedule = false;
      if (requestOptimization) loadSchedule();
    }
  }
  scheduleDay.addEventListener('change', showCurrentSchedule);
  scheduleTab.addEventListener('change', loadSchedule);
  scheduleTab.closest('details').addEventListener('toggle', event => {
    if (event.currentTarget.open && scheduleTab.checked) loadSchedule();
  });
  setInterval(() => {
    if (scheduleTab.checked && scheduleTab.closest('details').open) loadSchedule();
  }, 2500);
  proposals.addEventListener('click', event => {
    const button = event.target.closest('button[data-choice]');
    if (!button) return;
    selectedPlan = Number(button.dataset.choice);
    for (const item of proposals.querySelectorAll('button'))
      item.setAttribute('aria-pressed', String(item === button));
    if (selectedPlan === 3) requestOptimization = true;
    showSchedule();
    loadSchedule();
  });
  applySchedule.addEventListener('click', async () => {
    if (applySchedule.disabled) return;
    activateBusy = true;
    applySchedule.disabled = true;
    scheduleNotice.textContent = 'Sparar förslaget på kortet …';
    try {
      const response = await fetch(scheduleApi + '?day=' + schedule.day + '&choice=' + selectedPlan,
        {method:'POST', headers:{'X-Battery-Schedule':'dashboard'}});
      if (!response.ok) throw new Error(await response.text());
      await loadSchedule();
    } catch (error) {
      scheduleNotice.textContent = error.message || 'Kunde inte aktivera schemat.';
    } finally { activateBusy = false; applySchedule.disabled = !schedule?.live || !schedule.day ||
      schedule.busy || selectedPlan === null || !schedule.plans[selectedPlan] ||
      (selectedPlan === 3 && schedule.calculating); }
  });
  automaticButton.addEventListener('click', async () => {
    if (automaticButton.disabled) return;
    const enabled = !schedule.automatic;
    automaticBusy = true;
    automaticButton.disabled = true;
    let error = '';
    try {
      const response = await fetch(scheduleApi + '/automatic?enabled=' + Number(enabled),
        {method:'POST', headers:{'X-Battery-Schedule':'dashboard'}});
      if (!response.ok) throw new Error(await response.text());
      schedule.automatic = enabled;
      schedule.automaticDay = '';
      schedule.automaticMessage = '';
      await loadSchedule();
    } catch (failure) { error = failure.message || 'Kunde inte ändra automatiken.'; }
    finally {
      automaticBusy = false;
      showSchedule();
      if (error) automaticNotice.textContent = error;
    }
  });
  if (taxTab) {
    const year = Number(new Intl.DateTimeFormat('sv-SE', {year:'numeric', timeZone:'Europe/Stockholm'}).format(new Date()));
    const yearInput = document.getElementById('tax-year');
    const download = document.getElementById('tax-download');
    const days = document.getElementById('tax-days');
    const status = document.getElementById('tax-status');
    const format = new Intl.NumberFormat('sv-SE', {maximumFractionDigits:3});
    const kwh = wh => format.format(wh / 1000) + ' kWh';
    const api = '/api/tax-ledger';
    let reportSequence = 0;
    yearInput.max = year;
    yearInput.value = year;
    async function read(path) {
      const response = await fetch(path, {cache:'no-store'});
      if (!response.ok) throw new Error();
      return response.json();
    }
    function dayRow([stamp, date, wh]) {
      const entry = document.createElement('details');
      const summary = document.createElement('summary');
      summary.append(date);
      const amount = document.createElement('strong');
      amount.textContent = kwh(wh);
      summary.append(amount);
      const body = document.createElement('div');
      entry.append(summary, body);
      entry.addEventListener('toggle', async () => {
        if (!entry.open || entry.dataset.loaded) return;
        entry.dataset.loaded = 'true';
        body.textContent = 'Hämtar kvartar …';
        try {
          const records = await read(api + '/day?start=' + stamp);
          const table = document.createElement('table');
          table.innerHTML = '<thead><tr><th>Tid</th><th>Nätladdat</th><th>Återfört</th><th>Saldo</th></tr></thead>';
          const rows = table.createTBody();
          for (const [clock, charged, exported, balance, flags] of records) {
            const row = rows.insertRow();
            for (const cell of [clock, kwh(charged), kwh(exported), flags & 2 ? '—' : kwh(balance)])
              row.insertCell().textContent = cell;
          }
          body.replaceChildren(table);
        } catch { body.textContent = 'Kunde inte läsa kvartsvärden.'; delete entry.dataset.loaded; }
      });
      return entry;
    }
    async function loadReport() {
      if (!yearInput.checkValidity() || !yearInput.value) return;
      const sequence = ++reportSequence;
      const selected = Number(yearInput.value);
      download.href = api + '/csv?year=' + selected;
      days.textContent = 'Hämtar dagar …';
      try {
        const report = await read(api + '?year=' + selected);
        if (sequence !== reportSequence) return;
        days.replaceChildren(...report.days.slice().reverse().map(dayRow));
        if (!report.days.length) days.textContent = 'Inga dagar med beräknat underlag.';
        status.textContent = report.write_error ? 'Skattearkivet har ett lagringsfel.' :
          report.missing ? 'Kvartar med mätluckor har utelämnats ur summan.' : '';
      } catch {
        if (sequence === reportSequence) days.textContent = 'Kunde inte läsa skattearkivet.';
      }
    }
    async function loadTax() {
      for (const [period, id] of [[year, 'tax-this-year'], [year - 1, 'tax-last-year']]) {
        const label = document.getElementById(id);
        try {
          const total = await read(api + '?year=' + period);
          label.textContent = total.measured_quarters ? kwh(total.wh) : '—';
          if (total.write_error) status.textContent = 'Skattearkivet har ett lagringsfel.';
        } catch { label.textContent = '—'; }
      }
      await loadReport();
    }
    taxTab.addEventListener('change', loadTax);
    yearInput.addEventListener('change', loadReport);
  }
  reportPreview(false);
  setTimeout(update, 15000);
}
</script></body></html>)HTML";
  return html;
}

}  // namespace Dashboard
