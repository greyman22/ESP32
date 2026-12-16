#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <rom/ets_sys.h>
#include "ota_config.h"

static void otaService(void*) {
  bool started = false;
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      if (!started) {
        ArduinoOTA.setPasswordHash(OTA_PASSWORD_HASH);
        ArduinoOTA.begin();
        ets_printf("ESP32-PROJEKT OTA/1 %s\n", PROJECT_NAME);
        started = true;
      }
      ArduinoOTA.handle();
    } else if (started) {
      ArduinoOTA.end();
      started = false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

extern "C" void __real__Z5setupv();
extern "C" void __wrap__Z5setupv() {
  ets_printf("Startar %s\n", PROJECT_NAME);
  if (xTaskCreate(otaService, "OTA", 8192, nullptr, 2, nullptr) != pdPASS)
    ESP.restart();
  __real__Z5setupv();
}
