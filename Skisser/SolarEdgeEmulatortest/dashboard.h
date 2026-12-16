#pragma once

#include <Arduino.h>
#include <math.h>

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

inline String page(const String& release, const String& history, const String& watts,
                   const String& solar, const String& bitcoin, const String& source,
                   const String& bitcoinStatus) {
  String html;
  html.reserve(3900);
  html = R"HTML(<!doctype html><html lang="sv"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="color-scheme" content="light"><title>Solpaneler</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f1f4ef;color:#19352e;font:16px/1.35 system-ui,sans-serif}
main{max-width:430px;margin:auto;padding:0 12px 12px}summary{cursor:pointer;list-style:none}summary::-webkit-details-marker{display:none}
summary:focus-visible{outline:2px solid #a34a15;outline-offset:2px}small{font-size:.77rem}
.release{margin:0 0 7px;font-size:.72rem;color:#3e554c}.release summary{display:flex;align-items:center;justify-content:space-between;gap:8px;min-height:32px}
.release ol{margin:0 0 7px;padding-left:22px}.release li{padding-bottom:4px}
.solar summary{display:flex;flex-direction:column;justify-content:center;align-items:flex-start;gap:3px;padding:12px 18px;
height:25vh;height:25svh;min-height:110px;max-height:167px;background:#153e32;color:#fff;border-radius:16px}
.solar summary>span:first-child{color:#d1e4d7;font-size:.84rem}.solar strong{font-size:clamp(2rem,10vw,3rem);line-height:1.04;font-variant-numeric:tabular-nums}
.solar strong small{font-size:1.05rem;color:#d1e4d7}.solar summary>span:last-child{font-size:.78rem;color:#ffdc94}.solar summary>span:last-child:after{content:'  +'}.solar[open] summary>span:last-child:after{content:'  −'}
.metrics,.btc{background:#fff;border-radius:14px;padding:10px 14px;margin-top:8px}.metrics p{margin:0 0 5px;font-size:.8rem}
table{width:100%;border-collapse:collapse;font-size:.82rem}th,td{padding:5px 0;border-top:1px solid #e1e9e3}th{text-align:left;font-weight:500}td{text-align:right;font-variant-numeric:tabular-nums}
.btc h2{margin:0;color:#43594e;font-size:.8rem;font-weight:600}.btc strong{font-size:1.45rem;font-variant-numeric:tabular-nums}.btc small{display:block;color:#43594e}
</style></head><body><main><details class="release"><summary><span id="release" data-live>)HTML";
  html += release;
  html += R"HTML(</span><span>Versionshistorik</span></summary><ol id="history" data-live>)HTML";
  html += history;
  html += R"HTML(</ol></details><details class="solar"><summary><span>Uteffekt just nu</span><strong><span id="watts" data-live>)HTML";
  html += watts;
  html += R"HTML(</span> <small>W</small></strong><span>Mer om solpanelerna</span></summary><div id="metrics" class="metrics" data-live>)HTML";
  html += solar;
  html += R"HTML(</div></details><section class="btc" aria-labelledby="btc-label"><h2 id="btc-label">Bitcoin (BTC)</h2><strong><span id="bitcoin" data-live>)HTML";
  html += bitcoin;
  html += R"HTML(</span> <small style="display:inline">USD</small></strong><small>)HTML";
  html += source;
  html += R"HTML( · <span id="btc-status" data-live>)HTML";
  html += bitcoinStatus;
  html += R"HTML(</span></small></section></main><script>
if (location.protocol === 'http:' || location.protocol === 'https:') {
  async function update() {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 6000);
    try {
      const response = await fetch(location.pathname, {cache:'no-store',signal:controller.signal});
      if (!response.ok) return;
      const doc = new DOMParser().parseFromString(await response.text(), 'text/html');
      for (const element of document.querySelectorAll('[data-live]')) {
        const fresh = doc.getElementById(element.id);
        if (fresh && fresh.innerHTML !== element.innerHTML) element.innerHTML = fresh.innerHTML;
      }
    } catch { /* Keep the last reading if the ESP32 is temporarily offline. */ }
    finally { clearTimeout(timeout); setTimeout(update, 15000); }
  }
  setTimeout(update, 15000);
}
</script></body></html>)HTML";
  return html;
}

}  // namespace Dashboard
