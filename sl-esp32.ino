// SL-avgångstavla: ESP32 + HUB75 128x32 (2 x 64x32) med live-data från SL
// Författare: Deazy06
//
// Bibliotek: ESP32-HUB75-MatrixPanel-I2S-DMA, ArduinoJson v7
//
// Arkitektur (core 1 = loop, core 0 = tasks):
//   loop()    ritar bara (~35 ms/bild) och styr tidtagningen med millis()
//   netTask   Wi-Fi + HTTPS + JSON mot SL (blockerar aldrig skärmen)
//   webTask   webbgränssnittet (Wi-Fi-setup, stationssök, transportslag)
//
// Wi-Fi: sparas via webbgränssnittet (Preferences). Finns WIFI_SSID/WIFI_PASSWORD
// i secrets.h används de som startvärde om inget är sparat.
// Stationssök kräver att stations.jsonl är uppladdad till LittleFS (data/-mappen).

#include <Arduino.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <ArduinoJson.h>

#if __has_include("secrets.h")
#include "secrets.h"
#endif

// ---------------------------------------------------------------- Skärm
#define PANEL_RES_X 64
#define PANEL_RES_Y 32
#define PANEL_CHAIN 2

#define R1_PIN 25
#define G1_PIN 27
#define B1_PIN 26

#define R2_PIN 14
#define G2_PIN 13
#define B2_PIN 12

#define A_PIN   23
#define B_PIN   19
#define C_PIN   5
#define D_PIN   17
#define E_PIN   -1
#define LAT_PIN 4
#define OE_PIN  18
#define CLK_PIN 16

constexpr int SCREEN_W = 128;
constexpr int CHAR_W = 6;       // textSize 1 = 6 px per tecken
constexpr int Y_ROW1 = 1;
constexpr int Y_ROW2 = 10;
constexpr int Y_LINE = 19;
constexpr int Y_TICKER = 24;

// ---------------------------------------------------------------- Inställningar
constexpr uint8_t MODE_METRO = 1;
constexpr uint8_t MODE_BUS   = 2;
constexpr uint8_t MODE_TRAM  = 4;
constexpr uint8_t MODE_TRAIN = 8;

// Startvärden (ändras sedan i webbgränssnittet och sparas i Preferences)
constexpr uint32_t DEFAULT_SITE_ID = 9185;
const char DEFAULT_STATION[] = "SKOGSKYRKOGARDEN";
constexpr uint8_t DEFAULT_MODES = MODE_METRO | MODE_BUS | MODE_TRAM | MODE_TRAIN;

constexpr uint32_t FRAME_MS = 35;                 // ritintervall
constexpr uint32_t FETCH_INTERVAL_MS = 15000;     // avgångar var 15:e sekund
constexpr uint32_t RETRY_INTERVAL_MS = 10000;     // omförsök efter misslyckat anrop
constexpr uint32_t DEVIATION_INTERVAL_MS = 60000; // störningar var 60:e sekund
constexpr uint32_t STALE_MS = 60000;              // data äldre än så räknas som inaktuell

constexpr bool INCLUDE_DETAILS = false;           // true = hela störningstexten, inte bara rubriken
constexpr size_t MAX_MESSAGES = 4;                // max antal störningar i rulltexten
constexpr size_t TICKER_MAX = 320;                // max byte i störningstexten
constexpr size_t DEP_MAX = 6;                     // 2 visas på skärmen, resten används som "Senare"

const char DEFAULT_TICKER[] = "SL: Störningsfritt i hela spårtrafiken. Trevlig resa!";
const char TICKER_SEP[] = "   +++   ";
const char AP_SSID[] = "SL-Board-Setup";
const char HOSTNAME[] = "sl-tavla";               // http://sl-tavla.local/
constexpr uint32_t SETUP_FALLBACK_MS = 120000;    // Wi-Fi nere så här länge => öppna setup-AP
constexpr uint32_t AP_LINGER_MS = 60000;          // setup-AP lever så här länge efter lyckad anslutning

// ---------------------------------------------------------------- Datatyper och globaler
MatrixPanel_I2S_DMA *dma_display = nullptr;
uint16_t AMBER;

struct Departure {
  uint8_t mode;       // MODE_*
  char line[8];
  char dest[40];      // rå UTF-8 från API:et (fixSE körs vid visning)
  char when[12];
};

struct BoardData {
  Departure dep[DEP_MAX];
  uint8_t depCount;
  bool depValid;        // minst en lyckad avgångshämtning för aktuell station
  uint32_t depOkMs;     // millis() vid senaste lyckade hämtning
  char ticker[TICKER_MAX];   // störningar (rå UTF-8). Tom = inga störningar
  bool tickerValid;     // minst en lyckad störningshämtning för aktuell station
};

struct Config {
  uint32_t siteId;
  char station[33];
  uint8_t modes;
};

// Allt nedan delas mellan tasks och skyddas av dataMutex
SemaphoreHandle_t dataMutex = nullptr;
BoardData shared = {};
Config cfg = {};
char wifiSsid[33] = "";
char wifiPass[65] = "";
volatile uint32_t dataVersion = 0;
volatile uint32_t configGen = 0;       // ökas när station/transportslag ändras

volatile bool wifiChanged = false;     // nya Wi-Fi-uppgifter sparade
volatile bool forceFetch = false;      // be nättasken hämta direkt
volatile bool devForce = false;        // hämta störningar direkt
volatile bool apActive = false;
volatile bool netBusy = false;
volatile bool netLastOk = true;

Preferences preferences;               // endast setup() och webTask rör den
WebServer server(80);
TaskHandle_t netTaskHandle = nullptr;

struct Lock {
  Lock() { xSemaphoreTake(dataMutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(dataMutex); }
};

// Endast loop() (visningssidan)
BoardData view = {};
uint32_t viewVersion = 0;
struct RowText { char left[24]; char when[12]; };
RowText rowText[2];
uint8_t rowCount = 0;
String statusRow1, statusRow2;
String tickerShown, pendingTicker;
bool hasPending = false;
uint8_t lastStatus = 255;
int scrollX = SCREEN_W;
uint32_t lastFrameMs = 0;
uint32_t lastFetchTrigger = 0;
bool firstFetch = true;

Config getConfig() {
  Lock lock;
  return cfg;
}

// ---------------------------------------------------------------- Teckenkodning
String fixSE(String text) {
  text.replace("ä", "\x84");
  text.replace("Ä", "\x8E");
  text.replace("ö", "\x94");
  text.replace("Ö", "\x99");
  text.replace("å", "\x86");
  text.replace("Å", "\x8F");
  // Några vanliga tecken som annars blir skräp i den inbyggda fonten
  text.replace("é", "e");
  text.replace("É", "E");
  text.replace("–", "-");
  text.replace("—", "-");
  text.replace("’", "'");
  text.replace("‘", "'");
  text.replace("“", "\"");
  text.replace("”", "\"");
  return text;
}

uint8_t modeFlag(const char *mode) {
  if (strcmp(mode, "METRO") == 0) return MODE_METRO;
  if (strcmp(mode, "BUS") == 0) return MODE_BUS;
  if (strcmp(mode, "TRAM") == 0) return MODE_TRAM;
  if (strcmp(mode, "TRAIN") == 0) return MODE_TRAIN;
  return 0;
}

const char *modeName(uint8_t flag) {
  switch (flag) {
    case MODE_METRO: return "METRO";
    case MODE_BUS: return "BUS";
    case MODE_TRAM: return "TRAM";
    case MODE_TRAIN: return "TRAIN";
    default: return "?";
  }
}

// ---------------------------------------------------------------- Wi-Fi (körs i nättasken)
bool hasCredentials() {
  Lock lock;
  return wifiSsid[0] != '\0';
}

void startStation() {
  char ssid[33], pass[65];
  {
    Lock lock;
    strlcpy(ssid, wifiSsid, sizeof(ssid));
    strlcpy(pass, wifiPass, sizeof(pass));
  }
  if (ssid[0] != '\0') WiFi.begin(ssid, pass);
}

void startSetupAp() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID);
  apActive = true;
  Serial.printf("Setup-AP '%s' startad: http://%s/\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

void stopSetupAp() {
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
  Serial.println("Setup-AP stängd");
}

bool wifiAnnounced = false;
bool downTracking = false;
uint32_t downSinceMs = 0;
uint32_t upSinceMs = 0;

bool ensureWifi() {
  if (wifiChanged) {
    wifiChanged = false;
    wifiAnnounced = false;
    WiFi.disconnect(false);
    startStation();
  }

  if (!hasCredentials()) {
    startSetupAp();
    return false;
  }

  // Ge pågående anslutning / auto-reconnect upp till 10 s (blockerar bara tasken)
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i) {
    vTaskDelay(pdMS_TO_TICKS(250));
  }

  if (WiFi.status() == WL_CONNECTED) {
    downTracking = false;
    if (!wifiAnnounced) {
      wifiAnnounced = true;
      upSinceMs = millis();
      Serial.printf("Wi-Fi uppe: http://%s/  (eller http://%s.local/)\n",
                    WiFi.localIP().toString().c_str(), HOSTNAME);
      MDNS.end();
      if (MDNS.begin(HOSTNAME)) MDNS.addService("http", "tcp", 80);
    }
    if (apActive && millis() - upSinceMs > AP_LINGER_MS) stopSetupAp();
    return true;
  }

  wifiAnnounced = false;
  if (!downTracking) {
    downTracking = true;
    downSinceMs = millis();
  }
  if (millis() - downSinceMs > SETUP_FALLBACK_MS) startSetupAp();
  Serial.println("Wi-Fi saknas, försöker igen");
  WiFi.disconnect(false);
  startStation();
  return false;
}

// ---------------------------------------------------------------- SL-API (körs i nättasken)
bool httpGetJson(const String &url, JsonDocument &doc, const JsonDocument &filter) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.useHTTP10(true);          // inget chunked-svar, så att strömmen kan parsas direkt
  http.setConnectTimeout(6000);
  http.setTimeout(8000);
  if (!http.begin(client, url)) return false;
  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("HTTP-fel %d (%s)\n", status, url.c_str());
    http.end();
    return false;
  }
  DeserializationError error =
      deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (error) {
    Serial.printf("JSON-fel: %s\n", error.c_str());
    return false;
  }
  return true;
}

bool fetchDepartures() {
  const Config c = getConfig();
  const uint32_t gen = configGen;

  JsonDocument filter;
  filter["departures"][0]["destination"] = true;
  filter["departures"][0]["display"] = true;
  filter["departures"][0]["state"] = true;
  filter["departures"][0]["line"]["designation"] = true;
  filter["departures"][0]["line"]["transport_mode"] = true;

  JsonDocument doc;
  String url = "https://transport.integration.sl.se/v1/sites/" + String(c.siteId) + "/departures";
  if (!httpGetJson(url, doc, filter)) return false;

  Departure found[DEP_MAX] = {};
  uint8_t count = 0;
  for (JsonObject d : doc["departures"].as<JsonArray>()) {
    JsonObject line = d["line"];
    const char *mode = line["transport_mode"] | "";
    uint8_t flag = modeFlag(mode);
    if ((c.modes & flag) == 0) continue;
    const char *state = d["state"] | "";
    if (strcmp(state, "CANCELLED") == 0) continue;

    found[count].mode = flag;
    strlcpy(found[count].line, line["designation"] | "?", sizeof(found[count].line));
    strlcpy(found[count].dest, d["destination"] | "?", sizeof(found[count].dest));
    strlcpy(found[count].when, d["display"] | "?", sizeof(found[count].when));
    if (++count >= DEP_MAX) break;
  }

  {
    Lock lock;
    if (gen != configGen) return true;   // stationen ändrades under hämtningen, släng resultatet
    memcpy(shared.dep, found, sizeof(found));
    shared.depCount = count;
    shared.depValid = true;
    shared.depOkMs = millis();
    dataVersion = dataVersion + 1;
  }
  return true;
}

bool fetchDeviations() {
  const Config c = getConfig();
  const uint32_t gen = configGen;

  JsonDocument filter;
  filter[0]["message_variants"][0]["header"] = true;
  filter[0]["message_variants"][0]["details"] = true;
  filter[0]["message_variants"][0]["language"] = true;

  JsonDocument doc;
  String url = "https://deviations.integration.sl.se/v1/messages?future=false&site=" + String(c.siteId);
  if (!httpGetJson(url, doc, filter)) return false;

  String ticker;
  size_t used = 0;
  for (JsonObject msg : doc.as<JsonArray>()) {
    JsonObject pick;
    for (JsonObject variant : msg["message_variants"].as<JsonArray>()) {
      if (pick.isNull()) pick = variant;
      if (strcmp(variant["language"] | "", "sv") == 0) {
        pick = variant;
        break;
      }
    }
    if (pick.isNull()) continue;

    String text = String(pick["header"] | "");
    if (INCLUDE_DETAILS) {
      String details = String(pick["details"] | "");
      if (details.length() > 0) text += ": " + details;
    }
    text.replace("\r", "");
    text.replace("\n", " ");
    text.trim();
    if (text.length() == 0 || ticker.indexOf(text) >= 0) continue;

    if (ticker.length() > 0) ticker += TICKER_SEP;
    ticker += text;
    if (++used >= MAX_MESSAGES) break;
  }

  {
    Lock lock;
    if (gen != configGen) return true;
    strlcpy(shared.ticker, ticker.c_str(), sizeof(shared.ticker));   // tom = inga störningar
    shared.tickerValid = true;
    dataVersion = dataVersion + 1;
  }
  return true;
}

void netTask(void *) {
  uint32_t nextDevMs = 0;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   // väntar tills loop() säger till
    bool ok = false;
    if (ensureWifi()) {
      ok = fetchDepartures();
      uint32_t now = millis();
      bool due = devForce || static_cast<int32_t>(now - nextDevMs) >= 0;
      if (ok && due) {
        devForce = false;
        fetchDeviations();
        nextDevMs = now + DEVIATION_INTERVAL_MS;
      }
      Serial.printf("Hämtning %s, ledigt heap: %u byte\n", ok ? "OK" : "misslyckades", ESP.getFreeHeap());
    }
    netLastOk = ok;
    netBusy = false;
  }
}

// Anropas från loop(): millis()-baserad tidtagning, blockerar aldrig
void scheduleFetch(uint32_t now) {
  if (netBusy) return;
  uint32_t interval = netLastOk ? FETCH_INTERVAL_MS : RETRY_INTERVAL_MS;
  if (firstFetch || forceFetch || now - lastFetchTrigger >= interval) {
    firstFetch = false;
    forceFetch = false;
    lastFetchTrigger = now;
    netBusy = true;
    xTaskNotifyGive(netTaskHandle);
  }
}

// ---------------------------------------------------------------- Webbgränssnitt (körs i webTask)
const char setupPage[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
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
    a { color: #93c5fd; }
  </style>
</head>
<body>
  <div class="card">
    <h1>Connect the board to Wi-Fi</h1>
    <p class="small">Choose a network below or type it manually. The board only supports 2.4 GHz networks.</p>
    <form id="wifiForm">
      <label for="ssid">Wi-Fi SSID</label>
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
    <p class="small"><a href="/">Back to the dashboard</a></p>
  </div>
  <script>
    const form = document.getElementById('wifiForm');
    const networksSelect = document.getElementById('networks');
    const ssidInput = document.getElementById('ssid');
    const statusEl = document.getElementById('status');

    async function loadNetworks() {
      try {
        const response = await fetch('/api/scan');
        const list = await response.json();
        list.forEach(item => {
          const option = document.createElement('option');
          option.value = item.ssid;
          option.textContent = item.ssid;
          networksSelect.appendChild(option);
        });
      } catch (error) {
        statusEl.textContent = 'Unable to scan networks right now. Type the name manually.';
      }
    }

    networksSelect.addEventListener('change', function () {
      if (this.value) ssidInput.value = this.value;
    });

    form.addEventListener('submit', async function (event) {
      event.preventDefault();
      statusEl.textContent = 'Saving...';
      try {
        const response = await fetch('/api/wifi', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ ssid: ssidInput.value.trim(), password: document.getElementById('password').value })
        });
        if (response.ok) {
          statusEl.textContent = 'Saved. The board is connecting now. Reconnect your phone to your normal Wi-Fi, then open http://sl-tavla.local/ (or the IP address shown in the Serial Monitor).';
        } else {
          statusEl.textContent = (await response.text()) || 'Could not save the Wi-Fi settings.';
        }
      } catch (error) {
        statusEl.textContent = 'Saved, but the connection to the setup network was lost. Reconnect your phone to your normal Wi-Fi and open http://sl-tavla.local/';
      }
    });

    loadNetworks();
  </script>
</body>
</html>
)rawliteral";

const char dashboardPage[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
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
      <p class="muted"><a href="/wifi">Change Wi-Fi network</a></p>
    </section>
    <section class="board">
      <h2 id="boardTitle">Departures</h2>
      <div id="departures" class="muted">Loading...</div>
    </section>
  </main>
  <script>
    const configForm = document.querySelector('#config');
    const searchForm = document.querySelector('#search');
    const statusEl = document.querySelector('#status');
    const resultsEl = document.querySelector('#results');
    const departuresEl = document.querySelector('#departures');
    const timerEl = document.querySelector('#timer');
    let seconds = 15;
    let stations = [];
    let stationsLoaded = false;
    let stationsError = false;

    function esc(value) {
      return String(value).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
    }
    function normalize(value) {
      return value.normalize('NFKD').replace(/[\u0300-\u036f]/g, '').toLowerCase();
    }
    function tick() {
      timerEl.textContent = seconds;
      seconds = seconds > 0 ? seconds - 1 : 15;
    }
    setInterval(tick, 1000);

    function renderStations() {
      if (stationsError) {
        resultsEl.textContent = 'Station database not found. Upload stations.jsonl to LittleFS, or type the name and site ID manually below.';
        return;
      }
      if (!stationsLoaded) {
        resultsEl.textContent = 'Loading stations...';
        return;
      }
      const query = normalize(document.querySelector('#query').value.trim());
      const matches = stations.filter(site => site.n.includes(query)).slice(0, 15);
      resultsEl.innerHTML = matches.length ? matches.map(site =>
        `<div class="result station-option"><span>${esc(site.name)} <span class="muted">${site.note ? '- ' + esc(site.note) : ''} (${esc(site.id)})</span></span><button type="button" data-id="${esc(site.id)}">Use</button></div>`
      ).join('') : 'No stations found.';
      resultsEl.querySelectorAll('button').forEach(button => button.addEventListener('click', () => {
        const site = stations.find(item => String(item.id) === button.dataset.id);
        document.querySelector('#station').value = site.name.slice(0, 32);
        document.querySelector('#siteId').value = site.id;
        saveConfig();
      }));
    }

    fetch('/stations.jsonl')
      .then(response => { if (!response.ok) throw new Error('missing'); return response.text(); })
      .then(text => {
        stations = [];
        text.replace(/^\uFEFF/, '').split('\n').forEach(line => {
          line = line.trim();
          if (!line) return;
          try {
            const item = JSON.parse(line);
            const id = item.id ?? item.siteId ?? item.site_id;
            const name = item.name;
            // n = förberäknat sökbart namn, så att sökningen går snabbt för tusentals stationer
            if (id && name) stations.push({ id: id, name: name, note: item.note || '', n: normalize(name) });
          } catch (e) { /* hoppa över trasiga rader */ }
        });
        stationsLoaded = true;
      })
      .catch(() => { stationsError = true; });

    async function loadDepartures() {
      try {
        const response = await fetch('/api/departures');
        if (!response.ok) throw new Error(await response.text());
        const data = await response.json();
        document.querySelector('#boardTitle').textContent = data.station + ' departures';
        departuresEl.innerHTML = data.departures.length ? data.departures.map(item =>
          `<div class="departure"><strong>${esc(item.mode)} ${esc(item.line)}</strong> -> ${esc(item.destination)}<br><span class="muted">${esc(item.display)}</span></div>`
        ).join('') : 'No departures yet (waiting for data from SL).';
        seconds = 15;
      } catch (error) {
        departuresEl.textContent = 'Could not load departures: ' + error.message;
      }
    }
    setInterval(loadDepartures, 15000);

    async function saveConfig() {
      statusEl.textContent = 'Saving...';
      try {
        const response = await fetch('/api/config', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({
            station: document.querySelector('#station').value,
            siteId: Number(document.querySelector('#siteId').value),
            modes: Array.from(document.querySelectorAll('input[name="mode"]:checked')).map(input => input.value)
          })
        });
        statusEl.textContent = response.ok ? 'Saved. Fetching departures...' : await response.text();
        if (response.ok) setTimeout(loadDepartures, 3000);
      } catch (error) {
        statusEl.textContent = 'Could not save: ' + error.message;
      }
    }

    fetch('/api/config').then(response => response.json()).then(config => {
      document.querySelector('#station').value = config.station;
      document.querySelector('#siteId').value = config.siteId;
      document.querySelectorAll('input[name="mode"]').forEach(input => input.checked = config.modes.includes(input.value));
      loadDepartures();
    });

    searchForm.addEventListener('input', renderStations);
    searchForm.addEventListener('submit', event => { event.preventDefault(); renderStations(); });
    configForm.addEventListener('submit', event => { event.preventDefault(); saveConfig(); });
  </script>
</body>
</html>
)rawliteral";

void handleRoot() {
  // Utan Wi-Fi-anslutning (setup-läge) visas Wi-Fi-sidan
  if (WiFi.status() != WL_CONNECTED) {
    server.send_P(200, "text/html", setupPage);
    return;
  }
  server.send_P(200, "text/html", dashboardPage);
}

void handleWifiPage() {
  server.send_P(200, "text/html", setupPage);
}

void handleStations() {
  File stations = LittleFS.open("/stations.jsonl", "r");
  if (!stations) {
    server.send(404, "text/plain", "Station database not found. Upload LittleFS.");
    return;
  }
  server.sendHeader("Cache-Control", "public, max-age=604800");   // webbläsaren behåller filen i en vecka
  server.streamFile(stations, "application/x-ndjson");
  stations.close();
}

void handleGetConfig() {
  const Config c = getConfig();
  JsonDocument doc;
  doc["station"] = c.station;
  doc["siteId"] = c.siteId;
  JsonArray modes = doc["modes"].to<JsonArray>();
  if (c.modes & MODE_METRO) modes.add("METRO");
  if (c.modes & MODE_BUS) modes.add("BUS");
  if (c.modes & MODE_TRAM) modes.add("TRAM");
  if (c.modes & MODE_TRAIN) modes.add("TRAIN");
  String body;
  serializeJson(doc, body);
  server.send(200, "application/json", body);
}

void handleSaveConfig() {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  uint32_t reqSite = doc["siteId"] | 0UL;
  String reqStation = doc["station"] | "";
  uint8_t reqModes = 0;
  for (JsonVariant v : doc["modes"].as<JsonArray>()) {
    const char *m = v.as<const char *>();
    if (m) reqModes |= modeFlag(m);
  }
  if (err || reqSite == 0 || reqStation.length() == 0 || reqStation.length() > 32 || reqModes == 0) {
    server.send(400, "text/plain", "Enter a station name, a valid site ID and at least one transport type.");
    return;
  }

  preferences.putUInt("site_id", reqSite);
  preferences.putString("station", reqStation);
  preferences.putUChar("modes", reqModes);

  {
    Lock lock;
    cfg.siteId = reqSite;
    strlcpy(cfg.station, reqStation.c_str(), sizeof(cfg.station));
    cfg.modes = reqModes;
    configGen = configGen + 1;
    shared.depCount = 0;
    shared.depValid = false;
    shared.ticker[0] = '\0';
    shared.tickerValid = false;
    dataVersion = dataVersion + 1;
  }
  devForce = true;
  forceFetch = true;
  server.send(200, "text/plain", "Saved");
}

void handleDepartures() {
  BoardData snap;
  Config c;
  {
    Lock lock;
    snap = shared;
    c = cfg;
  }
  JsonDocument doc;
  doc["station"] = c.station;
  doc["siteId"] = c.siteId;
  JsonArray list = doc["departures"].to<JsonArray>();
  for (uint8_t i = 0; i < snap.depCount; ++i) {
    JsonObject item = list.add<JsonObject>();
    item["mode"] = modeName(snap.dep[i].mode);
    item["line"] = snap.dep[i].line;
    item["destination"] = snap.dep[i].dest;
    item["display"] = snap.dep[i].when;
  }
  String body;
  serializeJson(doc, body);
  server.send(200, "application/json", body);
}

void handleScan() {
  int count = WiFi.scanNetworks();
  JsonDocument doc;
  JsonArray list = doc.to<JsonArray>();
  for (int i = 0; i < count; ++i) {
    JsonObject item = list.add<JsonObject>();
    item["ssid"] = WiFi.SSID(i);
    item["rssi"] = WiFi.RSSI(i);
    item["auth"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "open" : "secured";
  }
  WiFi.scanDelete();
  String body;
  serializeJson(doc, body);
  server.send(200, "application/json", body);
}

void handleSaveWifi() {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  String ssid = doc["ssid"] | "";
  String password = doc["password"] | "";
  if (err || ssid.length() == 0 || ssid.length() > 32 || password.length() > 64) {
    server.send(400, "text/plain", "Enter a valid Wi-Fi SSID (max 32 characters, password max 64).");
    return;
  }

  preferences.putString("wifi_ssid", ssid);
  preferences.putString("wifi_password", password);
  {
    Lock lock;
    strlcpy(wifiSsid, ssid.c_str(), sizeof(wifiSsid));
    strlcpy(wifiPass, password.c_str(), sizeof(wifiPass));
  }
  wifiChanged = true;   // nättasken ansluter med de nya uppgifterna
  forceFetch = true;
  server.send(200, "application/json", "{\"status\":\"saved\"}");
}

void startWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/wifi", HTTP_GET, handleWifiPage);
  server.on("/stations.jsonl", HTTP_GET, handleStations);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/config", HTTP_POST, handleSaveConfig);
  server.on("/api/departures", HTTP_GET, handleDepartures);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/wifi", HTTP_POST, handleSaveWifi);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Webbserver startad");
}

void webTask(void *) {
  for (;;) {
    server.handleClient();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

// ---------------------------------------------------------------- Visning (loop)
// Skapar färdiga rader för skärmen: fixSE + avkortning efter tidens bredd
void buildRows() {
  rowCount = view.depCount < 2 ? view.depCount : 2;
  for (uint8_t i = 0; i < rowCount; ++i) {
    const Departure &d = view.dep[i];
    String when = fixSE(String(d.when));
    int maxChars = (SCREEN_W - static_cast<int>(when.length()) * CHAR_W - 4) / CHAR_W;
    String left = String(d.mode == MODE_METRO ? "T" : "") + d.line + " " + d.dest;
    left = fixSE(left);
    if (static_cast<int>(left.length()) > maxChars) left.remove(maxChars < 0 ? 0 : maxChars);
    strlcpy(rowText[i].left, left.c_str(), sizeof(rowText[i].left));
    strlcpy(rowText[i].when, when.c_str(), sizeof(rowText[i].when));
  }
}

// Avgångarna efter de två som visas, t.ex. "T14 Fruängen 9 min  |  T14 Mörby C 12 min"
String laterDepartures() {
  String later;
  for (uint8_t i = 2; i < view.depCount; ++i) {
    const Departure &d = view.dep[i];
    if (later.length() > 0) later += "  |  ";
    if (d.mode == MODE_METRO) later += "T";
    later += d.line;
    later += " ";
    later += d.dest;
    later += " ";
    later += d.when;
  }
  return later;
}

// Normal rulltext: störningar, annars senare avgångar, annars standardtext
String buildBase() {
  if (view.tickerValid && view.ticker[0] != '\0') return String(view.ticker);
  String later = laterDepartures();
  if (later.length() > 0) return String("Senare: ") + later;
  if (view.tickerValid) return String(DEFAULT_TICKER);
  return String("Hämtar trafikinfo ...");
}

// Hämtar ny kopia av datan vid ändring, avgör status och bygger texten för rad 3
void syncView(uint32_t now) {
  bool rebuild = false;

  if (dataVersion != viewVersion) {
    uint32_t version;
    {
      Lock lock;
      view = shared;
      version = dataVersion;
    }
    viewVersion = version;
    buildRows();
    rebuild = true;
  }

  bool wifiUp = WiFi.status() == WL_CONNECTED;
  bool stale = view.depValid && (now - view.depOkMs > STALE_MS);

  uint8_t status;
  if (!view.depValid) status = wifiUp ? 1 : (apActive ? 6 : 2);   // ingen data än
  else if (!wifiUp) status = 3;                                     // Wi-Fi nere, visar senast kända
  else if (stale) status = 4;                                       // Wi-Fi ok men API:et svarar inte
  else status = 0;                                                  // allt normalt

  bool statusChanged = status != lastStatus;
  if (statusChanged) {
    lastStatus = status;
    rebuild = true;
    switch (status) {
      case 1: statusRow1 = fixSE("Hämtar avgångar..."); statusRow2 = ""; break;
      case 2: statusRow1 = fixSE("Ansluter..."); statusRow2 = ""; break;
      case 6: statusRow1 = fixSE("Setup-läge"); statusRow2 = "192.168.4.1"; break;
      default: statusRow1 = ""; statusRow2 = ""; break;
    }
  }
  if (!rebuild) return;

  String next;
  String deviations = (view.tickerValid && view.ticker[0] != '\0') ? String(view.ticker) : String("");
  switch (status) {
    case 0: next = buildBase(); break;
    case 1: next = "Hämtar data från SL ..."; break;
    case 2: next = "Ansluter till Wi-Fi ..."; break;
    case 3:
      next = "Ingen anslutning - visar senast kända data";
      if (deviations.length() > 0) next += String(TICKER_SEP) + deviations;
      break;
    case 4:
      next = "Kunde inte hämta ny data - visar senast kända";
      if (deviations.length() > 0) next += String(TICKER_SEP) + deviations;
      break;
    default:
      next = String("Anslut till Wi-Fi ") + AP_SSID + " och öppna 192.168.4.1 i webbläsaren";
      break;
  }
  next = fixSE(next);

  if (statusChanged) {
    // Ny status visas direkt, från högerkanten
    tickerShown = next;
    scrollX = SCREEN_W;
    hasPending = false;
  } else {
    // Nytt innehåll byts in först när den pågående rullningen är klar (inga hopp i texten)
    pendingTicker = next;
    hasPending = true;
  }
}

void drawFrame() {
  // Rensa bakgrundsbufferten
  dma_display->fillScreen(0);
  dma_display->setTextSize(1);
  dma_display->setTextWrap(false);   // text får aldrig brytas till nästa rad
  dma_display->setTextColor(AMBER);

  // Rad 1 + 2: avgångar (eller status)
  if (lastStatus == 0 || lastStatus == 3 || lastStatus == 4) {
    if (rowCount == 0) {
      static const String none = fixSE("Inga avgångar");
      dma_display->setCursor(0, Y_ROW1);
      dma_display->print(none);
    }
    for (uint8_t i = 0; i < rowCount; ++i) {
      int y = i == 0 ? Y_ROW1 : Y_ROW2;
      dma_display->setCursor(0, y);
      dma_display->print(rowText[i].left);
      dma_display->setCursor(SCREEN_W - static_cast<int>(strlen(rowText[i].when)) * CHAR_W, y);
      dma_display->print(rowText[i].when);
    }
  } else {
    dma_display->setCursor(0, Y_ROW1);
    dma_display->print(statusRow1);
    dma_display->setCursor(0, Y_ROW2);
    dma_display->print(statusRow2);
  }

  // Avskiljande linje
  dma_display->drawFastHLine(0, Y_LINE, SCREEN_W, AMBER);

  // Rad 3: rullande text
  dma_display->setCursor(scrollX, Y_TICKER);
  dma_display->print(tickerShown);

  // VÄSENTLIGT: växla fram den nyss uppritade bufferten
  dma_display->flipDMABuffer();

  // Stega texten till vänster
  scrollX--;
  int textWidth = tickerShown.length() * CHAR_W;
  if (scrollX < -textWidth) {
    scrollX = SCREEN_W;
    if (hasPending) {
      tickerShown = pendingTicker;
      hasPending = false;
    }
  }
}

// ---------------------------------------------------------------- Arduino
void setup() {
  Serial.begin(115200);
  dataMutex = xSemaphoreCreateMutex();

  // Sparade inställningar (samma nycklar som i den gamla koden)
  preferences.begin("departures", false);
  cfg.siteId = preferences.getUInt("site_id", DEFAULT_SITE_ID);
  strlcpy(cfg.station, preferences.getString("station", DEFAULT_STATION).c_str(), sizeof(cfg.station));
  cfg.modes = preferences.getUChar("modes", DEFAULT_MODES);
  if (cfg.modes == 0) cfg.modes = DEFAULT_MODES;
  strlcpy(wifiSsid, preferences.getString("wifi_ssid", "").c_str(), sizeof(wifiSsid));
  strlcpy(wifiPass, preferences.getString("wifi_password", "").c_str(), sizeof(wifiPass));
#if defined(WIFI_SSID) && defined(WIFI_PASSWORD)
  if (wifiSsid[0] == '\0') {
    strlcpy(wifiSsid, WIFI_SSID, sizeof(wifiSsid));
    strlcpy(wifiPass, WIFI_PASSWORD, sizeof(wifiPass));
  }
#endif

  HUB75_I2S_CFG mxconfig(PANEL_RES_X, PANEL_RES_Y, PANEL_CHAIN);

  mxconfig.gpio.r1 = R1_PIN; mxconfig.gpio.g1 = G1_PIN; mxconfig.gpio.b1 = B1_PIN;
  mxconfig.gpio.r2 = R2_PIN; mxconfig.gpio.g2 = G2_PIN; mxconfig.gpio.b2 = B2_PIN;
  mxconfig.gpio.a  = A_PIN;  mxconfig.gpio.b  = B_PIN;  mxconfig.gpio.c  = C_PIN;
  mxconfig.gpio.d  = D_PIN;  mxconfig.gpio.e  = E_PIN;
  mxconfig.gpio.lat = LAT_PIN;
  mxconfig.gpio.oe  = OE_PIN;
  mxconfig.gpio.clk = CLK_PIN;

  // Inställningar för 100% flimmerfri bild
  mxconfig.driver = HUB75_I2S_CFG::SHIFTREG;
  mxconfig.i2sspeed = HUB75_I2S_CFG::HZ_8M;     // Sänkt klocka för stabilare signal vid 3.3V
  mxconfig.clkphase = false;
  mxconfig.latch_blanking = 4;
  mxconfig.double_buff = true;                  // Dubbelbuffring (tar bort flimmer)

  dma_display = new MatrixPanel_I2S_DMA(mxconfig);

  if (!dma_display->begin()) {
    Serial.println("Kunde inte starta skärmen!");
    while (true) delay(1000);   // loop() får inte köra mot en oinitierad skärm
  }

  dma_display->setRotation(2); // Roterar 180 grader
  dma_display->setBrightness8(30);

  AMBER = dma_display->color565(255, 127, 0);

  if (!LittleFS.begin(false)) {
    Serial.println("LittleFS kunde inte monteras; ladda upp stations.jsonl (pio run -t uploadfs)");
  }

  // Wi-Fi startas utan att vänta, skärmen visar "Ansluter..." under tiden
  WiFi.setHostname(HOSTNAME);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  startStation();

  startWebServer();
  xTaskCreatePinnedToCore(webTask, "web", 10240, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(netTask, "sl-net", 16384, nullptr, 1, &netTaskHandle, 0);
}

void loop() {
  uint32_t now = millis();
  scheduleFetch(now);

  if (now - lastFrameMs >= FRAME_MS) {
    lastFrameMs = now;
    syncView(now);
    drawFrame();
  }
  delay(1);
}
