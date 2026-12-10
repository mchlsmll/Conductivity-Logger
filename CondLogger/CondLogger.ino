// ===========================================================================
// CondLogger — ESP32-S3 Modbus RTU logger for Sensorex EX2000RS + TCS3020
//
//  * Polls the EX2000RS over RS-485 (Modbus RTU, FC03) once per second
//  * Appends every sample to a CSV on internal flash (LittleFS)
//  * Serves a live web dashboard + CSV download over Wi-Fi
//
// Register map (EX2000RS manual, ch. 9.2 — protocol addresses, no -1 offset;
// verified against the manual's raw frame example "01 03 00 37 00 02 75 C5"):
//   0x0031 USHORT  measurement status (0 = Hold, 1 = Measuring)
//   0x0032 CHAR[6] unit string ("mS/cm", "uS/cm", "%", "ppm", "ppt")
//   0x0035 FLOAT   main value (Cond./Conc./TDS/Salinity per transmitter mode)
//   0x0037 FLOAT   temperature, degC
//   0x0040 FLOAT   cell constant
//   coils 0x0070..0x0078 (FC01): LoAlm, HiAlm, mA high, mA low, temp range,
//                                meas range, RLY1, RLY2, wash
// FLOAT word order: low word first (CDAB). 25.1 degC = regs [0xCCCD, 0x41C8].
// ===========================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>
#include "config.h"
#include "dashboard.h"

// ----------------------------------------------------------------- types --
struct Sample {
  int64_t  epochMs;     // 0 if wall clock not yet valid
  uint32_t uptimeMs;
  float    value;
  float    tempC;
  uint16_t status;      // 0 hold, 1 measuring, 0xFFFF = comm error
  uint16_t alarms;      // bitfield of coils 0x70..0x78
  bool     ok;
};

// ---------------------------------------------------------------- globals --
static WebServer      server(80);
static Preferences    prefs;
static SemaphoreHandle_t dataMutex;

static Sample   ring[RAM_HISTORY];
static uint32_t ringHead = 0, ringCount = 0;
static Sample   latest = {};
static char     unitStr[8] = "?";
static float    cellConstant = NAN;
static uint32_t commErrors = 0, samplesTotal = 0;
static String   logPath;
static bool     logFull = false;
static bool     staMode = false;

// --------------------------------------------------------------- helpers --
static bool clockValid() { return time(nullptr) > 1700000000; }  // after 2023

static int64_t nowEpochMs() {
  if (!clockValid()) return 0;
  struct timeval tv; gettimeofday(&tv, nullptr);
  return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void isoTime(int64_t ms, char *buf, size_t n) {
  if (ms <= 0) { buf[0] = 0; return; }
  time_t s = ms / 1000; struct tm t; gmtime_r(&s, &t);
  snprintf(buf, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", t.tm_year + 1900,
           t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, (int)(ms % 1000));
}

static void setLed(uint8_t r, uint8_t g, uint8_t b) {
#if STATUS_LED_PIN >= 0
  rgbLedWrite(STATUS_LED_PIN, r, g, b);
#endif
}

// ============================================================ Modbus RTU ==
static uint16_t crc16(const uint8_t *d, size_t n) {
  uint16_t crc = 0xFFFF;
  while (n--) {
    crc ^= *d++;
    for (int i = 0; i < 8; i++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

// Send request, receive reply of `expect` bytes. Returns reply length or <0.
static int mbTransact(const uint8_t *req, size_t reqLen, uint8_t *resp, size_t expect) {
  while (Serial1.available()) Serial1.read();         // drop stale bytes
  delayMicroseconds(2000);                              // >3.5 char idle @19200
  digitalWrite(RS485_DE_PIN, HIGH);
  Serial1.write(req, reqLen);
  Serial1.flush();                                      // wait for last stop bit
  digitalWrite(RS485_DE_PIN, LOW);

  size_t got = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < MODBUS_TIMEOUT_MS) {
    while (Serial1.available() && got < expect) {
      resp[got++] = Serial1.read();
      // Exception reply is 5 bytes (func | 0x80)
      if (got == 5 && (resp[1] & 0x80)) {
        return (crc16(resp, 3) == (uint16_t)(resp[3] | resp[4] << 8)) ? -(int)resp[2] - 10 : -2;
      }
    }
    if (got >= expect) break;
    delay(1);
  }
  if (got < expect) return -1;                                       // timeout
  if (crc16(resp, expect - 2) != (uint16_t)(resp[expect - 2] | resp[expect - 1] << 8)) return -2;
  if (resp[0] != req[0] || resp[1] != req[1]) return -3;
  return got;
}

static bool mbReadHolding(uint16_t addr, uint16_t count, uint16_t *out) {
  uint8_t req[8] = {MODBUS_SLAVE_ID, 0x03, (uint8_t)(addr >> 8), (uint8_t)addr,
                    (uint8_t)(count >> 8), (uint8_t)count, 0, 0};
  uint16_t c = crc16(req, 6); req[6] = c & 0xFF; req[7] = c >> 8;
  uint8_t resp[5 + 2 * 50];
  size_t expect = 5 + 2 * count;
  if (mbTransact(req, 8, resp, expect) < 0 || resp[2] != 2 * count) return false;
  for (uint16_t i = 0; i < count; i++) out[i] = (resp[3 + 2 * i] << 8) | resp[4 + 2 * i];
  return true;
}

static bool mbReadCoils(uint16_t addr, uint16_t count, uint16_t *bits) {
  uint8_t req[8] = {MODBUS_SLAVE_ID, 0x01, (uint8_t)(addr >> 8), (uint8_t)addr,
                    (uint8_t)(count >> 8), (uint8_t)count, 0, 0};
  uint16_t c = crc16(req, 6); req[6] = c & 0xFF; req[7] = c >> 8;
  uint8_t nbytes = (count + 7) / 8;
  uint8_t resp[5 + 4];
  if (mbTransact(req, 8, resp, 5 + nbytes) < 0 || resp[2] != nbytes) return false;
  *bits = resp[3] | (nbytes > 1 ? resp[4] << 8 : 0);
  return true;
}

// EX2000RS FLOAT: first register = low word, second = high word
static float regsToFloat(uint16_t lo, uint16_t hi) {
  uint32_t u = ((uint32_t)hi << 16) | lo; float f; memcpy(&f, &u, 4); return f;
}

// ============================================================== logging ==
static const char *CSV_HEADER =
  "timestamp_utc,epoch_ms,uptime_ms,value,unit,temperature_C,status,alarms_hex,modbus_ok\n";

static void enforceSpace() {
  // Delete oldest session files (lowest number) until under high-water mark.
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  String current = logPath;
  xSemaphoreGive(dataMutex);
  while (LittleFS.usedBytes() * 100 / LittleFS.totalBytes() > FS_HIGH_WATER_PCT) {
    File root = LittleFS.open("/");
    long oldestN = LONG_MAX; String oldest;
    for (File f = root.openNextFile(); f; f = root.openNextFile()) {
      String n = String("/") + f.name();
      if (n.startsWith("/s") && n.endsWith(".csv") && n != current) {
        long num = n.substring(2, n.length() - 4).toInt();
        if (num < oldestN) { oldestN = num; oldest = n; }
      }
    }
    if (oldest.isEmpty()) { logFull = true; return; }   // only current file left
    LittleFS.remove(oldest);
    Serial.printf("[fs] removed %s to free space\n", oldest.c_str());
  }
  logFull = false;
}

static void appendCsv(const Sample &s) {
  if (logFull) { enforceSpace(); if (logFull) return; }
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  String path = logPath;                       // web handler may swap files
  xSemaphoreGive(dataMutex);
  File f = LittleFS.open(path, FILE_APPEND);
  if (!f) return;
  if (f.size() == 0) f.print(CSV_HEADER);
  char iso[32]; isoTime(s.epochMs, iso, sizeof iso);
  char line[160];
  if (s.ok)
    snprintf(line, sizeof line, "%s,%lld,%lu,%.4f,%s,%.2f,%u,%03X,1\n", iso,
             (long long)s.epochMs, (unsigned long)s.uptimeMs, s.value, unitStr,
             s.tempC, s.status, s.alarms);
  else
    snprintf(line, sizeof line, "%s,%lld,%lu,,,,,,0\n", iso,
             (long long)s.epochMs, (unsigned long)s.uptimeMs);
  f.print(line);
  f.close();
}

// ============================================================ poll task ==
static void pollTask(void *) {
  uint32_t next = millis();
  uint32_t lastSpaceCheck = 0;
  for (;;) {
    Sample s = {};
    s.uptimeMs = millis();
    s.epochMs  = nowEpochMs();

    uint16_t r[8];                               // 0x0031..0x0038
    s.ok = mbReadHolding(0x0031, 8, r);
    if (s.ok) {
      s.status = r[0];
      char u[7];
      for (int i = 0; i < 3; i++) { u[2 * i] = r[1 + i] >> 8; u[2 * i + 1] = r[1 + i] & 0xFF; }
      u[6] = 0;
      // trim NULs / spaces
      int len = 0; for (int i = 0; i < 6 && u[i] > 0x20 && u[i] < 0x7F; i++) len = i + 1;
      u[len] = 0;
      s.value = regsToFloat(r[4], r[5]);         // 0x0035/0x0036
      s.tempC = regsToFloat(r[6], r[7]);         // 0x0037/0x0038
      uint16_t bits = 0;
      if (mbReadCoils(0x0070, 9, &bits)) s.alarms = bits;
      if (isnan(cellConstant)) {
        uint16_t cc[2];
        if (mbReadHolding(0x0040, 2, cc)) cellConstant = regsToFloat(cc[0], cc[1]);
      }
      xSemaphoreTake(dataMutex, portMAX_DELAY);
      if (len) strlcpy(unitStr, u, sizeof unitStr);
      xSemaphoreGive(dataMutex);
      setLed(0, 20, 0);
    } else {
      s.status = 0xFFFF;
      commErrors++;
      setLed(30, 0, 0);
    }

    xSemaphoreTake(dataMutex, portMAX_DELAY);
    latest = s;
    ring[ringHead] = s;
    ringHead = (ringHead + 1) % RAM_HISTORY;
    if (ringCount < RAM_HISTORY) ringCount++;
    samplesTotal++;
    xSemaphoreGive(dataMutex);

    appendCsv(s);
    if (millis() - lastSpaceCheck > 60000) { enforceSpace(); lastSpaceCheck = millis(); }

    next += SAMPLE_PERIOD_MS;
    int32_t wait = (int32_t)(next - millis());
    if (wait > 0) vTaskDelay(pdMS_TO_TICKS(wait));
    else next = millis();                        // fell behind; resync
  }
}

// ============================================================ web server ==
static void sampleJson(String &o, const Sample &s) {
  char b[160];
  snprintf(b, sizeof b, "{\"t\":%lld,\"u\":%lu,\"ok\":%d,\"v\":%.4f,\"T\":%.2f,\"st\":%u,\"al\":%u}",
           (long long)s.epochMs, (unsigned long)s.uptimeMs, s.ok,
           s.ok ? s.value : 0.0f, s.ok ? s.tempC : 0.0f, s.status, s.alarms);
  o += b;
}

static void handleLatest() {
  String o; o.reserve(400);
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  o += "{\"sample\":"; sampleJson(o, latest);
  o += ",\"unit\":\""; o += unitStr;
  o += "\",\"cellK\":"; o += isnan(cellConstant) ? String("null") : String(cellConstant, 4);
  o += ",\"errors\":"; o += commErrors;
  o += ",\"n\":"; o += samplesTotal;
  xSemaphoreGive(dataMutex);
  o += ",\"clock\":"; o += clockValid() ? "true" : "false";
  o += ",\"file\":\""; o += logPath;
  o += "\",\"logFull\":"; o += logFull ? "true" : "false";
  o += ",\"fsUsed\":"; o += LittleFS.usedBytes();
  o += ",\"fsTotal\":"; o += LittleFS.totalBytes();
  o += "}";
  server.send(200, "application/json", o);
}

static void handleHistory() {
  String o; o.reserve(RAM_HISTORY * 70);
  o += "[";
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  uint32_t start = (ringHead + RAM_HISTORY - ringCount) % RAM_HISTORY;
  for (uint32_t i = 0; i < ringCount; i++) {
    if (i) o += ",";
    sampleJson(o, ring[(start + i) % RAM_HISTORY]);
  }
  xSemaphoreGive(dataMutex);
  o += "]";
  server.send(200, "application/json", o);
}

static void handleFiles() {
  String o = "[";
  File root = LittleFS.open("/");
  bool first = true;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    if (!first) o += ",";
    first = false;
    o += "{\"name\":\"/"; o += f.name(); o += "\",\"size\":"; o += f.size(); o += "}";
  }
  o += "]";
  server.send(200, "application/json", o);
}

static bool safePath(const String &p) {
  return p.startsWith("/s") && p.endsWith(".csv") && p.indexOf("..") < 0;
}

static void handleDownload() {
  String p = server.hasArg("f") ? server.arg("f") : logPath;
  if (!safePath(p) || !LittleFS.exists(p)) { server.send(404, "text/plain", "not found"); return; }
  File f = LittleFS.open(p, FILE_READ);
  String fname = "condlog_" + p.substring(1);
  server.sendHeader("Content-Disposition", "attachment; filename=\"" + fname + "\"");
  server.streamFile(f, "text/csv");
  f.close();
}

static void handleDelete() {
  String p = server.arg("f");
  if (!safePath(p) || p == logPath) { server.send(400, "text/plain", "refused"); return; }
  LittleFS.remove(p);
  server.send(200, "text/plain", "ok");
}

static void handleNewSession() {
  uint32_t n = prefs.getUInt("session", 0) + 1;
  prefs.putUInt("session", n);
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  logPath = "/s" + String(n) + ".csv";
  xSemaphoreGive(dataMutex);
  server.send(200, "text/plain", logPath);
}

static void handleSetTime() {
  // Browser pushes its clock (AP mode has no NTP). Ignored if NTP already set it.
  if (staMode && clockValid()) { server.send(200, "text/plain", "ntp"); return; }
  int64_t ms = atoll(server.arg("ms").c_str());
  if (ms > 1700000000000LL) {
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)((ms % 1000) * 1000)};
    settimeofday(&tv, nullptr);
    server.send(200, "text/plain", "set");
  } else server.send(400, "text/plain", "bad");
}

// ================================================================= setup ==
void setup() {
  Serial.begin(115200);
  dataMutex = xSemaphoreCreateMutex();
  setLed(0, 0, 30);

  pinMode(RS485_DE_PIN, OUTPUT);
  digitalWrite(RS485_DE_PIN, LOW);                      // receive by default
  Serial1.begin(MODBUS_BAUD, MODBUS_CONFIG, RS485_RX_PIN, RS485_TX_PIN);

  if (!LittleFS.begin(true)) Serial.println("[fs] mount failed");
  prefs.begin("condlog", false);
  uint32_t n = prefs.getUInt("session", 0) + 1;         // new file every boot
  prefs.putUInt("session", n);
  logPath = "/s" + String(n) + ".csv";
  enforceSpace();
  Serial.printf("[fs] logging to %s (%u/%u bytes used)\n", logPath.c_str(),
                (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());

  // ---- Wi-Fi
  if (strlen(WIFI_STA_SSID)) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_STA_TIMEOUT_MS) delay(250);
    staMode = WiFi.status() == WL_CONNECTED;
  }
  if (staMode) {
    configTime(0, 0, NTP_SERVER);
    Serial.printf("[wifi] STA %s  http://%s/\n", WIFI_STA_SSID, WiFi.localIP().toString().c_str());
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(WIFI_AP_SSID, WIFI_AP_PASS);
    Serial.printf("[wifi] AP \"%s\"  http://%s/\n", WIFI_AP_SSID, WiFi.softAPIP().toString().c_str());
  }
  if (MDNS.begin(MDNS_HOSTNAME)) MDNS.addService("http", "tcp", 80);

  server.on("/", [] { server.send_P(200, "text/html", DASHBOARD_HTML); });
  server.on("/api/latest", handleLatest);
  server.on("/api/history", handleHistory);
  server.on("/api/files", handleFiles);
  server.on("/download", handleDownload);
  server.on("/api/delete", HTTP_POST, handleDelete);
  server.on("/api/newsession", HTTP_POST, handleNewSession);
  server.on("/api/settime", HTTP_POST, handleSetTime);
  server.begin();

  // Modbus + logging on core 0; web server stays responsive on core 1.
  xTaskCreatePinnedToCore(pollTask, "poll", 8192, nullptr, 2, nullptr, 0);
}

void loop() {
  server.handleClient();
  delay(2);
}
