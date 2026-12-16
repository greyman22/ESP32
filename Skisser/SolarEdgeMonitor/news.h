#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <freertos/semphr.h>
#include <utility>

namespace News {

constexpr unsigned LIMIT = 10;
constexpr uint32_t INTERVAL_MS = 10 * 60 * 1000;

struct Item {
  String title;
  String link;
};

struct Headlines {
  Item items[LIMIT];
  unsigned count = 0;
  bool unavailable = false;
};

static Headlines latest;
static SemaphoreHandle_t lock = nullptr;

inline String field(const String& item, const char* tag) {
  const String open = String("<") + tag + ">";
  const String close = String("</") + tag + ">";
  const int begin = item.indexOf(open);
  if (begin < 0) return {};
  const int end = item.indexOf(close, begin + open.length());
  if (end < 0) return {};
  String value = item.substring(begin + open.length(), end);
  value.trim();
  if (value.startsWith("<![CDATA[") && value.endsWith("]]>")) {
    return value.substring(9, value.length() - 3);
  }
  // Decode the XML entities once so HTML escaping can be applied independently.
  String decoded;
  decoded.reserve(value.length());
  for (unsigned i = 0; i < value.length(); ++i) {
    if (value[i] == '&') {
      const int semicolon = value.indexOf(';', i + 1);
      if (semicolon > 0 && unsigned(semicolon) - i <= 12) {
        const String entity = value.substring(i + 1, semicolon);
        unsigned long code = 0;
        if (entity == "amp") code = '&';
        else if (entity == "lt") code = '<';
        else if (entity == "gt") code = '>';
        else if (entity == "quot") code = '"';
        else if (entity == "apos") code = '\'';
        else if (entity.startsWith("#")) {
          const bool hex = entity[1] == 'x';
          const char* start = entity.c_str() + (hex ? 2 : 1);
          char* next = nullptr;
          code = strtoul(start, &next, hex ? 16 : 10);
          if (next == start || *next) code = 0;
        }
        if (code > 0 && code <= 0x10ffff && !(code >= 0xd800 && code <= 0xdfff)) {
          if (code < 0x80) decoded += char(code);
          else {
            if (code >= 0x10000) {
              decoded += char(0xf0 | (code >> 18));
              decoded += char(0x80 | ((code >> 12) & 0x3f));
            } else if (code >= 0x800) {
              decoded += char(0xe0 | (code >> 12));
            } else {
              decoded += char(0xc0 | (code >> 6));
            }
            if (code >= 0x800) decoded += char(0x80 | ((code >> 6) & 0x3f));
            decoded += char(0x80 | (code & 0x3f));
          }
          i = semicolon;
          continue;
        }
      }
    }
    decoded += value[i];
  }
  return decoded;
}

class RssReader : public Stream {
 public:
  Headlines headlines;

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* bytes, size_t count) override {
    size_t i = 0;
    for (; i < count && headlines.count < LIMIT && received < 256 * 1024; ++i, ++received) {
      const char byte = char(bytes[i]);
      if (!insideItem) {
        match = byte == "<item>"[match] ? match + 1 : byte == '<' ? 1 : 0;
        if (match == sizeof("<item>") - 1) {
          insideItem = true;
          match = 0;
          item = "";
        }
        continue;
      }
      // Descriptions and media metadata can be large. Skip an oversized item.
      if (item.length() < 16 * 1024) item += byte;
      else oversized = true;
      match = byte == "</item>"[match] ? match + 1 : byte == '<' ? 1 : 0;
      if (match == sizeof("</item>") - 1) {
        if (!oversized) addItem();
        insideItem = oversized = false;
        match = 0;
      }
    }
    return i;
  }

 private:
  String item;
  size_t received = 0;
  unsigned match = 0;
  bool insideItem = false;
  bool oversized = false;

  void addItem() {
    String title = field(item, "title");
    title.replace('\n', ' ');
    title.replace('\r', ' ');
    title.replace('\t', ' ');
    title.trim();
    String link = field(item, "link");
    link.trim();
    if (link.startsWith("http://www.svt.se/")) link = "https://" + link.substring(7);
    if (title.isEmpty() || title.length() > 500 || link.length() > 700 ||
        !link.startsWith("https://www.svt.se/nyheter/")) return;
    for (unsigned i = 0; i < headlines.count; ++i) {
      if (headlines.items[i].link == link) return;
    }
    headlines.items[headlines.count++] = {title, link};
  }
};

inline void poll(WiFiClientSecure& secure, bool emulated) {
  if (!lock) return;
  WiFiClient local;
  HTTPClient http;
  http.setConnectTimeout(2500);
  http.setTimeout(emulated ? 6000 : 3500);
  http.setReuse(false);
  http.setUserAgent("SolarEdgeMonitor RSS/1.0");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setRedirectLimit(2);
  const bool connected = emulated ? http.begin(local, "http://192.0.2.10:8080/news")
      : http.begin(secure, "https://www.svt.se/nyheter/rss.xml");
  RssReader reader;
  const int status = connected ? http.GET() : 0;
  const int transferred = status == HTTP_CODE_OK ? http.writeToStream(&reader) : -1;
  http.end();
  const unsigned count = reader.headlines.count;
  const bool received = count && (transferred >= 0 || count == LIMIT);
  xSemaphoreTake(lock, portMAX_DELAY);
  if (received) latest = std::move(reader.headlines);
  latest.unavailable = !received;
  xSemaphoreGive(lock);
  if (received) Serial.printf("[Nyheter] Hämtade %u rubriker.\n", count);
  else Serial.printf("[Nyheter] Kunde inte läsa SVT:s RSS-flöde (HTTP %d).\n", status);
}

inline Headlines snapshot() {
  if (!lock) return {};
  xSemaphoreTake(lock, portMAX_DELAY);
  const Headlines copy = latest;
  xSemaphoreGive(lock);
  return copy;
}

inline String escapeHtml(const String& text) {
  String escaped;
  escaped.reserve(text.length());
  for (unsigned i = 0; i < text.length(); ++i) {
    switch (text[i]) {
      case '&': escaped += "&amp;"; break;
      case '<': escaped += "&lt;"; break;
      case '>': escaped += "&gt;"; break;
      case '"': escaped += "&quot;"; break;
      case '\'': escaped += "&#39;"; break;
      default: escaped += text[i];
    }
  }
  return escaped;
}

}  // namespace News
