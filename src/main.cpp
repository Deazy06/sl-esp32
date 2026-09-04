#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <NTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <WebServer.h>

#include "secrets.h"

namespace {
constexpr int SCREEN_WIDTH = 128;
constexpr int SCREEN_HEIGHT = 64;
constexpr int OLED_RESET = -1;
constexpr uint8_t OLED_ADDRESS = 0x3C;
constexpr unsigned long UPDATE_INTERVAL = 15000;
constexpr size_t SITE_BUFFER_SIZE = 512;
constexpr size_t DISPLAY_COUNT = 2;
constexpr size_t CACHE_COUNT = 2;
constexpr uint8_t MODE_METRO = 1;
constexpr uint8_t MODE_BUS = 2;
constexpr uint8_t MODE_TRAM = 4;
constexpr uint8_t MODE_TRAIN = 8;
constexpr uint8_t DEFAULT_MODES = MODE_METRO | MODE_BUS | MODE_TRAM | MODE_TRAIN;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
WiFiUDP ntpUdp;
NTPClient clockClient(ntpUdp, "pool.ntp.org", 3600, 60000);
Preferences preferences;
WebServer server(80);
unsigned long lastUpdate = 0;
unsigned long lastTimerPrint = 0;
uint32_t siteId = 9185;
String stationName = "SKOGSKYRKOGARDEN";
String savedWifiSsid;
String savedWifiPassword;
bool setupMode = false;
uint8_t selectedModes = DEFAULT_MODES;

struct Departure {
  String mode;
  String line;
  String destination;
  String display;
};

Departure visibleDepartures[DISPLAY_COUNT];
Departure cachedDepartures[CACHE_COUNT];
size_t visibleCount = 0;
size_t cachedCount = 0;

void clearDepartures();

void showMessage(const String &title, const String &detail = "") {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(title);
  if (detail.length() > 0) {
    display.setCursor(0, 16);
    display.println(detail);
  }
  display.display();
}

bool tryConnectWifi(const String &ssid, const String &password) {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false);
  WiFi.begin(ssid.c_str(), password.c_str());
  Serial.printf("Connecting to WiFi '%s'\n", ssid.c_str());
  for (int attempt = 0; attempt < 60 && WiFi.status() != WL_CONNECTED; ++attempt) {
    delay(500);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("WiFi connected: ");
    Serial.println(WiFi.localIP());
    return true;
  }
  Serial.println("WiFi connection failed");
  WiFi.disconnect(false);
  return false;
}

void startSetupAccessPoint() {
  setupMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.disconnect(false);
  WiFi.softAP("SL-Board-Setup");
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  Serial.printf("Setup AP started at %s\n", WiFi.softAPIP().toString().c_str());
}

void loadConfiguration() {
  preferences.begin("departures", false);
  siteId = preferences.getUInt("site_id", 9185);
  stationName = preferences.getString("station", "SKOGSKYRKOGARDEN");
  selectedModes = preferences.getUChar("modes", DEFAULT_MODES);
  savedWifiSsid = preferences.getString("wifi_ssid", "");
  savedWifiPassword = preferences.getString("wifi_password", "");
}

void handleScanNetworks() {
  int networkCount = WiFi.scanNetworks();
  JsonDocument document;
  JsonArray networks = document.to<JsonArray>();
  for (int index = 0; index < networkCount; ++index) {
    JsonObject network = networks.add<JsonObject>();
    network["ssid"] = WiFi.SSID(index);
    network["rssi"] = WiFi.RSSI(index);
    network["auth"] = WiFi.encryptionType(index) == WIFI_AUTH_OPEN ? "open" : "secured";
  }
  String response;
  serializeJson(document, response);
  server.send(200, "application/json", response);
}

void handleSaveWifi() {
  JsonDocument document;
  DeserializationError error = deserializeJson(document, server.arg("plain"));
  String ssid = document["ssid"] | server.arg("ssid");
  String password = document["password"] | server.arg("password");

  if (error || ssid.length() == 0) {
    server.send(400, "text/plain", "Enter a valid Wi-Fi SSID.");
    return;
  }

  savedWifiSsid = ssid;
  savedWifiPassword = password;
  preferences.putString("wifi_ssid", savedWifiSsid);
  preferences.putString("wifi_password", savedWifiPassword);

  server.send(200, "application/json", "{\"status\":\"saved\"}");
  delay(500);

  if (tryConnectWifi(savedWifiSsid, savedWifiPassword)) {
    setupMode = false;
    WiFi.mode(WIFI_STA);
    Serial.printf("Redirecting to station dashboard at http://%s/\n", WiFi.localIP().toString().c_str());
  } else {
    startSetupAccessPoint();
  }
}

const char setupPage[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>Connect to Wi-Fi</title>
  <style>
    body { font-family: system-ui, sans-serif; background: #0f172a; color: #e2e8f0; margin: 0; display: grid; place-items: center; min-height: 100vh; }
    .card { width: min(92vw, 38rem); background: #111827; border: 1px solid #334155; border-radius: 16px; padding: 1.5rem; box-shadow: 0 16px 50px rgba(0,0,0,0.35); }
    h1 { margin-top: 0; font-size: 1.7rem; }
    label { display: block; margin-top: 1rem; font-weight: 600; }
    input, select, button { width: 100%; box-sizing: border-box; margin-top: .4rem; padding: .8rem .9rem; font: inherit; border-radius: 10px; border: 1px solid #475569; }
    input, select { background: #0b1120; color: #e2e8f0; }
    button { margin-top: 1.2rem; background: #22c55e; color: #06210d; border: none; font-weight: 700; cursor: pointer; }
    #status { min-height: 1.4rem; margin-top: 1rem; color: #93c5fd; }
    .small { font-size: .9rem; color: #cbd5e1; }
  </style>
</head>
<body>
  <div class="card">
    <h1>Connect the board to Wi‑Fi</h1>
    <p class="small">Choose a network below or type it manually.</p>
    <form id="wifiForm">
      <label for="ssid">Wi‑Fi SSID</label>
      <input id="ssid" name="ssid" type="text" placeholder="Your network name" required>
      <label for="networks">Available networks</label>
      <select id="networks">
        <option value="">Select a network</option>
      </select>
      <label for="password">Password</label>
      <input id="password" name="password" type="password" placeholder="Password">
      <button type="submit">Connect</button>
    </form>
    <div id="status" role="status"></div>
  </div>
  <script>
    const form = document.getElementById('wifiForm');
    const networksSelect = document.getElementById('networks');
    const ssidInput = document.getElementById('ssid');
    const status = document.getElementById('status');

    async function loadNetworks() {
      try {
        const response = await fetch('/api/scan');
        const list = await response.json();
        networksSelect.innerHTML = '<option value="">Select a network</option>' + list.map(item => <option value="${item.ssid}">${item.ssid}</option>).join('');
      } catch (error) {
        status.textContent = 'Unable to scan networks right now.';
      }
    }

    networksSelect.addEventListener('change', function () {
      if (this.value) {
        ssidInput.value = this.value;
      }
    });

    form.addEventListener('submit', async function (event) {
      event.preventDefault();
      status.textContent = 'Connecting...';
      const payload = JSON.stringify({ ssid: ssidInput.value.trim(), password: document.getElementById('password').value });
      const response = await fetch('/api/wifi', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: payload
      });
      if (response.ok) {
        status.textContent = 'Connected. Redirecting...';
        setTimeout(() => window.location.href = '/', 1200);
      } else {
        const message = await response.text();
        status.textContent = message || 'Could not save the Wi‑Fi settings.';
      }
    });

    loadNetworks();
  </script>
</body>
</html>
)rawliteral";

void handleRoot() {
  if (WiFi.getMode() == WIFI_AP || WiFi.status() != WL_CONNECTED) {
    server.send(200, "text/html", setupPage);
    return;
  }

  static const char page[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>SL departures</title>
  <style>
    :root { color-scheme: light; font-family: system-ui, sans-serif; }
    body { max-width: 62rem; margin: 0 auto; padding: 2rem 1rem; background: #f3f5f7; color: #17202a; }
    main { display: grid; grid-template-columns: minmax(18rem, 1fr) minmax(20rem, 1.3fr); gap: 0 2rem; background: white; padding: 1.5rem; border: 1px solid #d8dee4; border-radius: 8px; }
    h1 { margin-top: 0; font-size: 1.5rem; }
    h2 { margin: 1.5rem 0 .5rem; font-size: 1.1rem; }
    label { display: block; margin-top: 1rem; font-weight: 650; }
    input:not([type="checkbox"]) { box-sizing: border-box; width: 100%; margin-top: .4rem; padding: .7rem; font: inherit; border: 1px solid #aab4be; border-radius: 5px; }
    button { margin-top: 1.25rem; padding: .7rem 1rem; font: inherit; font-weight: 650; color: white; background: #1769aa; border: 0; border-radius: 5px; cursor: pointer; }
    .result, .departure { padding: .6rem 0; border-bottom: 1px solid #e4e8eb; }
    .result button { margin: 0 0 0 .5rem; padding: .3rem .6rem; font-size: .85rem; }
    .muted { color: #596773; }
    .controls { grid-column: 1; }
    .board { grid-column: 2; grid-row: 1; }
    .station-option { display: flex; justify-content: space-between; gap: 1rem; align-items: center; }
    .station-option button { flex: 0 0 auto; }
    #status { min-height: 1.5em; margin-top: 1rem; }
    @media (max-width: 700px) { main { display: block; } .board { margin-top: 2rem; } }
  </style>
</head>
<body>
  <main>
    <section class="controls">
      <h1>SL departure board</h1>
      <p class="muted">Next refresh in <strong id="timer">15</strong>s</p>
      <form id="search">
        <label for="query">Choose station</label>
        <input id="query" required maxlength="40" placeholder="Search all SL stations" autocomplete="off">
        <button type="submit">Search</button>
      </form>
      <div id="results"></div>
      <form id="config">
        <label for="station">Station name</label>
        <input id="station" required maxlength="32" autocomplete="off">
        <label for="siteId">SL site ID</label>
        <input id="siteId" required type="number" min="1" step="1">
        <label>Transport types</label>
        <label><input type="checkbox" name="mode" value="METRO"> Metro</label>
        <label><input type="checkbox" name="mode" value="BUS"> Bus</label>
        <label><input type="checkbox" name="mode" value="TRAM"> Tram</label>
        <label><input type="checkbox" name="mode" value="TRAIN"> Train</label>
        <button type="submit">Save station</button>
      </form>
      <p id="status" role="status"></p>
    </section>
    <section class="board">
      <h2 id="boardTitle">Departures</h2>
      <div id="departures" class="muted">Loading...</div>
    </section>
  </main>
  <script>
    const form = document.querySelector('#config');
    const search = document.querySelector('#search');
    const status = document.querySelector('#status');
    const results = document.querySelector('#results');
    const departures = document.querySelector('#departures');
    const timer = document.querySelector('#timer');
    let searchInProgress = false;
    let seconds = 15;
    let stations = [];
    function tick() { timer.textContent = seconds; seconds = seconds > 0 ? seconds - 1 : 15; }
    setInterval(tick, 1000);
    function normalize(value) { return value.normalize('NFKD').replace(/[\u0300-\u036f]/g, '').toLowerCase(); }
    function renderStations() {
      const query = normalize(document.querySelector('#query').value.trim());
      const matches = stations.filter(site => normalize(site.name).includes(query)).slice(0, 15);
      results.innerHTML = matches.length ? matches.map(site =>
        `<div class="result station-option"><span>${site.name} <span class="muted">${site.note ? '- ' + site.note : ''} (${site.id})</span></span><button type="button" data-id="${site.id}">Use</button></div>`
      ).join('') : 'No stations found.';
      results.querySelectorAll('button').forEach(button => button.addEventListener('click', () => {
        const site = stations.find(item => String(item.id) === button.dataset.id);
        document.querySelector('#station').value = site.name;
        document.querySelector('#siteId').value = site.id;
        form.requestSubmit();
      }));
    }
    fetch('/stations.jsonl').then(response => response.text()).then(text => {
      stations = text.trim().split('\n').map(line => JSON.parse(line));
    });
    async function loadDepartures() {
      if (searchInProgress) return;
      try {
        const response = await fetch('/api/departures');
        if (!response.ok) throw new Error(await response.text());
        const data = await response.json();
        document.querySelector('#boardTitle').textContent = data.station + ' departures';
        departures.innerHTML = data.departures.length ? data.departures.map(item =>
          `<div class="departure"><strong>${item.mode} ${item.line}</strong> -> ${item.destination}<br><span class="muted">${item.display}</span></div>`
        ).join('') : 'No metro departures found.';
        seconds = 15;
      } catch (error) { departures.textContent = 'Could not load departures: ' + error.message; }
    }
    setInterval(loadDepartures, 15000);
    fetch('/api/config').then(response => response.json()).then(config => {
      document.querySelector('#station').value = config.station;
      document.querySelector('#siteId').value = config.siteId;
      document.querySelectorAll('input[name="mode"]').forEach(input => input.checked = config.modes.includes(input.value));
      loadDepartures();
    });
    search.addEventListener('input', renderStations);
    search.addEventListener('submit', async event => {
      event.preventDefault();
      results.textContent = 'Searching...';
      searchInProgress = true;
      try {
        renderStations();
      } catch (error) { results.textContent = 'Search failed: ' + error.message; }
      finally { searchInProgress = false; loadDepartures(); }
    });
    form.addEventListener('submit', async event => {
      event.preventDefault();
      status.textContent = 'Saving...';
      const response = await fetch('/api/config', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({
          station: document.querySelector('#station').value,
          siteId: Number(document.querySelector('#siteId').value),
          modes: Array.from(document.querySelectorAll('input[name="mode"]:checked')).map(input => input.value)
        })
      });
      status.textContent = response.ok ? 'Saved. Refreshing departures.' : await response.text();
      if (response.ok) loadDepartures();
    });
  </script>
</body>
</html>
)rawliteral";
  server.send(200, "text/html", page);
}

void startWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/stations.jsonl", HTTP_GET, []() {
    File stations = LittleFS.open("/stations.jsonl", "r");
    if (!stations) {
      server.send(404, "text/plain", "Station database not found. Upload LittleFS.");
      return;
    }
    server.streamFile(stations, "application/x-ndjson");
    stations.close();
  });
  server.on("/api/config", HTTP_GET, handleGetConfiguration);
  server.on("/api/config", HTTP_POST, handleSaveConfiguration);
  server.on("/api/search", HTTP_GET, handleSearch);
  server.on("/api/departures", HTTP_GET, handleDepartures);
  server.on("/api/scan", HTTP_GET, handleScanNetworks);
  server.on("/api/wifi", HTTP_POST, handleSaveWifi);
  server.begin();
  Serial.println("Web server started");
}

void handleGetConfiguration() {
  JsonDocument document;
  document["station"] = stationName;
  document["siteId"] = siteId;
  JsonArray modes = document["modes"].to<JsonArray>();
  if (selectedModes & MODE_METRO) modes.add("METRO");
  if (selectedModes & MODE_BUS) modes.add("BUS");
  if (selectedModes & MODE_TRAM) modes.add("TRAM");
  if (selectedModes & MODE_TRAIN) modes.add("TRAIN");
  String response;
  serializeJson(document, response);
  server.send(200, "application/json", response);
}

bool fetchJson(const String &url, JsonDocument &document) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (!http.begin(client, url)) return false;
  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("HTTP error: %d\n", status);
    http.end();
    return false;
  }
  DeserializationError error = deserializeJson(document, http.getStream());
  http.end();
  return !error;
}

void normalizeText(const char *input, char *output, size_t outputSize) {
  size_t outputLength = 0;
  for (size_t index = 0; input[index] != '\0' && outputLength + 1 < outputSize; ++index) {
    unsigned char character = static_cast<unsigned char>(input[index]);
    if (character == 0xC3 && input[index + 1] != '\0') {
      unsigned char accent = static_cast<unsigned char>(input[++index]);
      if (accent == 0x85 || accent == 0xA5) character = 'a';
      else if (accent == 0x84 || accent == 0xA4) character = 'a';
      else if (accent == 0x96 || accent == 0xB6) character = 'o';
      else continue;
    }
    output[outputLength++] = static_cast<char>(tolower(character));
  }
  output[outputLength] = '\0';
}

bool fuzzyMatch(const char *name, const char *query) {
  if (strstr(name, query) != nullptr) return true;
  size_t nameLength = strlen(name);
  size_t queryLength = strlen(query);
  if (nameLength > 63 || queryLength > 63) return false;
  uint8_t previous[64] = {};
  uint8_t current[64] = {};
  uint8_t next[64] = {};
  for (size_t column = 0; column <= queryLength; ++column) previous[column] = column;
  for (size_t row = 1; row <= nameLength; ++row) {
    current[0] = row;
    for (size_t column = 1; column <= queryLength; ++column) {
      uint8_t cost = name[row - 1] == query[column - 1] ? 0 : 1;
      current[column] = min({static_cast<uint8_t>(current[column - 1] + 1),
                              static_cast<uint8_t>(previous[column] + 1),
                              static_cast<uint8_t>(previous[column - 1] + cost)});
      if (row > 1 && column > 1 && name[row - 1] == query[column - 2] && name[row - 2] == query[column - 1]) {
        current[column] = min(current[column], static_cast<uint8_t>(next[column - 2] + 1));
      }
    }
    memcpy(next, previous, sizeof(previous));
    memcpy(previous, current, sizeof(previous));
  }
  return previous[queryLength] <= 2;
}

bool searchSites(const String &query, JsonDocument &response) {
  File stations = LittleFS.open("/stations.jsonl", "r");
  if (!stations) return false;
  char wanted[64];
  normalizeText(query.c_str(), wanted, sizeof(wanted));
  JsonArray matches = response.to<JsonArray>();
  JsonDocument site;
  char line[512];
  while (stations.available()) {
    size_t length = stations.readBytesUntil('\n', line, sizeof(line) - 1);
    line[length] = '\0';
    if (length >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
      memmove(line, line + 3, length - 2);
      length -= 3;
    }
    if (length == 0) continue;
    site.clear();
    if (deserializeJson(site, line)) continue;
    char normalizedName[64];
    normalizeText(site["name"] | "", normalizedName, sizeof(normalizedName));
    if (fuzzyMatch(normalizedName, wanted)) {
      JsonObject match = matches.add<JsonObject>();
      match["id"] = site["id"];
      match["name"] = site["name"];
      match["note"] = site["note"] | "";
      if (matches.size() >= 10) break;
    }
  }
  stations.close();
  return true;
}

void handleSearch() {
  server.client().setTimeout(60000);
  String query = server.arg("q");
  if (query.length() == 0) {
    server.send(400, "text/plain", "Enter a station name.");
    return;
  }
  Serial.printf("Local station search started: %s, free heap: %u bytes\n", query.c_str(), ESP.getFreeHeap());
  JsonDocument response;
  if (!searchSites(query, response)) {
    server.send(502, "text/plain", "SL site search failed or timed out.");
    return;
  }
  String body;
  serializeJson(response, body);
  Serial.printf("Local station search complete: %u matches, free heap: %u bytes\n", static_cast<unsigned>(response.as<JsonArray>().size()), ESP.getFreeHeap());
  server.send(200, "application/json", body);
}

void handleDepartures() {
  JsonDocument response;
  response["station"] = stationName;
  response["siteId"] = siteId;
  JsonArray departures = response["departures"].to<JsonArray>();
  for (size_t index = 0; index < visibleCount; ++index) {
    JsonObject item = departures.add<JsonObject>();
    item["mode"] = visibleDepartures[index].mode;
    item["line"] = visibleDepartures[index].line;
    item["destination"] = visibleDepartures[index].destination;
    item["display"] = visibleDepartures[index].display;
  }
  for (size_t index = 0; index < cachedCount; ++index) {
    JsonObject item = departures.add<JsonObject>();
    item["mode"] = cachedDepartures[index].mode;
    item["line"] = cachedDepartures[index].line;
    item["destination"] = cachedDepartures[index].destination;
    item["display"] = cachedDepartures[index].display;
  }
  String body;
  serializeJson(response, body);
  server.send(200, "application/json", body);
}

void handleSaveConfiguration() {
  JsonDocument document;
  DeserializationError error = deserializeJson(document, server.arg("plain"));
  uint32_t requestedSiteId = document["siteId"] | 0UL;
  String requestedStation = document["station"] | "";
  uint8_t requestedModes = 0;
  for (const char *mode : document["modes"].as<JsonArray>()) {
    if (strcmp(mode, "METRO") == 0) requestedModes |= MODE_METRO;
    if (strcmp(mode, "BUS") == 0) requestedModes |= MODE_BUS;
    if (strcmp(mode, "TRAM") == 0) requestedModes |= MODE_TRAM;
    if (strcmp(mode, "TRAIN") == 0) requestedModes |= MODE_TRAIN;
  }
  if (error || requestedSiteId == 0 || requestedStation.length() == 0 || requestedStation.length() > 32 || requestedModes == 0) {
    server.send(400, "text/plain", "Enter a station name and a valid site ID.");
    return;
  }

  siteId = requestedSiteId;
  stationName = requestedStation;
  selectedModes = requestedModes;
  preferences.putUInt("site_id", siteId);
  preferences.putString("station", stationName);
  preferences.putUChar("modes", selectedModes);
  clearDepartures();
  lastUpdate = millis() - UPDATE_INTERVAL;
  server.send(200, "text/plain", "Saved");
}

void startWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/stations.jsonl", HTTP_GET, []() {
    File stations = LittleFS.open("/stations.jsonl", "r");
    if (!stations) {
      server.send(404, "text/plain", "Station database not found. Upload LittleFS.");
      return;
    }
    server.streamFile(stations, "application/x-ndjson");
    stations.close();
  });
  server.on("/api/config", HTTP_GET, handleGetConfiguration);
  server.on("/api/config", HTTP_POST, handleSaveConfiguration);
  server.on("/api/search", HTTP_GET, handleSearch);
  server.on("/api/departures", HTTP_GET, handleDepartures);
  server.begin();
  Serial.println("Web server started");
}

void clearDepartures() {
  visibleCount = 0;
  cachedCount = 0;
}

void storeDeparture(JsonObject departure) {
  JsonObject line = departure["line"];
  String mode = line["transport_mode"] | "";
  uint8_t modeFlag = mode == "METRO" ? MODE_METRO : mode == "BUS" ? MODE_BUS : mode == "TRAM" ? MODE_TRAM : mode == "TRAIN" ? MODE_TRAIN : 0;
  if ((selectedModes & modeFlag) == 0) {
    return;
  }

  Departure item{
      mode,
      String(line["designation"] | "?"),
      String(departure["destination"] | "?"),
      String(departure["display"] | "?")};

  if (visibleCount < DISPLAY_COUNT) {
    visibleDepartures[visibleCount++] = item;
  } else if (cachedCount < CACHE_COUNT) {
    cachedDepartures[cachedCount++] = item;
  }
}

bool fetchDepartures() {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = "https://transport.integration.sl.se/v1/sites/" + String(siteId) + "/departures";

  if (!http.begin(client, url)) {
    return false;
  }

  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("HTTP error: %d\n", status);
    http.end();
    return false;
  }

  String response = http.getString();
  http.end();

  JsonDocument document;
  DeserializationError error = deserializeJson(document, response);
  if (error) {
    Serial.println(error.c_str());
    return false;
  }

  clearDepartures();
  for (JsonObject departure : document["departures"].as<JsonArray>()) {
    storeDeparture(departure);
  }
  Serial.printf("Free heap: %u bytes\n", ESP.getFreeHeap());
  return true;
}

void drawDepartures() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(stationName.c_str());

  for (size_t index = 0; index < visibleCount; ++index) {
    int y = 16 + static_cast<int>(index) * 16;
    display.setCursor(0, y);
    display.printf("%s %s", visibleDepartures[index].line.c_str(), visibleDepartures[index].destination.c_str());
    display.setCursor(0, y + 8);
    display.printf("    %s", visibleDepartures[index].display.c_str());
  }

  unsigned long elapsed = millis() - lastUpdate;
  unsigned long remaining = elapsed < UPDATE_INTERVAL ? (UPDATE_INTERVAL - elapsed) / 1000 : 0;
  display.setCursor(88, 56);
  display.printf("%02lus", remaining);
  display.display();
}
}  // namespace

void setup() {
  Serial.begin(115200);
  loadConfiguration();
  if (!LittleFS.begin(false)) {
    Serial.println("LittleFS mount failed; upload the station database with -t uploadfs");
  }
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("OLED initialization failed");
    while (true) {
      delay(1000);
    }
  }

  if (savedWifiSsid.length() > 0) {
    if (!tryConnectWifi(savedWifiSsid, savedWifiPassword)) {
      startSetupAccessPoint();
    }
  } else {
    startSetupAccessPoint();
  }

  startWebServer();
  if (setupMode) {
    showMessage("Setup mode", "Connect to SL-Board-Setup");
    Serial.println("Setup mode enabled. Connect to SSID: SL-Board-Setup");
    return;
  }

  clockClient.begin();
  showMessage("Loading departures");
  fetchDepartures();
  lastUpdate = millis();
  drawDepartures();
}

void loop() {
  server.handleClient();
  clockClient.update();
  if (millis() - lastTimerPrint >= 1000) {
    unsigned long elapsed = millis() - lastUpdate;
    unsigned long remaining = elapsed < UPDATE_INTERVAL ? (UPDATE_INTERVAL - elapsed) / 1000 : 0;
    Serial.printf("Next refresh in %02lu seconds\n", remaining);
    lastTimerPrint = millis();
  }
  if (millis() - lastUpdate >= UPDATE_INTERVAL) {
    if (WiFi.status() != WL_CONNECTED) {
      connectWifi();
    }
    if (fetchDepartures()) {
      Serial.printf("Visible: %u, cached: %u\n", static_cast<unsigned>(visibleCount), static_cast<unsigned>(cachedCount));
    }
    lastUpdate = millis();
  }
  drawDepartures();
  delay(1000);
}
