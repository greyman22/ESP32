#pragma once

#include <Arduino.h>
#include <math.h>
#include "news.h"
#include "p1_meter.h"
#include "solar_history.h"
#include "energy_charts.h"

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

inline String carChargingSummary(const P1Meter::Reading& grid) {
  if (!grid.available || grid.stale) return "Billaddning · mätdata saknas";
  if (!grid.carCharging.watts) return "Billaddning · ingen upptäckt";
  String label = "<strong>Trolig billaddning</strong> · " + kwh(grid.carCharging.watts / 1000) + "&nbsp;kW";
  if (grid.carCharging.phase) label += " · L" + String(grid.carCharging.phase);
  return label;
}

inline String solarToday(const SolarHistory::Snapshot& energy) {
  const auto today = energy.days[SolarHistory::DAYS - 1];
  if (!energy.day || !isfinite(today.kwh)) return "Idag —";
  return "Idag " + kwh(today.kwh) + "&nbsp;kWh" + (today.partial ? "*" : "");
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

inline String page(const String& release, const String& history, const String& watts,
                   const String& solar, const String& bitcoin, const String& source,
                   const String& bitcoinStatus, const String& change, const String& charts,
                   const String& solarHeadline, const String& solarEnergy,
                   const P1Meter::Reading& grid, const News::Headlines& news,
                   const EnergyHistory::View& gridEnergy, const EnergyHistory::View& battery,
                   const SpotPrices::Snapshot& spotPrices) {
  const auto gridMoney = SpotPrices::value(gridEnergy, spotPrices);
  const auto batteryMoney = SpotPrices::value(battery, spotPrices);
  String html;
  html.reserve(8600);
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
.solar>summary{background:#153e32;color:#fff}
.solar-heading{display:flex;justify-content:space-between;align-items:baseline;gap:6px;width:100%;color:#d1e4d7;font-size:.84rem}.solar-heading small{white-space:nowrap;color:#ffdc94;font-variant-numeric:tabular-nums}
.solar strong{font-size:clamp(2rem,10vw,3rem);line-height:1.04;font-variant-numeric:tabular-nums}
.solar strong small{font-size:1.05rem;color:#d1e4d7}
.metrics{background:#fff;border-radius:14px;padding:10px 14px;margin-top:8px}.metrics p{margin:0 0 5px;font-size:.8rem}
.grid{background:#e2eee8}
.grid-reading{font-size:.84rem}.grid-reading strong{font-size:1.35rem;font-variant-numeric:tabular-nums}
.grid-reading small{display:inline-block;margin-left:.4em;color:#43594e}.grid-reading .grid-stale{color:#8b3614;font-weight:600}
.car-charging{color:#43594e}.car-charging strong{color:#14584d}
.grid table,.grid p{margin:6px 0 0;font-size:.82rem}.grid .solar-tech{margin-top:7px}
.grid.battery{background:#e8eaf4}.energy-periods{font-size:.8rem}
.energy-periods label{margin-right:8px}.energy-chart{background:#fff;margin:6px 0 0;padding:8px;border-radius:10px}
.energy-chart svg{display:block;width:100%;margin-top:5px}.energy-chart text{font:8px system-ui;fill:#3e554c}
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
</style></head><body><main><details class="news"><summary aria-label="Senaste nyheter"><span class="news-icon" aria-hidden="true"></span><span id="news-ticker" class="news-window" data-live>)HTML";
  html += newsTicker(news);
  html += R"HTML(</span></summary><ol id="news-list" data-live>)HTML";
  html += newsList(news);
  html += R"HTML(</ol></details><details class="tile solar"><summary><span class="solar-heading"><span>Uteffekt just nu</span><small id="solar-today" data-live>)HTML";
  html += solarHeadline;
  html += R"HTML(</small></span><strong><span id="watts" data-live>)HTML";
  html += watts;
  html += R"HTML(</span> <small>W</small></strong></summary><div id="solar-energy-chart" data-live>)HTML";
  html += solarEnergy;
  html += R"HTML(</div><details class="solar-tech"><summary>Tekniska värden</summary><div id="metrics" class="metrics" data-live>)HTML";
  html += solar;
  html += R"HTML(</div></details></details><details class="tile grid"><summary><h2>Elnät just nu</h2><span id="grid-reading" class="grid-reading" data-live role="status">)HTML";
  html += gridSummary(grid);
  html += R"HTML(</span><small id="grid-today" class="tile-meta" data-live>)HTML";
  html += todayEnergy(gridEnergy, false);
  html += R"HTML(</small><small id="grid-money" class="tile-meta" data-live>)HTML";
  html += todayMoney(gridMoney, false);
  html += R"HTML(</small><small id="car-charging" class="tile-meta car-charging" data-live role="status">)HTML";
  html += carChargingSummary(grid);
  html += R"HTML(</small></summary><div class="tile-detail"><div class="energy-periods" role="group" aria-label="Period för utbyte med elnätet">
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
  html += R"HTML(</div></details></div></details><details class="tile grid battery"><summary><h2>Batteri</h2><span id="battery-reading" class="grid-reading" data-live role="status">)HTML";
  html += batterySummary(battery);
  html += R"HTML(</span><small id="battery-today" class="tile-meta" data-live>)HTML";
  html += todayEnergy(battery, true);
  html += R"HTML(</small><small id="battery-money" class="tile-meta" data-live>)HTML";
  html += todayMoney(batteryMoney, true);
  html += R"HTML(</small></summary><div class="tile-detail"><div class="energy-periods" role="group" aria-label="Period för batteriet">
<input id="battery-quarter" name="battery-period" type="radio" checked><label for="battery-quarter">Idag per kvart</label>
<input id="battery-ten" name="battery-period" type="radio"><label for="battery-ten">10 dagar</label>
<div id="battery-quarter-chart" class="energy-quarter" data-live>)HTML";
  html += energyChart(battery, false, true);
  html += R"HTML(</div><div id="battery-daily-chart" class="energy-daily" data-live>)HTML";
  html += energyChart(battery, true, true);
  html += R"HTML(</div></div><div id="battery-energy-source" data-live>)HTML";
  if (battery.estimated) html += "<p>Energivärdena beräknas från uppmätt batterieffekt.</p>";
  html += spotNote(batteryMoney, true);
  html += R"HTML(</div></div></details><details class="tile btc" aria-labelledby="btc-label"><summary><h2 id="btc-label">Bitcoin (BTC)</h2><strong><span id="bitcoin" data-live>)HTML";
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
  async function update() {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 6000);
    try {
      const response = await fetch(location.pathname, {cache:'no-store',signal:controller.signal});
      if (!response.ok) return;
      const doc = new DOMParser().parseFromString(await response.text(), 'text/html');
      let changed = false;
      for (const element of document.querySelectorAll('[data-live]')) {
        const fresh = doc.getElementById(element.id);
        if (fresh && fresh.innerHTML !== element.innerHTML) {
          if (element.id === 'watts' || element.id === 'bitcoin' || element.id === 'solar-today' ||
              element.id === 'grid-reading' || element.id === 'battery-reading' || element.id === 'car-charging' ||
              element.id.endsWith('-money') || element.id.endsWith('-today')) changed = true;
          const valuesOpen = element.querySelector('.energy-values')?.open;
          element.innerHTML = fresh.innerHTML;
          if (valuesOpen) element.querySelector('.energy-values')?.setAttribute('open', '');
        }
      }
      reportPreview(changed);
    } catch { /* Keep the last reading if the ESP32 is temporarily offline. */ }
    finally { clearTimeout(timeout); setTimeout(update, 15000); }
  }
  reportPreview(false);
  setTimeout(update, 15000);
}
</script></body></html>)HTML";
  return html;
}

}  // namespace Dashboard
