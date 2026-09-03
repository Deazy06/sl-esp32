#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "secrets.h"

namespace {
constexpr uint32_t DEFAULT_SITE_ID = 9185;
constexpr unsigned long UPDATE_INTERVAL = 15000;
constexpr size_t SITE_BUFFER_SIZE = 512;
constexpr size_t MAX_DEPARTURES = 16;
constexpr uint8_t MODE_METRO = 1;
constexpr uint8_t MODE_BUS = 2;
constexpr uint8_t MODE_TRAM = 4;
constexpr uint8_t MODE_TRAIN = 8;
constexpr uint8_t DEFAULT_MODES = MODE_METRO | MODE_BUS | MODE_TRAM | MODE_TRAIN;

Preferences preferences;
WebServer server(80);
unsigned long lastUpdate = 0;
unsigned long lastTimerPrint = 0;
uint32_t siteId = DEFAULT_SITE_ID;
String stationName = "SKOGSKYRKOGARDEN";
uint8_t selectedModes = DEFAULT_MODES;

struct Departure {
  String mode;
  String line;
  String destination;
  String display;
};

Departure departures[MAX_DEPARTURES];
size_t departureCount = 0;

void loadConfiguration() {
  preferences.begin("departures", false);
  siteId = preferences.getUInt("site_id", DEFAULT_SITE_ID);
  stationName = preferences.getString("station", "SKOGSKYRKOGARDEN");
  selectedModes = preferences.getUChar("modes", DEFAULT_MODES);
}

void handleRoot() {
  static const char page[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>SL departure test</title>
  <style>
    body { max-width: 62rem; margin: 0 auto; padding: 2rem 1rem; background: #f3f5f7; color: #17202a; font-family: system-ui, sans-serif; }
    main { display: grid; grid-template-columns: minmax(18rem, 1fr) minmax(20rem, 1.3fr); gap: 0 2rem; padding: 1.5rem; background: white; border: 1px solid #d8dee4; border-radius: 8px; }
    h1 { margin-top: 0; font-size: 1.5rem; }
    h2 { margin: 1.5rem 0 .5rem; font-size: 1.1rem; }
    label { display: block; margin-top: 1rem; font-weight: 650; }
    input:not([type="checkbox"]) { box-sizing: border-box; width: 100%; margin-top: .4rem; padding: .7rem; font: inherit; border: 1px solid #aab4be; border-radius: 5px; }
    button { margin-top: 1.25rem; padding: .7rem 1rem; font: inherit; font-weight: 650; color: white; background: #1769aa; border: 0; border-radius: 5px; }
    .result, .departure { padding: .6rem 0; border-bottom: 1px solid #e4e8eb; }
    .result button { margin: 0 0 0 .5rem; padding: .3rem .6rem; font-size: .85rem; }
    .muted { color: #596773; }
    .controls { grid-column: 1; }
    .board { grid-column: 2; grid-row: 1; }
    .station-option { display: flex; justify-content: space-between; gap: 1rem; align-items: center; }
    .station-option button { flex: 0 0 auto; }
    #status { min-height: 1.5em; }
    @media (max-width: 700px) { main { display: block; } .board { margin-top: 2rem; } }
  </style>
</head>
<body>
  <main>
    <section class="controls">
      <h1>SL departure test</h1>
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
          siteId: Number(document.querySelector('#siteId').value)
          ,modes: Array.from(document.querySelectorAll('input[name="mode"]:checked')).map(input => input.value)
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
  JsonArray responseDepartures = response["departures"].to<JsonArray>();
  for (size_t index = 0; index < departureCount; ++index) {
    JsonObject item = responseDepartures.add<JsonObject>();
    item["mode"] = departures[index].mode;
    item["line"] = departures[index].line;
    item["destination"] = departures[index].destination;
    item["display"] = departures[index].display;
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
  lastUpdate = millis() - UPDATE_INTERVAL;
  server.send(200, "text/plain", "Saved");
  Serial.printf("Configuration changed: %s (site %lu)\n", stationName.c_str(), static_cast<unsigned long>(siteId));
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
}

void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("Connecting to Wi-Fi '%s'", WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print('.');
  }
  Serial.println();
  Serial.printf("Web GUI: http://%s/\n", WiFi.localIP().toString().c_str());
}

void printDepartures() {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = "https://transport.integration.sl.se/v1/sites/" + String(siteId) + "/departures";
  Serial.printf("\nFetching %s\n", url.c_str());

  if (!http.begin(client, url)) {
    Serial.println("HTTP setup failed");
    return;
  }

  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("HTTP error: %d\n", status);
    http.end();
    return;
  }

  JsonDocument document;
  DeserializationError error = deserializeJson(document, http.getStream());
  http.end();
  if (error) {
    Serial.printf("JSON error: %s\n", error.c_str());
    return;
  }

  size_t count = 0;
  departureCount = 0;
  for (JsonObject departure : document["departures"].as<JsonArray>()) {
    JsonObject line = departure["line"];
    String mode = line["transport_mode"] | "";
    uint8_t modeFlag = mode == "METRO" ? MODE_METRO : mode == "BUS" ? MODE_BUS : mode == "TRAM" ? MODE_TRAM : mode == "TRAIN" ? MODE_TRAIN : 0;
    if ((selectedModes & modeFlag) == 0) {
      continue;
    }
    ++count;
    if (departureCount < MAX_DEPARTURES) {
      departures[departureCount++] = {
          mode,
          String(line["designation"] | "?"),
          String(departure["destination"] | "?"),
          String(departure["display"] | "?"),
      };
    }
    Serial.printf("  %s -> %s: %s\n",
                  String(line["designation"] | "?").c_str(),
                  String(departure["destination"] | "?").c_str(),
                  String(departure["display"] | "?").c_str());
  }
  Serial.printf("Station: %s, metro departures: %u\n", stationName.c_str(), static_cast<unsigned>(count));
  Serial.printf("Free heap: %u bytes\n", ESP.getFreeHeap());
}
}

void setup() {
  Serial.begin(115200);
  delay(500);
  loadConfiguration();
  if (!LittleFS.begin(false)) {
    Serial.println("LittleFS mount failed; upload the station database with -t uploadfs");
  }
  connectWifi();
  startWebServer();
  Serial.printf("Tracking %s (site %lu)\n", stationName.c_str(), static_cast<unsigned long>(siteId));
  lastUpdate = millis() - UPDATE_INTERVAL;
}

void loop() {
  server.handleClient();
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
    printDepartures();
    lastUpdate = millis();
  }
  delay(10);
}
