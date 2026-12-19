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

inline String energyChart(const EnergyHistory::View& view, bool daily, bool battery) {
  const auto* bins = daily ? view.days : view.today.bins;
  const int count = daily ? EnergyHistory::DAYS : view.today.count;
  double highest = 0;
  bool present = false, partial = false;
  for (int i = 0; i < count; ++i) {
    const auto& bin = bins[i];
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
    const auto& bin = bins[i];
    if (bin.seconds || bin.secondSeconds || daily) {
      uint32_t expected = EnergyHistory::QUARTER_SECONDS;
      if (daily) {
        const auto start = EnergyHistory::midnight(stamp);
        expected = EnergyHistory::nextMidnight(start) - start;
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
        partial |= incomplete;
        rows += "<td>" + energyLabel(value) + (incomplete ? "*" : "") + "</td>";
        const int height = highest > 0 ? max(1, int(lround(60 * value / highest))) : 1;
        const double width = groupWidth / 2.0;
        html += "<rect class=\"";
        html += series ? "energy-discharge" : "energy-charge";
        if (incomplete) html += " partial";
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
  html += "<details class=\"energy-values\"><summary>Visa mätvärden</summary><table><thead><tr><th>";
  html += daily ? "Dag" : "Kvart från";
  html += "</th><th>";
  html += first;
  html += " (kWh)</th><th>";
  html += second;
  html += " (kWh)</th></tr></thead><tbody>" + rows + "</tbody></table></details></figure>";
  return html;
}

inline String todayEnergy(const EnergyHistory::View& view, bool battery) {
  const auto& today = view.days[EnergyHistory::DAYS - 1];
  if (!battery) return today.seconds ? "Idag " + energyLabel(today.first) + "&nbsp;kWh från nätet" : "Idag – kWh från nätet";
  String label = "Idag in ";
  label += today.seconds ? String(today.first / 1000, 1) : "–";
  label += " · ut ";
  label += today.secondSeconds ? String(today.second / 1000, 1) : "–";
  label.replace('.', ',');
  label += "&nbsp;kWh";
  return label;
}

inline String kronor(double number) {
  String label(fabs(number) < 0.005 ? 0.0 : number, 2);
  label.replace('.', ',');
  return label + "&nbsp;kr";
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
  if (amount.partial) label += " <span>(delbelopp)</span>";
  return label;
}

inline String batteryNet(const SpotPrices::Value& amount) {
  String label;
  if (amount.hasCost && amount.hasIncome) {
    const double net = amount.income - amount.cost;
    label = net < -0.005 ? "Underskott " : net >= 0.005 ? "Överskott " : "Netto ";
    label += kronor(fabs(net));
  } else if (amount.hasCost) {
    label = "Laddning " + kronor(amount.cost);
  } else if (amount.hasIncome) {
    label = "Urladdning " + kronor(amount.income);
  }
  if (amount.partial && !label.isEmpty()) label += " (delbelopp)";
  return label;
}

inline String batteryForecast(double net, bool partial, const char* missing) {
  if (!isfinite(net)) return String("Prognos: ") + missing;
  String label = "Dygnsprognos ";
  if (net >= 0.005) label += '+';
  else if (net <= -0.005) label += "−";
  label += kronor(fabs(net));
  if (partial) label += '*';
  return label;
}

inline String spotNote(const SpotPrices::Value& amount, bool battery) {
  if (!amount.hasCost && !amount.hasIncome) return "";
  String label = "<p>Beloppen använder kvartens spotpris i SE3, exklusive moms och avgifter.";
  if (battery) label += " Urladdningen värderas till spotpriset.";
  if (amount.partial) label += " Delbelopp omfattar kvartar med pris.";
  return label + "</p>";
}

}  // namespace Dashboard
