#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

namespace BitcoinMarket {

constexpr int DAYS = 30;
constexpr int DAY_SECONDS = 86400;
constexpr char PRODUCT[] = "https://api.exchange.coinbase.com/products/BTC-USD";
constexpr char EMULATOR[] = "http://192.0.2.10:8080";

struct Trend {
  double open;
  double last;
};

inline bool usable(double value) { return isfinite(value) && value > 0; }

inline bool getText(WiFiClient& client, const String& url, int limit, String& body) {
  client.stop();
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(2500);
  http.setTimeout(4500);
  if (!http.begin(client, url)) return false;
  const bool ok = http.GET() == HTTP_CODE_OK && http.getSize() <= limit;
  if (ok) body = http.getString();
  http.end();
  return ok && body.length() <= unsigned(limit) && !body.isEmpty();
}

inline double field(const String& body, const char* key) {
  const int name = body.indexOf(key);
  const int colon = name < 0 ? -1 : body.indexOf(':', name + strlen(key));
  if (colon < 0) return NAN;
  const char* number = body.c_str() + colon + 1;
  while (isspace(static_cast<unsigned char>(*number))) ++number;
  if (*number++ != '"') return NAN;
  char* end = nullptr;
  const double value = strtod(number, &end);
  return end != number && *end == '"' && usable(value) ? value : NAN;
}

inline bool csv(const String& body, double* values, size_t count) {
  const char* next = body.c_str();
  for (size_t i = 0; i < count; ++i) {
    char* end = nullptr;
    const double value = strtod(next, &end);
    const char delimiter = i + 1 < count ? ',' : '\0';
    if (end == next || *end != delimiter || !isfinite(value) || value < 0) return false;
    values[i] = value;
    next = end + 1;
  }
  return true;
}

inline Trend trend(WiFiClientSecure& secure, bool emulated) {
  String body;
  if (emulated) {
    WiFiClient client;
    double values[2];
    if (getText(client, String(EMULATOR) + "/trend", 128, body) && csv(body, values, 2)) {
      return {values[0], values[1]};
    }
  } else if (getText(secure, String(PRODUCT) + "/stats", 1024, body)) {
    return {field(body, "\"open\""), field(body, "\"last\"")};
  }
  return {NAN, NAN};
}

inline bool candleRows(const String& body, time_t start, double* closing) {
  const char* array = strchr(body.c_str(), '[');
  if (!array) return false;
  for (const char* row = strchr(array + 1, '['); row; row = strchr(row + 1, '[')) {
    const char* next = row + 1;
    double values[6];
    for (size_t i = 0; i < 6; ++i) {
      char* end = nullptr;
      values[i] = strtod(next, &end);
      if (end == next || !isfinite(values[i])) return false;
      while (isspace(static_cast<unsigned char>(*end))) ++end;
      if (*end != (i < 5 ? ',' : ']')) return false;
      next = end + 1;
    }
    if (values[0] < start || values[0] >= start + DAYS * DAY_SECONDS || !usable(values[4])) continue;
    const int offset = int(values[0] - start);
    if (offset % DAY_SECONDS == 0) closing[offset / DAY_SECONDS] = values[4];
  }
  return true;
}

inline bool history(WiFiClientSecure& secure, bool emulated, double* closing) {
  String body;
  if (emulated) {
    WiFiClient client;
    if (!getText(client, String(EMULATOR) + "/history", 1024, body) || !csv(body, closing, DAYS)) return false;
  } else {
    const time_t end = time(nullptr) / DAY_SECONDS * DAY_SECONDS;
    const time_t start = end - DAYS * DAY_SECONDS;
    char from[22], to[22];
    struct tm day;
    if (!gmtime_r(&start, &day) || !strftime(from, sizeof(from), "%Y-%m-%dT00:00:00Z", &day)
        || !gmtime_r(&end, &day) || !strftime(to, sizeof(to), "%Y-%m-%dT00:00:00Z", &day)) return false;
    const String url = String(PRODUCT) + "/candles?granularity=86400&start=" + from + "&end=" + to;
    if (!getText(secure, url, 8192, body) || !candleRows(body, start, closing)) return false;
  }
  int samples = 0;
  for (int i = 0; i < DAYS; ++i) samples += usable(closing[i]);
  return samples >= 2;
}

}  // namespace BitcoinMarket
