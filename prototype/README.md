# SL departures on ESP32

> **Ny version:** SL-tavlan för HUB75 LED-matris (128x32) finns i [`sl_departure_board/`](sl_departure_board/README.md). Beskrivningen nedan gäller den äldre OLED-versionen i `src/`.

## Hardware

- ESP32 Dev Module
- SSD1306 128x64 I2C OLED
- OLED VCC -> 3.3V
- OLED GND -> GND
- OLED SDA -> GPIO 21
- OLED SCL -> GPIO 22

## First run

1. Copy `include/secrets.example.h` to `include/secrets.h`.
2. Put your Wi-Fi name and password in `include/secrets.h`.
3. Open this folder in VS Code.
4. Connect the ESP32 by USB.
5. Use PlatformIO: Build, then Upload.
6. Open the serial monitor at 115200 if you need diagnostics.

The sketch requests site 9185 every 15 seconds, keeps only `METRO` departures, displays two, and caches the following two in memory for later use. It currently uses `setInsecure()` to simplify first testing; add certificate validation before deploying outside your home.

## Configure the station

After the ESP32 connects to Wi-Fi, open the configuration URL printed in the serial monitor. The page lets you change the station name and SL site ID. The settings are saved in flash and survive reboots. Use the PC prototype to find a site ID:

```text
python sl_test.py search <station name>
```

## Test without the OLED

The separate `esp32test` environment runs on the ESP32 without requiring the OLED. It prints the metro departures to Serial and serves the same station configuration page:

```text
pio run -e esp32test -t upload
pio device monitor -e esp32test
```

The station database is uploaded separately to LittleFS:

```text
pio run -e esp32test -t upload --upload-port COM4
pio run -e esp32test -t uploadfs --upload-port COM4
pio device monitor --port COM4 --baud 115200
```

Open the `Web GUI` URL printed in Serial from a device on the same Wi-Fi. Search SL stations, select `Use`, or enter a site ID directly. The page shows the available metro departures and refreshes every 15 seconds. The Serial monitor prints the same departures and a one-second countdown. SL's current API has no separate arrivals endpoint, so arrivals are not available from this integration. The normal `esp32dev` environment still builds the OLED firmware from `src/main.cpp`.
