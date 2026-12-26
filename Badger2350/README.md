# Badger 2350

Separat BadgeOS/MicroPython-app som ska visa ESP32:s redan insamlade data. Ingen separat inhämtning eller optimering av energiuppgifter.

## Test 01 – skärm

- `Firmware/esp32_display/`: kopiera hela appkatalogen till `D:\apps\esp32_display`.
- Mata ut Badger-enheten säkert. Välj `Esp32 Display` i BadgeOS-menyn och tryck B för att starta.
- Skärmen ska visa `BADGER 2350`, `ESP32 DISPLAY`, `TEST 01`, `DISPLAY READY` och fyra gråskalor.
- Förhandsvisningen i ESP32-emulatorn använder samma PNG-fil i originalupplösning. Starta om emulatorns server om den redan körs.
- Inget WiFi eller API används i test 01. `DISPLAY READY` bekräftar endast att appen visas, inte att nätverket fungerar.

## Utveckling

`python Badger2350/Display/render_test.py` återskapar testbilden och menyikonen. Originalbackup är lokal och undantagen från Git, eftersom den kan innehålla nätverksinställningar. Ändra inte originalapparna.

## Test 02 - WiFi och ESP32-data

Kopiera den uppdaterade appkatalogen till `D:\apps\esp32_display` och ersätt tidigare appfiler. `wifi_local.py` innehåller lokala nätverksinställningar och får inte versionshanteras eller delas. Originalets `secrets.py` behöver inte ändras.

Appen ansluter till WiFi och läser `http://192.168.1.198/api/battery` en gång vid start och vid tryck på B. ESP32:s egna värden för `battery_soc` och `watts` visas; ingen extern datakälla anropas. Vid fel visas WIFI FEL eller ESP32 FEL, alternativt föregående mätning markerad som gammal. WiFi stängs efter varje försök. Test 02 är avsiktligt manuellt, inte kontinuerligt.

Emulatorn använder samma layoutmodell i `display_model.py` och hämtar riktiga värden från ESP32 via sin lokala server (`/badger2350/live`). Den uppdateras varje minut när fliken är synlig, eller manuellt. Vid kontaktfel behålls tidigare mätning tydligt markerad som gammal; utan tidigare värden visas ett felmeddelande. Exempelbilden kan fortfarande genereras med `python Badger2350/Display/render_network_test.py`, men används inte i livevyn. Starta om emulatorservern efter kodändringar. Test 01:s statiska testbild finns kvar i appkatalogen. Nätverkstestet har ersatt dess startprogram.

## Förslag till startsida – husets förbrukning

Startsidan visar fyra effektflöden till och från huset, solpaneler, batteri (även laddningsnivå), elnät och billaddning. Testvärdena är simulerade och fältet husets effekt levereras i testpaketet, inte beräknat i Badger. Ingen ändring av ESP32-firmware och inget API-anrop i den simulerade vyn. Emulatorn visar startsidan som standard och kan växla till tidigare batterivy med riktiga värden. Den fysiska appens lokala källkod startar på förslaget; A väljer startsidan, B visar tidigare livebatteritest. Kopiera appen till enheten först när layouten ska provas fysiskt.

## Liveversion – femminutersuppdatering

ESP32:s nya skrivskyddade `GET /api/badger` (schema 1) projicerar data från befintlig insamling. `solar_w`, `grid_w` (positiv import), `battery_w` (positiv laddning), `battery_soc`, `car_w` och `house_w` motsvarar flödesdiagrammet. Otillgängliga värden är `null`. `price_hourly` är 24 lokala timmedel i öre/kWh, spotpris SE3 exklusive moms och avgifter; min/max/medel bygger på dagens ursprungliga kvartsvärden. Vid sommartidsbyte slås upprepad timme ihop och överhoppad timme lämnas tom. Ofullständig prisserie markeras och fullständiga dygnsstatistikvärden utelämnas.

Badger läser enbart detta API, direkt efter start, sedan var femte minut via RTC-alarm, och vid B-tryck. WiFi stängs efter hämtningen. Vid anslutningsfel återges föregående sparade värden med GAMLA DATA eller en tom skärm med INGA DATA. Inga demo-värden används som fallback. Emulatorns standardvy använder samma API och uppdateras varje femte minut; separat simulerat läge finns kvar för designarbete.

Installera först ny ESP32-firmware enligt projektets vanliga bygg- och OTA-flöde. Kopiera därefter den uppdaterade `Firmware/esp32_display` till `D:\apps\esp32_display`. Starta om emulatorservern efter backendändringen. Den fysiska enhetens RTC-sömn och livekommunikation behöver bekräftas på hårdvaran.

## Dagstotaler på startsidan

`/api/badger` inkluderar även dagens ackumulerade energi i Wh: `solar_day_wh`, `grid_in_day_wh`, `grid_out_day_wh`, `battery_in_day_wh`, `battery_out_day_wh`, `car_day_wh` och `house_day_wh`. De hämtas från ESP32:s befintliga dagshistorik; `day_partial` listar ofullständiga värden (visas med `*`). Saknade värden visas som `--`. Äldre schema-1-svar utan dagstotaler fungerar fortfarande.

Varje ruta visar momentan effekt i W och dagens energi i mindre text. För batteri och elnät betyder två tal med snedstreck in/ut; de delar samma enhet (Wh eller kWh). Prisgrafen ligger under husrutan och sammanfattar min, medel och max i öre/kWh.

Användaren bygger och laddar upp ESP32 själv, se projektets `AGENTS.md`.

Enstaka saknade eller ogiltiga avläsningar visas som `--` utan att övriga värden försvinner. Om `/api/badger` inte ger några användbara värden används det äldre `/api/battery` som reserv för batteriets effekt och laddningsnivå. Vid normal drift görs bara ett API-anrop. Vid första start visas anslutningsstatus och vid fel visas WIFI FEL eller ESP32 FEL, om inga tidigare värden finns.

Prisgrafens aktuella timme markeras med svart stapel och en liten markering under grafen. Timmen baseras på ESP32:s befintliga Unix-tidsstämpel med svensk sommar-/vintertid. Markeringen utelämnas vid gammal eller saknad tid.

WiFi stängs ned och verifieras efter varje hämtning, även vid fel och när appen avslutas: `disconnect()`, `active(False)`, kontroll med `active()`. Avstängningen görs före rendering och RTC-vila. Om den inte kan bekräftas visas WIFI FEL och Badger försöker igen innan nästa hämtning eller viloläge.
