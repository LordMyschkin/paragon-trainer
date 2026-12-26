#include <Arduino.h>
#include <ctype.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include "web_page.h"
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#else
#error "wifi_secrets.h fehlt: wifi_secrets.example.h kopieren und AP_PASSWORD setzen."
#endif

// Vor dem Flashen ein eigenes WLAN-Passwort mit mindestens 8 Zeichen setzen.
static const char* AP_SSID = "ParagonTrainer";
static const uint8_t BLE_LED_PIN = 2; // Blaue LED des ESP32 DevKit V1
static const uint32_t WARMUP_METERS = 50;
static const char* WIFI_EXT_SSID = "rothnet_ext";
static const char* WIFI_MAIN_SSID = "rothnet";
static const uint16_t FTMS = 0x1826, FEATURE = 0x2ACC, TREADMILL_DATA = 0x2ACD;
static const uint16_t SPEED_RANGE = 0x2AD4, INCLINE_RANGE = 0x2AD5, CONTROL = 0x2AD9;

WebServer web(80);
Preferences prefs;
bool storageReady = false;
String wifiExtPassword, wifiMainPassword;
enum WifiPhase { WIFI_WAIT, WIFI_TRY_EXT, WIFI_TRY_MAIN, WIFI_ONLINE };
WifiPhase wifiPhase = WIFI_WAIT;
uint32_t wifiStartedAt = 0, wifiRetryAt = 0;
bool wifiConfigChanged = false, mdnsStarted = false;
static const char* DEFAULT_LIBRARY =
  "Dauerlauf%2090%20min|t,90,9,3\n"
  "3-km-Wechsel|d,1,9,0;d,1,10,0;d,1,9,2";
NimBLEClient* ble = nullptr;
NimBLERemoteCharacteristic* control = nullptr;
const NimBLEAdvertisedDevice* found = nullptr;
volatile bool disconnectedFlag = false, responseSeen = false, scanEnded = false;
bool intentionalDisconnect = false;
volatile uint8_t responseOp = 0, responseCode = 0;
volatile float actualSpeed = 0, actualIncline = 0;
volatile uint32_t actualDistance = 0, lastDataAt = 0, actualElapsedSeconds = 0;
volatile bool haveDistance = false, haveElapsedTime = false;
bool speedSupported = false, inclineSupported = false, hasControl = false;
float speedMin = 0.8f, speedMax = 20.0f, inclineMin = 0, inclineMax = 15;
String detail, errorText;
uint32_t lastPageAt = 0, scanStartedAt = 0, countdownUntil = 0, motionUntil = 0;
uint32_t phaseStartedAt = 0, phaseDistance = 0, nextRampAt = 0;
uint32_t warmupDistance = 0, programStartDistance = 0, warmupSettleAt = 0;
uint32_t programStartElapsedSeconds = 0, frozenProgramDistance = 0, frozenProgramSeconds = 0;
uint32_t lastMotionAt = 0;
float rampSpeed = 0, warmupStartSpeed = 0;
bool haveProgramStart = false, haveProgramStartElapsed = false;
bool programStatsFrozen = false, frozenDistanceValid = false, frozenTimeValid = false;
bool stopWanted = false, stopAfterError = false, commandPending = false;
uint8_t commandOp = 0;
uint32_t commandDeadline = 0;

struct Step { char kind; float amount, speed, incline; };
Step steps[16];
uint8_t stepCount = 0, stepIndex = 0;

enum Mode { IDLE, SEARCHING, CONNECTING, ACQUIRING, READY, COUNTDOWN,
            LOW_SPEED, STARTING, WAIT_MOTION, SET_INCLINE, WARMUP_RAMP, RAMPING,
            RUNNING, STOPPING, FAULT };
Mode mode = IDLE;

static uint16_t u16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
static int16_t i16(const uint8_t* p) { return int16_t(u16(p)); }
static uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
static bool elapsed(uint32_t now, uint32_t deadline) { return int32_t(now - deadline) >= 0; }
static bool running() { return mode >= COUNTDOWN && mode <= RUNNING; }
static bool connected() { return ble && ble->isConnected(); }

void startWifiAttempt(bool mainNetwork) {
  const String& password = mainNetwork ? wifiMainPassword : wifiExtPassword;
  if (password.isEmpty()) {
    wifiPhase = WIFI_WAIT; wifiRetryAt = millis() + 30000;
    return;
  }
  WiFi.disconnect(false, false);
  const char* ssid = mainNetwork ? WIFI_MAIN_SSID : WIFI_EXT_SSID;
  WiFi.begin(ssid, password.c_str());
  wifiPhase = mainNetwork ? WIFI_TRY_MAIN : WIFI_TRY_EXT;
  wifiStartedAt = millis();
  Serial.printf("WLAN-Verbindung: %s\n", ssid);
}

void tickWifi(uint32_t now) {
  if (wifiConfigChanged && !running()) {
    wifiConfigChanged = false;
    if (mdnsStarted) { MDNS.end(); mdnsStarted = false; }
    WiFi.disconnect(false, false);
    wifiPhase = WIFI_WAIT; wifiRetryAt = now;
  }
  if (WiFi.status() == WL_CONNECTED) {
    if (wifiPhase != WIFI_ONLINE) {
      wifiPhase = WIFI_ONLINE;
      mdnsStarted = MDNS.begin("paragon-trainer");
      Serial.printf("Heim-WLAN: %s · http://%s/\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    }
    return;
  }
  if (wifiPhase == WIFI_ONLINE) {
    if (mdnsStarted) { MDNS.end(); mdnsStarted = false; }
    wifiPhase = WIFI_WAIT; wifiRetryAt = now + 1000;
  }
  if (running()) return; // Während eines Trainings kein WLAN-Wechsel mit Wartezeiten.
  if (wifiPhase == WIFI_TRY_EXT && now - wifiStartedAt >= 8000) { startWifiAttempt(true); return; }
  if (wifiPhase == WIFI_TRY_MAIN && now - wifiStartedAt >= 8000) {
    WiFi.disconnect(false, false);
    wifiPhase = WIFI_WAIT; wifiRetryAt = now + 30000;
    Serial.println("Heim-WLAN nicht erreichbar; ESP32-Zugangspunkt bleibt aktiv.");
    return;
  }
  if (wifiPhase == WIFI_WAIT && elapsed(now, wifiRetryAt)) {
    startWifiAttempt(wifiExtPassword.isEmpty());
  }
}

class ClientCallbacks : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient*, int) override { if (!intentionalDisconnect) disconnectedFlag = true; }
} clientCallbacks;

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    if (mode != SEARCHING || !device->haveName()) return;
    std::string name = device->getName();
    if (name.find("Paragon") == std::string::npos) return;
    found = device; // Die Scannergebnisse bleiben bis zum nächsten Suchlauf erhalten.
    NimBLEDevice::getScan()->stop();
  }
  void onScanEnd(const NimBLEScanResults&, int) override { scanEnded = true; }
} scanCallbacks;

void onData(NimBLERemoteCharacteristic*, uint8_t* p, size_t n, bool) {
  if (n < 2) return;
  uint16_t flags = u16(p); size_t i = 2;
  if (!(flags & 1)) { if (i + 2 > n) return; actualSpeed = u16(p + i) / 100.0f; i += 2; }
  if (flags & 2) { if (i + 2 > n) return; i += 2; }
  if (flags & 4) {
    if (i + 3 > n) return;
    actualDistance = uint32_t(p[i]) | (uint32_t(p[i+1]) << 8) | (uint32_t(p[i+2]) << 16);
    haveDistance = true; i += 3;
  }
  if (flags & 8) { if (i + 4 > n) return; actualIncline = i16(p + i) / 10.0f; i += 4; }
  if (flags & (1 << 4)) { if (i + 4 > n) return; i += 4; } // Höhengewinn/-verlust
  if (flags & (1 << 5)) { if (i + 1 > n) return; i += 1; } // Tempo pro 500 m
  if (flags & (1 << 6)) { if (i + 1 > n) return; i += 1; } // Durchschnittstempo
  if (flags & (1 << 7)) { if (i + 5 > n) return; i += 5; } // Energie
  if (flags & (1 << 8)) { if (i + 1 > n) return; i += 1; } // Puls
  if (flags & (1 << 9)) { if (i + 1 > n) return; i += 1; } // MET
  if (flags & (1 << 10)) {
    if (i + 2 > n) return;
    actualElapsedSeconds = u16(p + i);
    haveElapsedTime = true;
  }
  lastDataAt = millis();
}

void onControl(NimBLERemoteCharacteristic*, uint8_t* p, size_t n, bool) {
  if (n < 3 || p[0] != 0x80) return;
  responseOp = p[1]; responseCode = p[2]; responseSeen = true;
}

bool issue(const uint8_t* bytes, size_t length) {
  if (!connected() || !control || commandPending) return false;
  responseSeen = false;
  commandOp = bytes[0]; commandPending = true; commandDeadline = millis() + 5000;
  if (!control->writeValue(bytes, length, true)) { commandPending = false; return false; }
  return true;
}

bool issueSpeed(float kmh) {
  // Paragon X deutet FTMS-Tempo als mph und schneidet auf 0,1 mph ab.
  // Vorher z.B. 5,59 -> 5,5 mph -> 8,8 statt 9,0 km/h.
  uint16_t v = uint16_t(lroundf(kmh / 1.6f * 10)) * 10;
  uint8_t p[] = {2, uint8_t(v), uint8_t(v >> 8)};
  return issue(p, sizeof(p));
}
bool issueIncline(float percent) {
  int16_t v = int16_t(lroundf(percent * 10));
  uint8_t p[] = {3, uint8_t(v), uint8_t(v >> 8)};
  return issue(p, sizeof(p));
}

void freezeProgramStats() {
  if (!haveProgramStart || programStatsFrozen) return;
  frozenDistanceValid = haveDistance && actualDistance >= programStartDistance;
  if (frozenDistanceValid) frozenProgramDistance = actualDistance - programStartDistance;
  frozenTimeValid = haveProgramStartElapsed && haveElapsedTime && actualElapsedSeconds >= programStartElapsedSeconds;
  if (frozenTimeValid) frozenProgramSeconds = actualElapsedSeconds - programStartElapsedSeconds;
  programStatsFrozen = true;
}

void requestStop(const String& reason = "") {
  if (mode == COUNTDOWN) { mode = READY; detail = "Start abgebrochen."; return; }
  freezeProgramStats();
  if (!reason.isEmpty()) { errorText = reason; stopAfterError = true; }
  if (!connected()) { mode = FAULT; detail = "Bluetooth getrennt. Band direkt prüfen und stoppen."; return; }
  stopWanted = true;
}

void finishStop() {
  freezeProgramStats();
  stopWanted = false; hasControl = connected();
  mode = stopAfterError ? FAULT : READY;
  detail = "Stopp bestätigt; Laufband prüfen.";
  stopAfterError = false;
}

void beginPhase() {
  if (stepIndex >= stepCount) { requestStop(); return; }
  mode = SET_INCLINE;
  if (!issueIncline(steps[stepIndex].incline)) requestStop("Steigung konnte nicht gesetzt werden.");
}

void commandSucceeded() {
  if (stopWanted && mode != STOPPING) return;
  if (mode == ACQUIRING) { hasControl = true; mode = READY; detail = "FTMS-Steuerung übernommen."; return; }
  if (mode == LOW_SPEED) {
    mode = STARTING; uint8_t p[] = {7};
    if (!issue(p, sizeof(p))) requestStop("FTMS-Start konnte nicht gesendet werden.");
    return;
  }
  if (mode == STARTING) { mode = WAIT_MOTION; motionUntil = millis() + 10000; return; }
  if (mode == SET_INCLINE) {
    mode = stepIndex == 0 ? WARMUP_RAMP : RAMPING;
    rampSpeed = max(speedMin, float(actualSpeed)); nextRampAt = millis(); return;
  }
  if (mode == WARMUP_RAMP || mode == RAMPING) { nextRampAt = millis() + 1500; return; }
  if (mode == STOPPING) { finishStop(); return; }
}

void connectBand() {
  mode = CONNECTING; detail = "Verbinde Bluetooth …";
  if (ble && !ble->isConnected()) { NimBLEDevice::deleteClient(ble); ble = nullptr; }
  ble = NimBLEDevice::createClient();
  if (!ble) { mode = FAULT; errorText = "BLE-Client konnte nicht erstellt werden."; return; }
  ble->setClientCallbacks(&clientCallbacks, false);
  ble->setConnectTimeout(5 * 1000);
  if (!ble->connect(found)) { NimBLEDevice::deleteClient(ble); ble = nullptr; mode = FAULT; errorText = "Bluetooth-Verbindung fehlgeschlagen."; return; }
  NimBLERemoteService* service = ble->getService(NimBLEUUID(FTMS));
  if (!service) { intentionalDisconnect = true; ble->disconnect(); mode = FAULT; errorText = "FTMS-Dienst fehlt."; return; }
  NimBLERemoteCharacteristic* feature = service->getCharacteristic(NimBLEUUID(FEATURE));
  if (feature && feature->canRead()) {
    NimBLEAttValue v = feature->readValue();
    if (v.size() >= 8) {
      uint32_t bits = u32(v.data() + 4);
      speedSupported = bits & 1; inclineSupported = bits & 2;
    }
  }
  NimBLERemoteCharacteristic* range = service->getCharacteristic(NimBLEUUID(SPEED_RANGE));
  if (range && range->canRead()) {
    NimBLEAttValue v = range->readValue();
    if (v.size() >= 4) { speedMin = u16(v.data()) / 100.0f; speedMax = u16(v.data() + 2) / 100.0f; }
  }
  range = service->getCharacteristic(NimBLEUUID(INCLINE_RANGE));
  if (range && range->canRead()) {
    NimBLEAttValue v = range->readValue();
    if (v.size() >= 4) { inclineMin = i16(v.data()) / 10.0f; inclineMax = i16(v.data() + 2) / 10.0f; }
  }
  NimBLERemoteCharacteristic* data = service->getCharacteristic(NimBLEUUID(TREADMILL_DATA));
  control = service->getCharacteristic(NimBLEUUID(CONTROL));
  if (!data || !control || !data->subscribe(true, onData) || !control->subscribe(false, onControl)) {
    intentionalDisconnect = true; ble->disconnect();
    mode = FAULT; errorText = "FTMS-Daten oder Steuerpunkt nicht verfügbar."; return;
  }
  mode = ACQUIRING; uint8_t p[] = {0};
  if (!issue(p, sizeof(p))) { mode = FAULT; errorText = "FTMS-Steuerung konnte nicht angefordert werden."; }
}

bool parseNumber(const String& s, float& out) {
  char* end = nullptr; out = strtof(s.c_str(), &end);
  return end != s.c_str() && *end == 0 && isfinite(out);
}

bool parseProgram(const String& body, String& why, Step* parsed, uint8_t& count, bool deviceLimits) {
  if (body.length() < 7 || body.length() > 1024) { why = "Ungültige Programmlänge."; return false; }
  count = 0; int pos = 0;
  while (pos < body.length()) {
    if (count >= 16) { why = "Maximal 16 Abschnitte."; return false; }
    int end = body.indexOf(';', pos); if (end < 0) end = body.length();
    String part = body.substring(pos, end);
    int a = part.indexOf(','), b = part.indexOf(',', a + 1), c = part.indexOf(',', b + 1);
    if (a != 1 || b < 0 || c < 0 || part.indexOf(',', c + 1) >= 0) { why = "Ungültiges Abschnittsformat."; return false; }
    Step& s = parsed[count]; s.kind = part[0];
    if (!parseNumber(part.substring(a + 1, b), s.amount) ||
        !parseNumber(part.substring(b + 1, c), s.speed) ||
        !parseNumber(part.substring(c + 1), s.incline)) { why = "Ungültige Zahl."; return false; }
    bool amountOK = s.kind == 'd' ? s.amount >= 0.1f && s.amount <= 100 : s.kind == 't' && s.amount >= 1 && s.amount <= 240;
    float minSpeed = deviceLimits ? speedMin : 0.8f, maxSpeed = deviceLimits ? speedMax : 20.0f;
    float minIncline = deviceLimits ? inclineMin : 0.0f, maxIncline = deviceLimits ? inclineMax : 15.0f;
    if (!amountOK || s.speed < minSpeed || s.speed > maxSpeed || s.incline < minIncline || s.incline > maxIncline) {
      why = "Abschnitt außerhalb der Laufband-Grenzen."; return false;
    }
    ++count; pos = end + 1;
  }
  if (!count) { why = "Programm ist leer."; return false; }
  return true;
}

bool validLibrary(const String& body, String& why) {
  if (body.length() < 10 || body.length() > 3000) { why = "Programmspeicher: maximal 3000 Zeichen."; return false; }
  int pos = 0; uint8_t programs = 0;
  while (pos < body.length()) {
    if (++programs > 8) { why = "Maximal acht Programme im ESP32-Flash."; return false; }
    int end = body.indexOf('\n', pos); if (end < 0) end = body.length();
    String line = body.substring(pos, end);
    int bar = line.indexOf('|');
    if (bar < 1 || bar > 150 || line.indexOf('|', bar + 1) >= 0) { why = "Ungültiger Programmname."; return false; }
    for (int i = 0; i < bar; ++i) {
      char ch = line[i];
      if (ch < 33 || ch > 126) { why = "Programmname muss URL-kodiert sein."; return false; }
      if (ch == '%' && (i + 2 >= bar || !isxdigit(line[i+1]) || !isxdigit(line[i+2]))) {
        why = "Ungültige Namenskodierung."; return false;
      }
      if (ch == '%') i += 2;
    }
    Step check[16]; uint8_t count = 0;
    if (!parseProgram(line.substring(bar + 1), why, check, count, false)) return false;
    pos = end + 1;
  }
  return programs > 0;
}

String jsonQuote(const String& s) {
  String out = "\"";
  for (size_t i = 0; i < s.length(); ++i) {
    char ch = s[i];
    if (ch == '\\' || ch == '"') out += '\\';
    if (ch == '\n' || ch == '\r') ch = ' ';
    out += ch;
  }
  return out + '"';
}

const char* modeName() {
  switch (mode) {
    case SEARCHING: return "Suche"; case CONNECTING: return "Verbinde";
    case ACQUIRING: return "Steuerung anfordern"; case READY: return "Bereit";
    case COUNTDOWN: return "Countdown"; case LOW_SPEED: case STARTING: case WAIT_MOTION: return "Starte";
    case SET_INCLINE: case RAMPING: return "Stelle Tempo ein";
    case WARMUP_RAMP: return "Einlaufen"; case RUNNING: return "Läuft";
    case STOPPING: return "Stoppe"; case FAULT: return "Fehler"; default: return "Nicht verbunden";
  }
}

String remainingText() {
  if (mode == COUNTDOWN) return String(max(1L, long((int32_t(countdownUntil - millis()) + 999) / 1000)));
  if (mode == WARMUP_RAMP && haveDistance && actualDistance >= warmupDistance)
    return String(max(0L, long(WARMUP_METERS) - long(actualDistance - warmupDistance))) + " m Einlaufen";
  if (mode != RUNNING || stepIndex >= stepCount) return "";
  Step& s = steps[stepIndex];
  if (s.kind == 'd') {
    float left = max(0.0f, s.amount - (actualDistance - phaseDistance) / 1000.0f);
    return String(left, 2) + " km";
  }
  int left = max(0, int(ceilf(s.amount * 60 - (millis() - phaseStartedAt) / 1000.0f)));
  char buf[12]; snprintf(buf, sizeof(buf), "%d:%02d", left / 60, left % 60); return String(buf);
}

void sendStatus() {
  lastPageAt = millis();
  bool fresh = connected() && lastDataAt && millis() - lastDataAt < 5000;
  bool ready = mode == READY && hasControl && speedSupported && inclineSupported && fresh;
  String training = mode == WARMUP_RAMP ? "Einlaufen · Tempo steigt über 50 m" :
    (running() ? (String("Abschnitt ") + String(stepIndex + 1) + "/" + String(stepCount)) : "");
  String s = "{";
  s += "\"state\":" + jsonQuote(modeName());
  s += ",\"detail\":" + jsonQuote(detail);
  s += ",\"error\":" + jsonQuote(errorText);
  s += ",\"training\":" + jsonQuote(training);
  s += ",\"remaining\":" + jsonQuote(remainingText());
  s += ",\"wifiSsid\":" + jsonQuote(WiFi.status() == WL_CONNECTED ? WiFi.SSID() : "");
  s += ",\"wifiIp\":" + jsonQuote(WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "");
  s += ",\"apIp\":" + jsonQuote(WiFi.softAPIP().toString());
  s += ",\"connected\":" + String(connected() ? "true" : "false");
  s += ",\"searching\":" + String(mode == SEARCHING ? "true" : "false");
  s += ",\"ready\":" + String(ready ? "true" : "false");
  s += ",\"running\":" + String(running() ? "true" : "false");
  s += ",\"speed\":" + String(float(actualSpeed), 2);
  s += ",\"incline\":" + String(float(actualIncline), 1);
  s += ",\"distance\":" + (fresh && haveDistance ? String(uint32_t(actualDistance)) : "null");
  s += ",\"programDistance\":" + (programStatsFrozen ? (frozenDistanceValid ? String(frozenProgramDistance) : "null") :
    (running() && !haveProgramStart ? "0" : (fresh && haveProgramStart && haveDistance && actualDistance >= programStartDistance ?
    String(uint32_t(actualDistance - programStartDistance)) : "null")));
  s += ",\"elapsedSeconds\":" + (programStatsFrozen ? (frozenTimeValid ? String(frozenProgramSeconds) : "null") :
    (running() && !haveProgramStart ? "0" : (fresh && haveProgramStartElapsed && haveElapsedTime && actualElapsedSeconds >= programStartElapsedSeconds ?
    String(uint32_t(actualElapsedSeconds - programStartElapsedSeconds)) : "null")));
  s += "}";
  web.send(200, "application/json; charset=utf-8", s);
}

void setupRoutes() {
  web.on("/", HTTP_GET, [] { web.sendHeader("Cache-Control", "no-store"); web.send_P(200, "text/html; charset=utf-8", PAGE); });
  web.on("/api/programs", HTTP_GET, [] {
    if (!storageReady) { web.send(500, "text/plain", "ESP32-Flashspeicher nicht verfügbar."); return; }
    String saved = prefs.getString("programs", DEFAULT_LIBRARY);
    web.send(200, "text/plain; charset=utf-8", saved);
  });
  web.on("/api/programs", HTTP_POST, [] {
    if (!storageReady) { web.send(500, "text/plain", "ESP32-Flashspeicher nicht verfügbar."); return; }
    if (running()) { web.send(409, "text/plain", "Programme während des Trainings nicht ändern."); return; }
    String body = web.arg("plain"), why;
    if (!validLibrary(body, why)) { web.send(400, "text/plain", why); return; }
    if (!prefs.putString("programs", body)) { web.send(500, "text/plain", "Schreiben in ESP32-Flash fehlgeschlagen."); return; }
    web.send(200, "text/plain", "Programme im ESP32 gespeichert.");
  });
  web.on("/api/wifi", HTTP_POST, [] {
    if (!storageReady) { web.send(500, "text/plain", "ESP32-Flashspeicher nicht verfügbar."); return; }
    if (running()) { web.send(409, "text/plain", "WLAN während des Trainings nicht ändern."); return; }
    String body = web.arg("plain");
    int separator = body.indexOf('\n');
    if (separator < 0 || body.length() > 127 || body.indexOf('\n', separator + 1) >= 0) {
      web.send(400, "text/plain", "Zwei WLAN-Passwörter erwartet."); return;
    }
    String ext = body.substring(0, separator), main = body.substring(separator + 1);
    bool extOK = ext.isEmpty() || (ext.length() >= 8 && ext.length() <= 63);
    bool mainOK = main.isEmpty() || (main.length() >= 8 && main.length() <= 63);
    if (!extOK || !mainOK || (ext.isEmpty() && main.isEmpty())) {
      web.send(400, "text/plain", "Mindestens ein WLAN-Passwort mit 8 bis 63 Zeichen angeben."); return;
    }
    if (!prefs.putString("wifi_ext", ext) || !prefs.putString("wifi_main", main)) {
      web.send(500, "text/plain", "WLAN-Passwörter konnten nicht gespeichert werden."); return;
    }
    wifiExtPassword = ext; wifiMainPassword = main; wifiConfigChanged = true;
    web.send(200, "text/plain", "WLAN-Passwörter im ESP32 gespeichert. Verbindung wird aufgebaut.");
  });
  web.on("/api/status", HTTP_GET, sendStatus);
  web.on("/api/connect", HTTP_POST, [] {
    if (running() || mode == SEARCHING || mode == CONNECTING || connected()) { web.send(409, "text/plain", "Bereits verbunden oder beschäftigt."); return; }
    intentionalDisconnect = false;
    found = nullptr; scanEnded = false; errorText = ""; detail = "Suche nach Paragon X …";
    speedSupported = inclineSupported = hasControl = false; haveDistance = haveElapsedTime = false;
    haveProgramStart = haveProgramStartElapsed = programStatsFrozen = false;
    frozenDistanceValid = frozenTimeValid = false; warmupSettleAt = 0;
    lastDataAt = 0; actualSpeed = actualIncline = 0; actualDistance = actualElapsedSeconds = 0;
    mode = SEARCHING; scanStartedAt = millis();
    NimBLEDevice::getScan()->clearResults();
    NimBLEDevice::getScan()->start(12000, false, true);
    web.send(202, "text/plain", "Suche gestartet.");
  });
  web.on("/api/disconnect", HTTP_POST, [] {
    if (running()) { web.send(409, "text/plain", "Erst das Band stoppen."); return; }
    if (connected()) { intentionalDisconnect = true; ble->disconnect(); }
    hasControl = false; control = nullptr; lastDataAt = 0; mode = IDLE; detail = "Getrennt.";
    web.send(200, "text/plain", "Getrennt.");
  });
  web.on("/api/start", HTTP_POST, [] {
    if (mode != READY || !connected() || !hasControl || !speedSupported || !inclineSupported || !lastDataAt || millis() - lastDataAt >= 5000) {
      web.send(409, "text/plain", "Laufband noch nicht steuerbereit. FTMS-Funktionen und Daten prüfen."); return;
    }
    String why;
    Step parsed[16]; uint8_t count = 0;
    if (!parseProgram(web.arg("plain"), why, parsed, count, true)) { web.send(400, "text/plain", why); return; }
    memcpy(steps, parsed, count * sizeof(Step)); stepCount = count; stepIndex = 0;
    for (uint8_t i = 0; i < stepCount; ++i) if (steps[i].kind == 'd' && !haveDistance) { web.send(409, "text/plain", "Laufband meldet keine Distanzdaten."); return; }
    if (!haveDistance) { web.send(409, "text/plain", "Für das 50-m-Einlaufen fehlen Distanzdaten vom Laufband."); return; }
    if (actualSpeed > 0.1f) { web.send(409, "text/plain", "Band bewegt sich bereits. Zuerst stoppen."); return; }
    errorText = ""; detail = "Band startet in drei Sekunden."; stopWanted = stopAfterError = false;
    haveProgramStart = haveProgramStartElapsed = programStatsFrozen = false;
    frozenDistanceValid = frozenTimeValid = false; warmupSettleAt = 0;
    countdownUntil = millis() + 3000; mode = COUNTDOWN;
    web.send(202, "text/plain", "Start vorbereitet.");
  });
  web.on("/api/stop", HTTP_POST, [] { requestStop(); web.send(202, "text/plain", "Stopp angefordert."); });
  web.onNotFound([] { web.send(404, "text/plain", "Nicht gefunden."); });
  web.begin();
}

void setup() {
  pinMode(BLE_LED_PIN, OUTPUT);
  digitalWrite(BLE_LED_PIN, LOW);
  Serial.begin(115200);
  storageReady = prefs.begin("paragon", false);
  if (!storageReady) Serial.println("ESP32-Programmspeicher konnte nicht geöffnet werden.");
  if (storageReady) {
    if (strlen(INITIAL_WIFI_PASSWORD) >= 8) {
      if (!prefs.isKey("wifi_ext")) prefs.putString("wifi_ext", INITIAL_WIFI_PASSWORD);
      if (!prefs.isKey("wifi_main")) prefs.putString("wifi_main", INITIAL_WIFI_PASSWORD);
    }
    wifiExtPassword = prefs.getString("wifi_ext", "");
    wifiMainPassword = prefs.getString("wifi_main", "");
  }
  NimBLEDevice::init("ParagonTrainer-ESP32");
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(&scanCallbacks, false);
  scan->setActiveScan(true);
  scan->setMaxResults(20);
  WiFi.setHostname("paragon-trainer");
  WiFi.mode(WIFI_AP_STA);
  if (!WiFi.softAP(AP_SSID, AP_PASSWORD)) Serial.println("WLAN-AP konnte nicht gestartet werden.");
  setupRoutes();
  Serial.printf("WLAN: %s · http://%s/\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

void loop() {
  web.handleClient();
  digitalWrite(BLE_LED_PIN, connected() ? HIGH : LOW);
  uint32_t now = millis();
  tickWifi(now);
  if (disconnectedFlag) {
    freezeProgramStats();
    disconnectedFlag = false; commandPending = false; hasControl = false; control = nullptr;
    mode = FAULT; errorText = "Bluetooth-Verbindung unterbrochen. Band direkt stoppen und prüfen.";
  }
  if (mode == SEARCHING) {
    if (found) connectBand();
    else if (scanEnded || now - scanStartedAt > 13000) { mode = FAULT; errorText = "Paragon X nicht gefunden. Andere Bluetooth-App trennen und erneut suchen."; }
  }
  if (commandPending) {
    if (responseSeen && responseOp == commandOp) {
      uint8_t code = responseCode; responseSeen = false; commandPending = false;
      if (code == 1) commandSucceeded();
      else if (commandOp == 8) { mode = FAULT; stopWanted = false; errorText = "Bluetooth-Stopp abgelehnt. Stopptaste am Band verwenden."; }
      else requestStop(String("FTMS-Befehl 0x") + String(commandOp, HEX) + " abgelehnt (Code " + String(code) + ").");
    } else if (elapsed(now, commandDeadline)) {
      commandPending = false;
      if (commandOp == 8) { mode = FAULT; stopWanted = false; errorText = "Bluetooth-Stopp ohne Bestätigung. Stopptaste am Band verwenden."; }
      else requestStop("Keine FTMS-Bestätigung innerhalb von fünf Sekunden.");
    }
  }
  if (running() && (!connected() || (lastDataAt && now - lastDataAt > 5000))) requestStop("Laufbanddaten fehlen. Band direkt prüfen.");
  if (running() && lastPageAt && now - lastPageAt > 10000) requestStop("Webseite nicht mehr erreichbar. Stopp angefordert.");
  if (stopWanted && connected() && !commandPending && mode != STOPPING) {
    mode = STOPPING; uint8_t p[] = {8, 1};
    if (!issue(p, sizeof(p))) { mode = FAULT; errorText = "Bluetooth-Stopp fehlgeschlagen. Stopptaste am Band verwenden."; stopWanted = false; }
  }
  if (mode == COUNTDOWN && elapsed(now, countdownUntil)) {
    mode = LOW_SPEED;
    float launchSpeed = max(speedMin, 0.8f);
    if (launchSpeed > speedMax || !issueSpeed(launchSpeed)) requestStop("Startgeschwindigkeit konnte nicht gesetzt werden.");
  }
  if (mode == WAIT_MOTION) {
    if (actualSpeed > 0.1f) {
      if (!haveDistance) requestStop("Für das Einlaufen fehlen Distanzdaten.");
      else { warmupDistance = actualDistance; warmupStartSpeed = max(speedMin, float(actualSpeed)); beginPhase(); }
    }
    else if (elapsed(now, motionUntil)) requestStop("Band meldet nach FTMS-Start keine Bewegung.");
  }
  if (mode == WARMUP_RAMP && !commandPending && elapsed(now, nextRampAt)) {
    if (!haveDistance || actualDistance < warmupDistance) requestStop("Distanzdaten beim Einlaufen fehlen oder wurden zurückgesetzt.");
    else {
      float progress = min(1.0f, (actualDistance - warmupDistance) / float(WARMUP_METERS));
      float target = steps[0].speed;
      float desired = warmupStartSpeed + (target - warmupStartSpeed) * progress;
      if (progress >= 1.0f && fabsf(target - rampSpeed) <= 0.05f) {
        if (!warmupSettleAt) warmupSettleAt = now;
        if (fabsf(target - float(actualSpeed)) <= 0.15f) {
          mode = RUNNING; phaseStartedAt = now; phaseDistance = actualDistance;
          programStartDistance = actualDistance; haveProgramStart = true;
          haveProgramStartElapsed = haveElapsedTime;
          if (haveProgramStartElapsed) programStartElapsedSeconds = actualElapsedSeconds;
          detail = "Einlaufen beendet; Programm läuft.";
        } else if (now - warmupSettleAt > 15000)
          requestStop("Zieltempo nach dem Einlaufen nicht erreicht. Band direkt prüfen.");
      } else if (fabsf(desired - rampSpeed) >= 0.45f || (progress >= 1.0f && fabsf(target - rampSpeed) > 0.05f)) {
        rampSpeed += constrain(desired - rampSpeed, -0.5f, 0.5f);
        if (!issueSpeed(rampSpeed)) requestStop("Tempo beim Einlaufen konnte nicht gesetzt werden.");
      }
    }
  }
  if (mode == RAMPING && !commandPending && elapsed(now, nextRampAt)) {
    float target = steps[stepIndex].speed;
    if (fabsf(target - rampSpeed) <= 0.05f) {
      mode = RUNNING; phaseStartedAt = now; phaseDistance = actualDistance;
    } else {
      rampSpeed += constrain(target - rampSpeed, -1.0f, 1.0f);
      if (!issueSpeed(rampSpeed)) requestStop("Tempo konnte nicht gesetzt werden.");
    }
  }
  if (actualSpeed > 0.1f) lastMotionAt = now;
  if ((mode == WARMUP_RAMP || mode == RAMPING) && lastMotionAt && now - lastMotionAt > 2500)
    requestStop("Band steht während der Tempoänderung. Bitte direkt prüfen.");
  if (mode == RUNNING) {
    Step& s = steps[stepIndex];
    bool done = s.kind == 'd' ? (haveDistance && actualDistance >= phaseDistance &&
      actualDistance - phaseDistance >= uint32_t(s.amount * 1000)) : now - phaseStartedAt >= uint32_t(s.amount * 60000);
    if (s.kind == 'd' && (!haveDistance || actualDistance < phaseDistance)) requestStop("Distanzdaten fehlen oder wurden zurückgesetzt.");
    else if (actualSpeed <= 0.1f) { freezeProgramStats(); mode = READY; detail = "Band wurde direkt gestoppt."; }
    else if (done) { if (++stepIndex >= stepCount) requestStop(); else beginPhase(); }
  }
  delay(5);
}
