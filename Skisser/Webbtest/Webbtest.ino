#include <WiFi.h>
#include <WebServer.h>

WebServer server(80);

void setup() {
  Serial0.begin(115200);
  Serial0.println("Webbtest: ansluter till emulerat Wi-Fi");
  WiFi.mode(WIFI_STA);
  WiFi.begin("ESP32-Webbtest", "webbtest123");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
  }
  Serial0.print("Webbtest: IP ");
  Serial0.println(WiFi.localIP());
  server.on("/", HTTP_GET, []() {
    server.send(200, "text/plain; charset=utf-8", "Hej från ESP32");
  });
  server.begin();
  Serial0.println("Webbtest: HTTP redo på port 80");
}

void loop() {
  server.handleClient();
  delay(2);
}
