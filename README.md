# SL departure board

A wall display that shows live departures from Stockholm's public transport (SL). It runs on an ESP32 with two 64x32 LED panels side by side.

- **Rows 1 and 2:** the next two departures
- **Row 3:** scrolling disruption messages, or later departures when there are none

You set the Wi-Fi, station and transport types from a web page on the board. The display text is in Swedish, and the web page is in English.

## Hardware

- ESP32 board with two cores (I use a D1 R32)
- Two chained 64x32 HUB75 panels (mine are P2.5)

| Signal | GPIO | Signal | GPIO |
|--------|------|--------|------|
| R1 | 25 | A | 23 |
| G1 | 27 | B | 19 |
| B1 | 26 | C | 5 |
| R2 | 14 | D | 17 |
| G2 | 13 | E | not used |
| B2 | 12 | LAT | 4 |
| CLK | 16 | OE | 18 |

If the picture is upside down, change `setRotation(2)` to `setRotation(0)` in `sl-esp32.ino`.

## Libraries

Install these in the Arduino IDE:

- ESP32-HUB75-MatrixPanel-I2S-DMA
- ArduinoJson 7

Everything else comes with the ESP32 core.

## Setup

1. Clone the repo and open `sl-esp32.ino` in the Arduino IDE. Keep the folder name `sl-esp32`, because it has to match the file name.
2. Upload the sketch to the board.
3. Upload the station list in `data/`. Install the [arduino-littlefs-upload](https://github.com/earlephilhower/arduino-littlefs-upload) plugin (needs Arduino IDE 2.2.1 or newer), close the Serial Monitor, press Ctrl+Shift+P and run "Upload LittleFS".
4. Connect to the Wi-Fi network `SL-Board-Setup`, open `http://192.168.4.1/` and enter your Wi-Fi details. The network must be 2.4 GHz.
5. Open `http://sl-tavla.local/` and pick your station. If that address doesn't work, use the IP address shown in the Serial Monitor (115200 baud).

If you skip step 3, the board still works, but you can't search for stations. You have to type in the station name and site ID yourself.

You can also set the Wi-Fi in code: copy `secrets.example.h` to `secrets.h` and fill it in before you upload.

## Finding a site ID

Each line in `data/stations.jsonl` is one station:

```json
{"id":9185,"name":"Skogskyrkogården","note":""}
```

You can also search with the Python prototype:

```
python prototype/sl_test.py search <name>
```

## How it works

- The main loop only draws the display, about every 35 ms. Networking and the web page run in separate FreeRTOS tasks on the other core, so slow requests don't make the scrolling stutter.
- Departures update every 15 seconds and disruptions every 60 seconds.
- If the connection drops, the board shows a status message and keeps the last known departures.
- Settings are saved in flash, so they survive a restart.

You can change the update interval, default station and amount of disruption text at the top of `sl-esp32.ino`.

## Security

SL's APIs are open, so you don't need an API key. The board doesn't check TLS certificates (`setInsecure()`), and the web page has no password. Only use it on a network you trust.

## Prototypes

[`prototype/`](prototype/README.md) has the earlier versions: a Python script and a PlatformIO build for a small OLED display. The board doesn't use them.

Made by [Deazy06](https://github.com/Deazy06).
