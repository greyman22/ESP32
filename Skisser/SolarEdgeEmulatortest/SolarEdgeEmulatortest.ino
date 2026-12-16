#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <math.h>
#include "dashboard.h"

const char* wifiNamn = "ESP32-Webbtest";
const char* wifiLosenord = "webbtest123";
// Reserverad testadress för en framtida lokal Modbus-testserver.
const IPAddress inverter(192, 0, 2, 10);
constexpr uint16_t port = 1502;
constexpr uint8_t unitId = 1;
constexpr uint32_t pollMs = 15000;
constexpr uint16_t firstRegister = 40083;
constexpr uint16_t countRegisters = 40107 - firstRegister + 1;

WebServer server(80);
uint16_t registers[countRegisters] = {};
uint16_t transaction = 0;
uint32_t lastPoll, lastGood;
bool hasSample = false;
String statusText = "Väntar på första avläsningen.";

struct BitcoinQuote {
  double usd;
  bool simulated;
  bool failed;
};

BitcoinQuote bitcoinQuote = {NAN, false, false};
portMUX_TYPE bitcoinLock = portMUX_INITIALIZER_UNLOCKED;

void pollBitcoin(void*) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(1500);
    http.setTimeout(4500);
    double price = NAN;
    bool simulated = false;
    if (http.begin(client, "http://192.0.2.10:8080/quote")) {
      const char* headers[] = {"X-Data-Source"};
      http.collectHeaders(headers, 1);
      if (http.GET() == HTTP_CODE_OK && http.getSize() > 0 && http.getSize() <= 32) {
        const String body = http.getString();
        char* end = nullptr;
        const double amount = strtod(body.c_str(), &end);
        if (end != body.c_str() && *end == '\0' && isfinite(amount) && amount > 0) price = amount;
      }
      simulated = http.header("X-Data-Source") == "simulated";
      http.end();
    }
    portENTER_CRITICAL(&bitcoinLock);
    if (isfinite(price)) bitcoinQuote = {price, simulated, false};
    else bitcoinQuote.failed = true;
    portEXIT_CRITICAL(&bitcoinLock);
    vTaskDelay(pdMS_TO_TICKS(5 * 60 * 1000));
  }
}

uint16_t wordAt(const uint8_t* p) {
  return (uint16_t(p[0]) << 8) | p[1];
}

bool readExact(WiFiClient& client, uint8_t* dest, size_t length) {
  uint32_t start = millis();
  size_t used = 0;
  while (used < length && millis() - start < 2000) {
    int available = client.available();
    if (available > 0) {
      int n = client.read(dest + used, min(size_t(available), length - used));
      if (n <= 0) return false;
      used += n;
    } else if (!client.connected()) {
      return false;
    } else {
      delay(1);
    }
  }
  return used == length;
}

String pollInverter() {
  WiFiClient client;
  if (!client.connect(inverter, port, 1500)) return "Anslutningen till växelriktaren misslyckades.";
  ++transaction;
  // Modbus TCP, funktion 03. SolarEdges adresser i kolumnen base 0.
  uint8_t request[] = {uint8_t(transaction >> 8), uint8_t(transaction), 0, 0, 0, 6, unitId, 3,
                       uint8_t(firstRegister >> 8), uint8_t(firstRegister), 0, uint8_t(countRegisters)};
  if (client.write(request, sizeof(request)) != sizeof(request)) return "Kunde inte skicka läsfrågan.";
  uint8_t header[9];
  if (!readExact(client, header, sizeof(header))) return "Inget fullständigt Modbus-svar. Kontrollera Unit ID och port.";
  if (wordAt(header) != transaction || wordAt(header + 2) != 0 || header[6] != unitId)
    return "Svaret har oväntat transaktions- eller enhets-ID.";
  if (header[7] == 0x83 && wordAt(header + 4) == 3)
    return String("Växelriktaren skickade Modbus-felkod ") + String(header[8]);
  uint8_t data[countRegisters * 2];
  if (header[7] != 3 || header[8] != sizeof(data) || wordAt(header + 4) != sizeof(data) + 3)
    return "Oväntat format på Modbus-svaret.";
  if (!readExact(client, data, sizeof(data))) return "Modbus-svaret avbröts.";
  for (size_t i = 0; i < countRegisters; ++i) registers[i] = wordAt(data + 2*i);
  lastGood = millis();
  hasSample = true;
  return "Avläsning lyckades.";
}

uint16_t reg(uint16_t address) {
  return registers[address - firstRegister];
}

String scaled(double raw, uint16_t sfAddress, int decimals) {
  int16_t exponent = int16_t(reg(sfAddress));
  if (exponent < -10 || exponent > 10 || isnan(raw)) return "Saknas";
  String value(raw * pow(10.0, exponent), decimals);
  value.replace('.', ',');
  return value;
}

void row(String& page, const char* label, const String& value) {
  page += "<tr><th>"; page += label; page += "</th><td>"; page += value; page += "</td></tr>";
}

String stateName(uint16_t code) {
  const char* names[] = {"Avstängd", "Viloläge", "Startar", "Producerar", "Effektbegränsad",
                         "Stänger av", "Fel", "Vänteläge"};
  if (code >= 1 && code <= 8) return names[code - 1];
  if (code == 0xffff) return "Saknas";
  return String("Statuskod ") + String(code);
}

void showPage() {
  String page;
  page.reserve(800);
  page = "<p>";
  page += statusText;
  page += "</p>";
  if (hasSample) {
    page += "<p>Senast mottagna värden, för ";
    page += String((millis() - lastGood) / 1000);
    page += " s sedan.</p><table>";
    uint32_t wh = (uint32_t(reg(40093)) << 16) | reg(40094);
    row(page, "Aktiv AC-effekt (W)", scaled(reg(40083) == 0x8000 ? NAN : int16_t(reg(40083)), 40084, 0));
    row(page, "Producerad energi totalt (kWh)", scaled(wh == 0 ? NAN : wh / 1000.0, 40095, 2));
    row(page, "Nätfrekvens (Hz)", scaled(reg(40085) == 0xffff ? NAN : reg(40085), 40086, 2));
    row(page, "Kylflänsens temperatur (°C)", scaled(reg(40103) == 0x8000 ? NAN : int16_t(reg(40103)), 40106, 1));
    row(page, "Driftstatus", stateName(reg(40107)));
    page += "</table>";
  }
  const uint16_t power = reg(40083);
  const int16_t scale = int16_t(reg(40084));
  const double watts = hasSample && power != 0x8000 && scale >= -10 && scale <= 10
      ? int16_t(power) * pow(10.0, scale) : NAN;
  const String buildTime = String(__DATE__) + " " + __TIME__;
  portENTER_CRITICAL(&bitcoinLock);
  const BitcoinQuote bitcoin = bitcoinQuote;
  portEXIT_CRITICAL(&bitcoinLock);
  const char* priceSource = !isfinite(bitcoin.usd) ? "BTC/USD"
      : bitcoin.simulated ? "Simulerad kurs" : "Coinbase · spotpris";
  const char* priceStatus = bitcoin.failed ? (isfinite(bitcoin.usd) ? "Senast kända kurs" : "Kursen är otillgänglig")
      : !isfinite(bitcoin.usd) ? "Väntar på första kursen"
      : bitcoin.simulated ? "Testvärde" : "Aktuell kurs";
  const String dashboard = Dashboard::page("Testbygge " + buildTime, "<li>" + buildTime + "</li>",
      Dashboard::wholeNumber(watts), page, Dashboard::wholeNumber(bitcoin.usd), priceSource, priceStatus);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/html; charset=utf-8", dashboard);
}

void setup() {
  Serial0.begin(115200);
  if (xTaskCreate(pollBitcoin, "BTC", 6144, nullptr, 1, nullptr) != pdPASS) {
    bitcoinQuote.failed = true;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifiNamn, wifiLosenord);
  server.on("/", showPage);
}

void loop() {
  static bool online = false;
  if (WiFi.status() != WL_CONNECTED) {
    if (online) server.stop();
    online = false;
    delay(10);
    return;
  }
  if (!online) {
    online = true;
    server.begin();
    Serial0.print("Webbsida: http://");
    Serial0.println(WiFi.localIP());
    lastPoll = millis() - pollMs;
  }
  server.handleClient();
  if (millis() - lastPoll >= pollMs) {
    lastPoll = millis();
    statusText = pollInverter();
    Serial0.println(statusText);
  }
  delay(1);
}
