#include <WiFi.h>
#include <WebServer.h>
#include <math.h>
#include "dashboard.h"
#include "device_status.h"
#include "solar_history.h"
#include "battery_meter.h"
#include "battery_schedule.h"
#include "modbus_tcp.h"
#include "quarter_archive.h"
#include "tax_ledger.h"
#include "badger_data.h"
#include <esp_ota_ops.h>
#include <esp_partition.h>

// Projektets paketerade bygge lägger till OTA-tjänsten separat.
#if !__has_include("ota_config.h")
#include <ArduinoOTA.h>
#include <esp_arduino_version.h>
#include "ota_ide_config.h"
#endif

#include "wifi_local.h"
const IPAddress inverter(192, 168, 1, 236);
constexpr uint16_t port = 1502;
constexpr uint8_t unitId = 1;
constexpr uint32_t pollMs = 15000;
constexpr uint16_t firstRegister = 40083;
constexpr uint16_t countRegisters = 40107 - firstRegister + 1;

WebServer server(80);
// The web server runs handlers one at a time. Keep chart buffers off its task stack.
static EnergyHistory::View gridEnergy;
static EnergyHistory::View batteryEnergy;
static SpotPrices::Snapshot spotPrices;
static EnergyHistory::Recorder solarQuarters;
static EnergyHistory::Day solarDay;
uint16_t registers[countRegisters] = {};
uint16_t transaction = 0;
uint32_t lastPoll, lastGood;
bool hasSample = false;
bool emulated = false;
String statusText = "Väntar på första avläsningen.";

using ModbusTcp::readExact;
using ModbusTcp::wordAt;

uint16_t reg(uint16_t address) {
  return registers[address - firstRegister];
}

String pollInverter() {
  WiFiClient client;
  const IPAddress target = emulated ? IPAddress(192, 0, 2, 10) : inverter;
  const uint16_t targetPort = emulated ? 1502 : port;
  if (!client.connect(target, targetPort, 1500)) return "Anslutningen till växelriktaren misslyckades.";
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
  if (!emulated) {
    const uint32_t wh = (uint32_t(reg(40093)) << 16) | reg(40094);
    const int16_t scale = int16_t(reg(40095));
    if (wh != UINT32_MAX && scale >= -10 && scale <= 10) {
      const double totalWh = wh * pow(10.0, scale);
      SolarHistory::record(totalWh / 1000.0);
      solarQuarters.record(time(nullptr), totalWh, 0, NAN, false);
    }
  }
  return "Avläsning lyckades.";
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

void snapshotEnergy(bool battery, EnergyHistory::View& view) {
  BatteryMeter::snapshot(emulated, battery, view);
  if (!emulated) {
    QuarterArchive::fillEnergyDay(view, battery);
    QuarterArchive::attachMoney(view, battery);
  }
}

void setChargingStatus() {
  if (server.header("X-Charging-Control") != "dashboard") {
    server.send(403, "text/plain", "");
    return;
  }
  const String status = server.arg("mode");
  if (status != "on" && status != "off") {
    server.send(400, "text/plain", "");
    return;
  }
  server.send(P1Meter::setChargingStatus(status == "on") ? 204 : 503, "text/plain", "");
}

double solarWatts() {
  const uint16_t power = reg(40083);
  const int16_t scale = int16_t(reg(40084));
  return hasSample && millis() - lastGood < 3 * pollMs && power != 0x8000 && scale >= -10 && scale <= 10
      ? int16_t(power) * pow(10.0, scale) : NAN;
}

void showBadgerData() {
  const auto now = SpotPrices::displayTime();
  const auto today = EnergyHistory::midnight(now);
  // Reuse cached readings, and the same price cache/archive as the dashboard.
  BatteryMeter::snapshot(emulated, true, batteryEnergy);
  BatteryMeter::snapshot(emulated, false, gridEnergy);
  if (!emulated) {
    QuarterArchive::fillEnergyDay(batteryEnergy, true);
    QuarterArchive::fillEnergyDay(gridEnergy, false);
  }
  if (today) QuarterArchive::fillSpotPrices(today, spotPrices);
  else spotPrices = {};
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", BadgerData::json(solarWatts(), P1Meter::snapshot(), batteryEnergy,
      spotPrices, today, now, emulated, SolarHistory::snapshot(), gridEnergy));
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
  const double watts = solarWatts();
  const auto bitcoin = DeviceStatus::bitcoinQuote();
  const String release = emulated ? "Testbygge " + String(DeviceStatus::BUILD_ID) : DeviceStatus::releaseSummary();
  const String history = emulated ? "<li>" + String(DeviceStatus::BUILD_ID) + "</li>" : DeviceStatus::releaseHistory();
  const char* source = bitcoin.simulated ? "Simulerad kurs" : "Coinbase · spotpris";
  const String change = Dashboard::change24h(bitcoin.trend.open, bitcoin.trend.last);
  const String charts = "<div class=\"week\">"
      + Dashboard::marketChart(bitcoin.closing, BitcoinMarket::DAYS, 7, bitcoin.usd)
      + "</div><div class=\"month\">"
      + Dashboard::marketChart(bitcoin.closing, BitcoinMarket::DAYS, 30, bitcoin.usd) + "</div>";
  const auto solarEnergy = SolarHistory::snapshot();
  const auto today = EnergyHistory::midnight(time(nullptr));
  if (!solarQuarters.copyDay(today, solarDay)) solarDay = {};
  QuarterArchive::fillSolarDay(today, solarDay);
  snapshotEnergy(false, gridEnergy);
  snapshotEnergy(true, batteryEnergy);
  if (emulated || !today) SpotPrices::snapshot(spotPrices);
  else QuarterArchive::fillSpotPrices(today, spotPrices);
  bool forecastPartial = false;
  const char* forecastMissing = "";
  const auto forecast = BatterySchedule::forecastBalance(batteryEnergy, spotPrices, time(nullptr), forecastPartial,
                                                         forecastMissing);
  const String dashboard = Dashboard::page(release, history,
      watts, page, Dashboard::wholeNumber(bitcoin.usd), source,
      DeviceStatus::bitcoinStatus(bitcoin, emulated), change, charts,
      solarEnergy, solarDay,
      P1Meter::snapshot(), News::snapshot(), gridEnergy, batteryEnergy, spotPrices, !emulated,
      forecast, forecastPartial, forecastMissing,
      BatterySchedule::weatherStatus(time(nullptr)));
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/html; charset=utf-8", dashboard);
}

void showPowerTrace() {
  static P1Meter::PowerSample samples[P1Meter::POWER_TRACE_SAMPLES];
  const unsigned count = P1Meter::copyPowerTrace(samples);
  String json;
  if (!json.reserve(2 + count * 48)) {
    server.send(503, "text/plain", "För lite ledigt minne för effektloggen.");
    return;
  }
  json = "[";
  for (unsigned i = 0; i < count; ++i) {
    if (i) json += ',';
    json += '[';
    json += String(samples[i].timestamp);
    for (auto watts : samples[i].watts) {
      json += ',';
      json += watts == P1Meter::MISSING_POWER ? String("null") : String(watts);
    }
    json += ']';
  }
  json += ']';
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void showSolarEnergy() {
  server.sendHeader("Cache-Control", "no-store");
  const auto data = SolarHistory::snapshot();
  const time_t stamp = time(nullptr);
  if (!data.day || (!emulated && (stamp < SolarHistory::VALID_CLOCK || data.day != SolarHistory::calendarDay(stamp)))) {
    server.send(503, "text/plain; charset=utf-8", "Kortet väntar på aktuella energivärden.");
    return;
  }
  server.send(200, "text/plain; charset=utf-8", SolarHistory::wireValue(data, server.uri().endsWith("/today")));
}

void showEnergyHistory() {
  const bool battery = server.uri() == "/api/battery";
  auto& data = battery ? batteryEnergy : gridEnergy;
  snapshotEnergy(battery, data);
  server.sendHeader("Cache-Control", "no-store");
  bool available = isfinite(data.watts) || isfinite(data.batterySoc);
  for (const auto& day : data.days) available |= day.seconds > 0;
  if (!data.today.start || (battery && !available)) {
    server.send(503, "application/json", "{\"error\":\"Energikälla saknas eller väntar på mätdata.\"}");
    return;
  }
  server.send(200, "application/json", EnergyHistory::json(data, !battery && server.arg("coverage") == "2"));
}

void showBuildStatus() {
  static String runningDigest;
  if (runningDigest.isEmpty()) {
    uint8_t bytes[32];
    const esp_partition_t* partition = esp_ota_get_running_partition();
    if (partition && esp_partition_get_sha256(partition, bytes) == ESP_OK) {
      const char hex[] = "0123456789abcdef";
      runningDigest.reserve(64);
      for (uint8_t byte : bytes) {
        runningDigest += hex[byte >> 4];
        runningDigest += hex[byte & 0x0f];
      }
    }
  }
  String json = "{\"version\":\"" + String(DeviceStatus::BUILD_ID) + "\",\"imageSha256\":\"";
  json += runningDigest;
  json += "\",\"installed\":\"";
  json += DeviceStatus::installationTime();
  json += "\"}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

bool readEmulatorProfile() {
  // The emulator answers this startup prompt on UART0. The board defaults to live data.
  constexpr char reply[] = "ESP32-EMU/1\n";
  size_t matched = 0;
  Serial0.begin(115200);
  Serial0.println("SolarEdge: emulatorprofil?");
  const uint32_t started = millis();
  while (millis() - started < 350) {
    const int incoming = Serial0.read();
    if (incoming < 0) {
      delay(1);
    } else if (incoming == reply[matched]) {
      if (++matched == sizeof(reply) - 1) return true;
    } else {
      matched = incoming == reply[0] ? 1 : 0;
    }
  }
  return false;
}

Print& monitorLog() {
  return emulated ? static_cast<Print&>(Serial0) : static_cast<Print&>(Serial);
}

void setup() {
  Serial.begin(115200);
  emulated = readEmulatorProfile();
  if (!emulated) {
    DeviceStatus::loadHistory();
    SolarHistory::load();
    solarQuarters.begin("solar-quarter", false);
    QuarterArchive::begin();
    CarChargeHistory::begin(QuarterArchive::ready);
    TaxLedger::begin();
  } else {
    setenv("TZ", DeviceStatus::TIME_ZONE, 1);
    tzset();
  }
  News::lock = xSemaphoreCreateMutex();
  if (xTaskCreate(DeviceStatus::bitcoinTask, "BTC", 8192, &emulated, 1, nullptr) != pdPASS) {
    monitorLog().println("[BTC] Kunde inte starta kursavläsningen.");
  }
#if !__has_include("ota_config.h")
  if (!emulated) {
    ArduinoOTA.setHostname("solaredge-monitor");
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 3, 1)
    ArduinoOTA.setPasswordHash(OTA_IDE_SHA256);
#else
    ArduinoOTA.setPasswordHash(OTA_IDE_MD5);
#endif
  }
#endif
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (emulated) {
    WiFi.begin("ESP32-Webbtest", "webbtest123");
    if (xTaskCreate(SolarHistory::emulatorTask, "Solhist", 6144, nullptr, 1, nullptr) != pdPASS) {
      monitorLog().println("[Sol] Kunde inte starta hämtningen av solhistorik.");
    }
  }
  else WiFi.begin(wifiNamn, wifiLosenord);
  P1Meter::lock = xSemaphoreCreateMutex();
  P1Meter::history.begin("grid-quarter", false);
  if (!P1Meter::lock || xTaskCreate(P1Meter::task, "P1", 12288, &emulated, 1, nullptr) != pdPASS) {
    monitorLog().println("[P1] Kunde inte starta mätaravläsningen.");
  }
  BatteryMeter::history.begin("bat-power", true);
  BatteryMeter::lock = xSemaphoreCreateMutex();
  BatteryMeter::dongleLock = xSemaphoreCreateMutex();
  if (!BatteryMeter::lock || xTaskCreate(BatteryMeter::task, "Battery", 12288, &emulated, 1, nullptr) != pdPASS) {
    monitorLog().println("[Batteri] Kunde inte starta insamlingen.");
  }
  server.on("/", showPage);
  server.on("/api/solar-energy/today", HTTP_GET, showSolarEnergy);
  server.on("/api/solar-energy/history", HTTP_GET, showSolarEnergy);
  server.on("/api/grid-energy", HTTP_GET, showEnergyHistory);
  server.on("/api/battery", HTTP_GET, showEnergyHistory);
  server.on("/api/badger", HTTP_GET, showBadgerData);
  BatterySchedule::routes(server, emulated);
  server.on("/api/build", HTTP_GET, showBuildStatus);
  if (!emulated) {
    server.on("/api/p1-power", HTTP_GET, showPowerTrace);
    server.on("/api/car-charging", HTTP_POST, setChargingStatus);
    server.on("/api/car-charging", HTTP_GET, [] {
      server.sendHeader("Cache-Control", "no-store");
      server.send(200, "text/html; charset=utf-8", Dashboard::carChargeTable());
    });
    const char* headers[] = {"X-Quarter-Archive", "X-Charging-Control", "X-Battery-Schedule"};
    server.collectHeaders(headers, 3);
    QuarterArchive::routes(server);
    TaxLedger::routes(server);
  }
}

void loop() {
  static bool online = false;
  if (!emulated) {
    QuarterArchive::poll(P1Meter::history, solarQuarters);
    TaxLedger::poll();
  }
  if (WiFi.status() != WL_CONNECTED) {
    if (online) {
#if !__has_include("ota_config.h")
      if (!emulated) ArduinoOTA.end();
#endif
      server.stop();
    }
    online = false;
    delay(10);
    return;
  }
  if (!online) {
    online = true;
    server.begin();
    if (!emulated) {
      configTzTime(DeviceStatus::TIME_ZONE, "pool.ntp.org", "time.cloudflare.com");
#if !__has_include("ota_config.h")
      ArduinoOTA.begin();
      Serial.println("OTA redo: solaredge-monitor.local");
#endif
    }
    monitorLog().print("Webbsida: http://");
    monitorLog().println(WiFi.localIP());
    lastPoll = millis() - pollMs;
  }
#if !__has_include("ota_config.h")
  if (!emulated) ArduinoOTA.handle();
#endif
  if (!emulated) DeviceStatus::recordInstallation();
  server.handleClient();
  if (millis() - lastPoll >= pollMs) {
    lastPoll = millis();
    statusText = pollInverter();
    monitorLog().print("[Sol] ");
    monitorLog().println(statusText);
  }
  delay(1);
}
