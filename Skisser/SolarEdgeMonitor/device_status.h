#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_arduino_version.h>
#include <math.h>
#include <time.h>
#include "bitcoin_market.h"
#include "news.h"
#include "spot_prices.h"

namespace DeviceStatus {

constexpr char BUILD_ID[] = __DATE__ " " __TIME__;
constexpr char TIME_ZONE[] = "CET-1CEST,M3.5.0,M10.5.0/3";
constexpr time_t VALID_CLOCK = 1577836800;
constexpr uint32_t BTC_INTERVAL_MS = 5 * 60 * 1000;
constexpr uint32_t BTC_HISTORY_INTERVAL_MS = 60 * 60 * 1000;
constexpr size_t HISTORY_SIZE = 5;

struct Release {
  char build[sizeof(BUILD_ID)];
  uint32_t installedAt;
};

struct Quote {
  double usd;
  uint32_t receivedAt;
  bool unavailable;
  bool simulated;
  BitcoinMarket::Trend trend;
  double closing[BitcoinMarket::DAYS];
};

static Release releases[HISTORY_SIZE] = {};
static bool currentReleaseRecorded = false;
static Quote quote = {NAN, 0, false, false, {NAN, NAN}, {}};
static portMUX_TYPE quoteLock = portMUX_INITIALIZER_UNLOCKED;

inline String localTime(uint32_t timestamp) {
  const time_t instant = timestamp;
  struct tm local;
  char text[32];
  if (!localtime_r(&instant, &local) || !strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %Z", &local)) {
    return "Tid saknas";
  }
  return String(text);
}

inline void loadHistory() {
  setenv("TZ", TIME_ZONE, 1);
  tzset();
  Preferences settings;
  if (settings.begin("releases", true)) {
    if (settings.getBytesLength("history") == sizeof(releases)) {
      settings.getBytes("history", releases, sizeof(releases));
    }
    settings.end();
  }
  currentReleaseRecorded = releases[0].installedAt >= VALID_CLOCK
      && strncmp(releases[0].build, BUILD_ID, sizeof(BUILD_ID)) == 0;
}

inline void recordInstallation() {
  static uint32_t lastAttempt = 0;
  const time_t now = time(nullptr);
  if (currentReleaseRecorded || now < VALID_CLOCK || (lastAttempt && millis() - lastAttempt < 1000)) return;
  lastAttempt = millis();
  Release updated[HISTORY_SIZE] = {};
  memcpy(updated[0].build, BUILD_ID, sizeof(BUILD_ID));
  updated[0].installedAt = uint32_t(now);
  memcpy(updated + 1, releases, sizeof(releases) - sizeof(Release));
  Preferences settings;
  if (!settings.begin("releases", false)) return;
  currentReleaseRecorded = settings.putBytes("history", updated, sizeof(updated)) == sizeof(updated);
  settings.end();
  if (currentReleaseRecorded) memcpy(releases, updated, sizeof(releases));
}

inline String installationTime() {
  return currentReleaseRecorded ? localTime(releases[0].installedAt) : String();
}

inline String releaseSummary() {
  if (currentReleaseRecorded) return "Installerad " + installationTime();
  return "Byggd " + String(BUILD_ID);
}

inline String releaseHistory() {
  String content;
  if (!currentReleaseRecorded) content = "<li>Väntar på klocksynkronisering för den här installationen.</li>";
  for (const Release& release : releases) {
    if (release.installedAt < VALID_CLOCK) break;
    content += "<li>" + localTime(release.installedAt) + "</li>";
  }
  return content;
}

inline double fetchBitcoin(WiFiClientSecure& client) {
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(2500);
  http.setTimeout(3000);
  if (!http.begin(client, "https://api.coinbase.com/v2/prices/BTC-USD/spot")) {
    Serial.println("[BTC] Kunde inte starta kursfrågan till Coinbase.");
    return NAN;
  }
  const int status = http.GET();
  double price = NAN;
  if (status == HTTP_CODE_OK && http.getSize() <= 512) {
    const String body = http.getString();
    if (body.length() <= 512) price = BitcoinMarket::field(body, "\"amount\"");
  }
  if (isfinite(price)) {
    Serial.printf("[BTC] Coinbase: %.2f USD\n", price);
  } else if (status < 0) {
    Serial.printf("[BTC] Anslutningsfel: %s (%d)\n", HTTPClient::errorToString(status).c_str(), status);
  } else if (status != HTTP_CODE_OK) {
    Serial.printf("[BTC] Coinbase svarade med HTTP %d.\n", status);
  } else {
    Serial.println("[BTC] Coinbase gav ett oväntat kurssvar.");
  }
  http.end();
  return price;
}

inline double fetchEmulatorBitcoin(bool& simulated) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(4500);
  if (!http.begin(client, "http://192.0.2.10:8080/quote")) return NAN;
  const char* headers[] = {"X-Data-Source"};
  http.collectHeaders(headers, 1);
  const int status = http.GET();
  double price = NAN;
  if (status == HTTP_CODE_OK && http.getSize() > 0 && http.getSize() <= 32) {
    const String body = http.getString();
    const char* start = body.c_str();
    char* end = nullptr;
    const double value = strtod(start, &end);
    if (end != start && *end == '\0' && isfinite(value) && value > 0) price = value;
  }
  simulated = http.header("X-Data-Source") == "simulated";
  http.end();
  return price;
}

inline void bitcoinTask(void* context) {
  const bool emulated = *static_cast<const bool*>(context);
  WiFiClientSecure client;
  if (!emulated) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    client.useBuiltinCACertBundle();
#else
    extern const uint8_t caBundleStart[] asm("_binary_x509_crt_bundle_start");
    client.setCACertBundle(caBundleStart);
#endif
    client.setHandshakeTimeout(5);
  }
  bool clockMessageShown = false;
  bool hasHistory = false;
  uint32_t historyAt = 0;
  bool requestedNews = false;
  uint32_t newsAt = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED || (!emulated && time(nullptr) < VALID_CLOCK)) {
      if (WiFi.status() == WL_CONNECTED && !clockMessageShown) {
        Serial.println("[BTC] Väntar på klocksynkronisering innan kursen hämtas.");
        clockMessageShown = true;
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    bool simulated = false;
    const double price = emulated ? fetchEmulatorBitcoin(simulated) : fetchBitcoin(client);
    const uint32_t stamp = emulated ? 0 : uint32_t(time(nullptr));
    portENTER_CRITICAL(&quoteLock);
    if (isfinite(price)) {
      quote.usd = price;
      quote.receivedAt = stamp;
      quote.unavailable = false;
      quote.simulated = simulated;
    } else {
      quote.unavailable = true;
    }
    portEXIT_CRITICAL(&quoteLock);
    const auto change = BitcoinMarket::trend(client, emulated);
    portENTER_CRITICAL(&quoteLock);
    quote.trend = change;
    portEXIT_CRITICAL(&quoteLock);
    if (!hasHistory || millis() - historyAt >= BTC_HISTORY_INTERVAL_MS) {
      double closing[BitcoinMarket::DAYS] = {};
      hasHistory = BitcoinMarket::history(client, emulated, closing);
      historyAt = millis();
      portENTER_CRITICAL(&quoteLock);
      if (hasHistory) memcpy(quote.closing, closing, sizeof(closing));
      else memset(quote.closing, 0, sizeof(quote.closing));
      portEXIT_CRITICAL(&quoteLock);
    }
    if (!requestedNews || millis() - newsAt >= News::INTERVAL_MS) {
      requestedNews = true;
      newsAt = millis();
      News::poll(client, emulated);
    }
    SpotPrices::poll(client, emulated);
    SpotPrices::pollTomorrow(client, emulated);
    vTaskDelay(pdMS_TO_TICKS(BTC_INTERVAL_MS));
  }
}

inline Quote bitcoinQuote() {
  portENTER_CRITICAL(&quoteLock);
  const Quote snapshot = quote;
  portEXIT_CRITICAL(&quoteLock);
  return snapshot;
}

inline String bitcoinStatus(const Quote& snapshot, bool emulated) {
  if (emulated && isfinite(snapshot.usd)) {
    if (snapshot.unavailable) return "Senast kända kurs";
    return snapshot.simulated ? "Testvärde" : "Aktuell kurs";
  }
  if (!snapshot.receivedAt) return snapshot.unavailable ? "Kursen är otillgänglig" : "Väntar på första kursen";
  return (snapshot.unavailable ? "Senast kända " : "Hämtad ") + localTime(snapshot.receivedAt);
}

}  // namespace DeviceStatus
