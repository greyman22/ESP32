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

## Inkrementella ESP32-byggen i emulatorn

Emulatorns byggknappar använder `Emulator/ide_projects.py`. Arduino CLI 1.0.4 och senare ska hantera sin egen permanenta byggcache (`Verktyg/arbete/emulator-builds/core-cache`); en explicit `--build-path` kopplar bort den gemensamma cachen. Byggscriptet använder därför `--output-dir` för att exportera programfiler separat till projektets `project-output` eller `ide-output`. Automatisk cache-rensning är avstängd, och oförändrade bibliotek och kärnan ska återanvändas när Arduino CLI bedömer deras beroenden som aktuella. Ändringar av verktyg eller bygginställningar kan kräva omkompilering.

`latest.zip` fortsätter att återanvändas direkt när skissens filer är oförändrade. Gamla `project-cache`-mappar lämnas orörda, men nya byggen använder CLI:s egen cache; första bygget efter övergången kan därför vara ett fullbygge. Byggloggen anger den nya cachesökvägen. Användaren bygger och laddar upp ESP32 själv.
