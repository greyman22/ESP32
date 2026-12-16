# ESP32

Emulatorn finns i `Emulator/` och Arduino-skisserna finns i `Skisser/`. Kör `StartEmulator.cmd` för att starta emulatorn.

## Lokal konfiguration

Emulatorn läser `WifiNamn` och `WifiLosenord` från `.env` i projektroten. Lägg en `wifi_local.h` i både `Skisser/SolarEdgeMonitor/` och `Skisser/HelloWorldWifi/` för att bygga de skisserna med det lokala nätverket.

```cpp
#pragma once
const char* wifiNamn = "Ditt nätverksnamn";
const char* wifiLosenord = "Ditt wifi-lösenord";
```

Bygge av `SolarEdgeMonitor` i Arduino IDE använder även den lokala filen `Skisser/SolarEdgeMonitor/ota_ide_config.h` med `OTA_IDE_MD5` och `OTA_IDE_SHA256`. Projektets paketerade bygge använder i stället `Verktyg/ota-losenord.txt`. Lokala verktyg och mätdata ligger utanför Git.
