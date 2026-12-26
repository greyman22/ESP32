# ESP32 projektinstruktioner

- Användaren bygger och laddar upp ESP32-firmware själv. Ändra källkoden när det behövs, men starta inte firmwarebyggen, kompilering, syntaxkompilering eller OTA-uppladdning för ESP32 om användaren inte uttryckligen ber om det.
- Badger 2350 är ett separat delprojekt i `Badger2350/`. Den ska vara en ren visningsenhet som använder ESP32:s redan insamlade och beräknade data via ett lokalt skrivskyddat API. Ingen duplicerad extern inhämtning eller beräkningslogik på Badger.
- Emulatorn använder samma Badger-layout som den fysiska enheten. Simulerade värden får användas för design och test, men ska skiljas från livevärden.
- Nätverksinställningar och originalbackup för Badger får inte versionshanteras eller exponeras.
