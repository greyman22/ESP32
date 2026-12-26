#pragma once

#include "energy_history.h"
#include "spot_prices.h"

namespace Dashboard {

inline String energyLabel(double wh) {
  String label(wh / 1000, 3);
  while (label.endsWith("0")) label.remove(label.length() - 1);
  if (label.endsWith(".")) label.remove(label.length() - 1);
  label.replace('.', ',');
  return label;
}

inline String periodLabel(time_t stamp, const char* pattern) {
  tm local;
  char label[32];
  if (!localtime_r(&stamp, &local) || !strftime(label, sizeof(label), pattern, &local)) return "";
  return String(label);
}

inline String kronor(double number) {
  String label(fabs(number) < 0.005 ? 0.0 : number, 2);
  label.replace('.', ',');
  return label + "&nbsp;kr";
}

inline String solarDayChart(const EnergyHistory::Day& day) {
  const auto average = [](const EnergyHistory::Bin& bin) {
    return bin.seconds ? double(bin.first) * 3600 / bin.seconds : NAN;
  };
  double highest = 0;
  bool measured = false, partial = false;
  for (int i = 0; i < day.count; ++i) {
    const double watts = average(day.bins[i]);
    if (!isfinite(watts)) continue;
    measured = true;
    highest = max(highest, watts);
    partial |= day.bins[i].seconds < EnergyHistory::QUARTER_SECONDS;
  }
  if (!measured) return "<p class='energy-chart'>Väntar på dagens produktionsvärden.</p>";
  highest = max(100.0, ceil(highest / 100) * 100);
  const auto x = [&](double i) { return 36 + 264 * i / day.count; };
  String html = "<figure class='energy-chart'><figcaption>Soleffekt idag · W</figcaption>"
                "<svg viewBox='0 0 310 116' role='img' aria-label='Genomsnittlig soleffekt per kvart'>"
                "<path class='energy-axis' d='M36 12H300M36 52H300M36 92H300'/>";
  html += "<text x='32' y='15' text-anchor='end'>" + String(highest, 0) +
      "</text><text x='32' y='95' text-anchor='end'>0</text>";
  String line;
  bool connected = false;
  for (int i = 0; i < day.count; ++i) {
    const time_t stamp = time_t(day.start) + i * EnergyHistory::QUARTER_SECONDS;
    const String hour = periodLabel(stamp, "%H:%M");
    if (hour == "00:00" || hour == "06:00" || hour == "12:00" || hour == "18:00")
      html += "<text x='" + String(x(i), 1) + "' y='109' text-anchor='middle'>" + hour + "</text>";
    const double watts = average(day.bins[i]);
    if (!isfinite(watts)) {
      connected = false;
      continue;
    }
    line += (connected ? "L" : "M") + String(x(i + .5), 1) + " " + String(92 - 80 * watts / highest, 1);
    if (!connected) line += "h.01";
    connected = true;
  }
  html += "<path class='solar-day-line' d='" + line +
      "'/><text x='300' y='109' text-anchor='end'>24:00</text></svg>";
  if (partial) html += "<small>Delvis mätta kvartar visar snittet för den uppmätta tiden.</small>";
  return html + "</figure>";
}

inline String energyChart(const EnergyHistory::View& view, bool daily, bool battery,
                          const SpotPrices::Snapshot* prices = nullptr) {
  const int count = daily ? EnergyHistory::DAYS : view.today.count;
  double highest = 0;
  bool present = false, partial = false, estimated = false;
  for (int i = 0; i < count; ++i) {
    const auto& bin = daily ? EnergyHistory::displayedDay(view, i) : view.today.bins[i];
    present |= bin.seconds || bin.secondSeconds;
    if (bin.seconds) highest = max(highest, double(bin.first));
    if (bin.secondSeconds) highest = max(highest, double(bin.second));
  }
  if (!present) return "<p>Mätvärden saknas för perioden.</p>";

  const int step = daily ? 30 : 3;
  const int groupWidth = daily ? 19 : 3;
  const char* first = battery ? "Laddning" : "Från nätet";
  const char* second = battery ? "Urladdning" : "Ut till nätet";
  String html = "<figure class=\"energy-chart\"><figcaption><span class=\"energy-charge\">";
  html += first;
  html += "</span> <span class=\"energy-discharge\">";
  html += second;
  html += "</span> · kWh</figcaption><svg viewBox=\"0 0 310 96\" aria-hidden=\"true\">"
          "<path class=\"energy-axis\" d=\"M5 10H305M5 74H305\"/>";
  String rows;
  for (int i = 0; i < count; ++i) {
    const time_t stamp = daily ? time_t(view.today.start) + 43200 - (count - 1 - i) * 86400
                              : time_t(view.today.start) + i * EnergyHistory::QUARTER_SECONDS;
    const auto& bin = daily ? EnergyHistory::displayedDay(view, i) : view.today.bins[i];
    if (bin.seconds || bin.secondSeconds || daily) {
      uint32_t expected = EnergyHistory::QUARTER_SECONDS;
      if (daily) {
        const auto start = EnergyHistory::midnight(stamp);
        expected = EnergyHistory::nextMidnight(start) - start;
      }
      SpotPrices::Value money;
      if (battery && !view.simulated) {
        if (daily && i + 1 < count) money = view.pastMoney[i];
        else if (daily && prices) money = SpotPrices::batteryValue(view, *prices, time(nullptr));
        else if (prices) SpotPrices::addValue(money, bin, SpotPrices::priceAt(*prices, stamp));
      }
      rows += "<tr><th>" + periodLabel(stamp, daily ? "%d/%m" : "%H:%M %Z") + "</th>";
      for (int series = 0; series < 2; ++series) {
        const auto seconds = series ? bin.secondSeconds : bin.seconds;
        if (!seconds) {
          rows += "<td>–</td>";
          continue;
        }
        const double value = series ? bin.second : bin.first;
        const bool incomplete = seconds < expected;
        const bool allocated = battery && !daily && value > 0 &&
            BatteryQuarterCounters::isEstimated(view.batteryQuarterSource[i]);
        partial |= incomplete;
        estimated |= allocated;
        rows += "<td>";
        if (allocated) rows += "≈ ";
        rows += energyLabel(value) + (incomplete ? "*" : "");
        if (battery) {
          const bool priced = series ? money.hasIncome : money.hasCost;
          rows += " <small class='energy-spot'>(";
          if (priced && (allocated || money.estimated)) rows += "≈ ";
          rows += priced ? kronor(series ? money.income : money.cost) : String("–");
          if (priced && money.partial) rows += '*';
          rows += ")</small>";
        }
        rows += "</td>";
        const int height = highest > 0 ? max(1, int(lround(60 * value / highest))) : 1;
        const double width = groupWidth / 2.0;
        html += "<rect class=\"";
        html += series ? "energy-discharge" : "energy-charge";
        if (incomplete || allocated) html += " partial";
        html += "\" x=\"" + String(5 + i * step + series * width, 1)
            + "\" y=\"" + String(74 - height) + "\" width=\"" + String(width, 1)
            + "\" height=\"" + String(height) + "\"/>";
      }
      rows += "</tr>";
    }
    if (daily || i % 16 == 0) {
      const auto label = daily ? (i + 1 == count ? String("Idag") : periodLabel(stamp, "%d/%m"))
                               : periodLabel(stamp, "%H:%M");
      html += "<text x=\"" + String(5 + i * step) + "\" y=\"88\">" + label + "</text>";
    }
  }
  html += "<text x=\"305\" y=\"8\" text-anchor=\"end\">" + energyLabel(highest) + "</text></svg>";
  if (partial) html += "<small>* Del av perioden uppmätt.</small>";
  if (estimated) html += "<small>≈ Energin i kvarten eller fördelningen mellan kvartar är uppskattad.</small>";
  html += "<details class=\"energy-values\"><summary>Visa mätvärden</summary><table><thead><tr><th>";
  html += daily ? "Dag" : "Kvart från";
  html += "</th><th>";
  html += first;
  html += " (kWh)</th><th>";
  html += second;
  html += " (kWh)</th></tr></thead><tbody>" + rows + "</tbody></table>";
  if (battery) html += "<small>Belopp till kvartens spotpris. – Prisunderlag saknas. * Delbelopp.</small>";
  html += "</details></figure>";
  return html;
}

inline String todayEnergy(const EnergyHistory::View& view, bool battery) {
  const auto& today = EnergyHistory::displayedDay(view, EnergyHistory::DAYS - 1);
  if (!battery) return today.seconds ? "Idag " + energyLabel(today.first) + "&nbsp;kWh från nätet" : "Idag – kWh från nätet";
  String label = "Idag in ";
  label += today.seconds ? String(today.first / 1000, 1) : "–";
  label += " · ut ";
  label += today.secondSeconds ? String(today.second / 1000, 1) : "–";
  label.replace('.', ',');
  label += "&nbsp;kWh";
  return label;
}

inline String todayMoney(const SpotPrices::Value& amount, bool battery) {
  if (!amount.hasCost && !amount.hasIncome) return "";
  String label = "<span>";
  label += battery ? "Laddning " : "Kostnad ";
  label += amount.hasCost ? kronor(amount.cost) : "–";
  label += "</span> <span>· ";
  label += battery ? "Urladdning " : "Intäkt ";
  label += amount.hasIncome ? kronor(amount.income) : "–";
  label += "</span>";
  if (amount.partial && amount.estimated) label += " <span>(uppskattat delbelopp)</span>";
  else if (amount.partial) label += " <span>(delbelopp)</span>";
  else if (amount.estimated) label += " <span>(uppskattat)</span>";
  return label;
}

inline String signedKronor(double amount) {
  if (!isfinite(amount)) return "–";
  String label;
  if (amount >= 0.005) label = "+";
  else if (amount <= -0.005) label = "−";
  return label + kronor(fabs(amount));
}

inline String batteryOutcome(const SpotPrices::Value& amount, double forecast, bool forecastPartial,
                             const char* forecastMissing) {
  const bool observed = amount.hasCost || amount.hasIncome;
  String label = "Utfall/prognos " + signedKronor(observed ? amount.income - amount.cost : NAN);
  if (observed && (amount.partial || amount.estimated)) label += '*';
  label += " / ";
  if (!isfinite(forecast)) return label + "<span title='" + forecastMissing + "'>–</span>";
  label += signedKronor(forecast);
  if (forecastPartial) label += '*';
  return label;
}

inline String spotNote(const SpotPrices::Value& amount, bool battery) {
  if (!amount.hasCost && !amount.hasIncome) return "";
  String label = "<p>Beloppen använder kvartens spotpris i SE3, exklusive moms och avgifter.";
  if (battery) label += " Urladdningen värderas till spotpriset.";
  if (amount.partial) label += " Delbelopp omfattar kvartar med pris.";
  if (amount.estimated) label += " Värdet för vissa kvartar är uppskattat.";
  return label + "</p>";
}

}  // namespace Dashboard
