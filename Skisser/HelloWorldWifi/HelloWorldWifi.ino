#include <WiFi.h>
#include <WebServer.h>

WebServer server(80);

#include "wifi_local.h"

void setup() {
  Serial.begin(115200);
  WiFi.begin(wifiNamn, wifiLosenord);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
  }

  server.on("/", []() {
    server.send(200, "text/plain; charset=utf-8",
                "Hej! Den här sidan kommer från din ESP32.");
  });

  server.begin();
}

void loop() {
  server.handleClient();
}