# SL-avgångstavla, HUB75 LED-matris

ESP32 + 2 × 64×32 HUB75-paneler (128×32) som visar live-avgångar från SL. Rad 1–2 visar nästa två avgångar, rad 3 rullar störningar eller senare avgångar. Wi-Fi, station och transportslag ställs in via en webbsida på tavlan.

Författare: Deazy06

## Hårdvara

ESP32 Dev Module (dual-core) och två kedjade 64×32 HUB75-paneler.

| Signal | GPIO | Signal | GPIO |
|--------|------|--------|------|
| R1 | 25 | A | 23 |
| G1 | 27 | B | 19 |
| B1 | 26 | C | 5 |
| R2 | 14 | D | 17 |
| G2 | 13 | E | – |
| B2 | 12 | LAT | 4 |
| CLK | 16 | OE | 18 |

## Bibliotek (Arduino IDE)

- ESP32-HUB75-MatrixPanel-I2S-DMA
- ArduinoJson version 7

WiFi, HTTPClient, WebServer, LittleFS och Preferences ingår i ESP32-kärnan.

## Komma igång

1. Klona repot och öppna `sl-esp32.ino` i Arduino IDE. Mappen måste heta `sl-esp32`, samma som filen, vilket den gör när du klonar.
2. Valfritt: kopiera `secrets.example.h` till `secrets.h` och fyll i Wi-Fi. Annars ställer du in Wi-Fi via webbsidan.
3. Ladda upp koden till kortet.
4. Ladda upp stationslistan: mappen `data/` i repots rot innehåller `stations.jsonl`. Installera pluginet [arduino-littlefs-upload](https://github.com/earlephilhower/arduino-littlefs-upload) (Arduino IDE 2.2.1 eller nyare), stäng Serial Monitor och kör "Upload LittleFS" med Ctrl+Shift+P.

Utan steg 4 fungerar tavlan, men stationssökningen på webbsidan saknar data. Du kan då skriva in station och site-id manuellt.

## Wi-Fi och webbgränssnitt

- Har tavlan inget Wi-Fi sparat startar den nätverket `SL-Board-Setup`. Anslut och öppna `http://192.168.4.1/`.
- Tavlan hittas sedan på IP-adressen som skrivs i Serial Monitor (115200 baud), eller på `http://sl-tavla.local/` om din enhet stöder mDNS.
- Wi-Fi måste vara 2.4 GHz.
- Sidan `/wifi` byter nätverk, och `/` väljer station och transportslag. Inställningarna sparas i flash.

## Hur det fungerar

- `loop()` ritar bara skärmen, ungefär var 35:e ms, med dubbelbuffring.
- All nätverkstrafik körs i en egen FreeRTOS-task, så HTTPS-anrop hackar inte rullningen.
- Avgångar hämtas var 15:e sekund, störningar var 60:e.
- Förlorad anslutning eller misslyckade anrop visar status på skärmen, och senast kända avgångar ligger kvar.
- Ingen API-nyckel behövs, SL:s API:er är öppna. TLS använder `setInsecure()`, så lägg till certifikatkontroll innan tavlan används utanför hemmet.

Inställningar som `FETCH_INTERVAL_MS`, `DEFAULT_SITE_ID` och `INCLUDE_DETAILS` finns överst i `.ino`-filen.

## Station och site-id

`data/stations.jsonl` har en JSON-rad per station: `{"id":9185,"name":"Skogskyrkogården","note":""}`. Du kan också slå upp site-id med Python-prototypen: `python prototype/sl_test.py search <namn>`.

## Prototyper

Mappen [`prototype/`](prototype/README.md) innehåller de tidigare versionerna: Python-skriptet `sl_test.py` och en PlatformIO-version för en 128×64 OLED-skärm. De används inte av tavlan.
