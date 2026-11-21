// =============================================================================
//  K2U GEN-2 PHASOR NODE  (board "K2U Gen-2 node v1.2", ESP32-WROOM-32E + ATM90E32AS)
//
//  Reads the three phase-to-neutral voltages and their PHASE ANGLES from the
//  ATM90E32AS, computes true symmetrical components (K2U, K0U, phi2), keeps the
//  record on the microSD card, and publishes to the k2u.uz platform in payload
//  contract v2 (packages/shared-contracts):
//
//    k2u/<DEV_ID>/telemetry   every 10 s, QoS 0  (display only)
//    k2u/<DEV_ID>/aggregate   every 10 min, QoS 1 (the GOST 32144-2013 value;
//                             buffered in flash and replayed after an outage)
//
//  Broker: MQTT over TLS on 8883, username = DEV_ID, CA = Let's Encrypt roots.
//  ALL TIME STAMPS ARE UTC (RFC 3339, "Z"). The RTC is kept in UTC.
//
//  THE REGISTER THAT MATTERS
//    UangleA/B/C (0xFD/0xFE/0xFF) = VOLTAGE phasor angle  <- what K2U needs
//    PAngleA/B/C (0xF9/0xFA/0xFB) = voltage-to-current angle (power factor)
//
//  ANGLE-ZERO CALIBRATION IS AUTOMATIC (no button, no special build): plug the node into
//  the calibration cable (ONE phase on L1, L2 and L3). It sees B and C near 0 deg instead
//  of -120/+120, switches to calibration, sends one raw summary per minute on
//  k2u/<DEV_ID>/calib, and the k2u.uz backend answers on k2u/<DEV_ID>/cmd with the
//  offsets (retained). They are stored in flash (NVS) and applied to every reading:
//  angle = raw - offset, U = raw * scale. Every packet carries the calib_id.
//
//  ONE FIRMWARE FOR EVERY NODE. Nothing per-node is compiled in (release build):
//   - device id, site, broker password, BLE setup code: written into flash (NVS) by the
//     k2u.uz "Install firmware" button over USB (serial command K2U-CFG {json});
//   - the client's Wi-Fi: set with the Espressif "ESP BLE Provisioning" app by scanning
//     the QR label on the box (Bluetooth, security 1 + proof of possession). Setup mode
//     opens on first start, after 20 min without Wi-Fi, or by holding BOOT for 5 s.
//  BACKUP ONLY ON THE SD CARD: without a card the node sends live only (and says so).
//
//  PINS (board v1.2): ATM CS=5, SCK=18, MISO=19, MOSI=23; SD CS=17;
//  I2C SDA=21, SCL=22 (DS3231 @0x68, SSD1306 OLED @0x3C on J6, portrait); STATUS LED = GPIO2.
// =============================================================================

#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <MQTT.h>
#include <ArduinoJson.h>
#include <RTClib.h>
#include <esp_task_wdt.h>
#include <time.h>
#include <math.h>

#if !defined(K2U_RELEASE) && __has_include("config.h")
#include "config.h"                   // bench only: your own Wi-Fi/broker defaults; never in the release
#endif
#include "calibration.h"          // UGAIN + factory-default calibration (flash values win)
#include "ca_roots.h"
#include "k2u.h"
#include <ATM90E32.h>
#include <U8g2lib.h>
#include <esp_wifi.h>
#include <wifi_provisioning/manager.h>
#include <wifi_provisioning/scheme_ble.h>

#ifndef CALIB_ID
#define CALIB_ID "uncalibrated"      // set after UGAIN + angle-zero calibration
#endif
#ifndef MQTT_PORT
#define MQTT_PORT 8883
#endif

static const char *NODE_TYPE  = "PHASOR";

// -----------------------------------------------------------------------------
//  SIMULATION BUILD  (pio run -e node_sim)
//  The only difference from the measuring build: phasors come from the synthetic
//  generator below instead of the ATM90E32, and every packet carries
//  "simulated": true. The platform stores those records with source "simulator",
//  shows the device as SIMULATED while it sends them, and keeps them out of the
//  weekly GOST verdict of a real device. Never field data for the dissertation.
// -----------------------------------------------------------------------------
#ifdef SIMULATE
  static const bool IS_SIMULATED = true;     // synthetic data MUST say so in every packet
#else
  static const bool IS_SIMULATED = false;
#endif
static const char *FW_VERSION = "gen2-phasor-3";

// ------------------------------------------------------------------- constants
static const int PIN_ATM_CS = 5;
static const int PIN_SD_CS  = 17;
static const int PIN_SCK    = 18;
static const int PIN_MISO   = 19;
static const int PIN_MOSI   = 23;
static const int PIN_LED    = 2;          // blue STATUS LED

static const uint32_t LOG_PERIOD_MS   = 1000;    // one sample per second
static const uint32_t TELEM_PERIOD_MS = 10000;   // live telemetry every 10 s
static const uint32_t FLUSH_PERIOD_MS = 10000;   // fsync every 10 s
static const uint32_t STATUS_MS       = 60000;   // serial status line
static const uint32_t WDT_TIMEOUT_S   = 30;
static const uint32_t AGG_SECONDS     = 600;     // 10-minute aggregation window

// GOST 32144-2013 limits and the plausibility window for a valid second.
static const float U_NOM      = 230.0f;          // declared phase-to-neutral voltage, V (site runs ~235 V)
static const float U_DIP      = 0.90f * U_NOM;   // below = dip / interruption
static const float U_SWELL    = 1.10f * U_NOM;   // above = swell
static const float U_PRESENT  = 0.50f * U_NOM;   // below = no mains at all

static const unsigned short LINE_FREQ = 389;     // 389 = 50 Hz
static const unsigned short PGA_GAIN  = 21;      // 21 = 1x
// UGAIN: calibration.h
static const unsigned short IGAIN     = 25498;   // current inputs are grounded on v1.2

// ------------------------------------------------ node identity (NVS namespace "k2ucfg")
struct NodeCfg { char devId[41]; char siteId[41]; char mqttHost[65]; uint16_t mqttPort; char mqttPass[65]; char pop[17]; char apiHost[65]; };
static NodeCfg cfg;
static bool haveCfg = false;                     // device id + broker password present
static void loadConfig() {
  Preferences c; c.begin("k2ucfg", true);
  String dev = c.getString("dev", ""), site = c.getString("site", ""), host = c.getString("host", "k2u.uz");
  String pass = c.getString("pass", ""), pop = c.getString("pop", ""), api = c.getString("api", "k2u.uz");
  uint16_t port = c.getUShort("port", 8883);
  c.end();
#ifdef DEV_ID
  if (dev.length() == 0) { dev = DEV_ID; site = SITE_ID; host = MQTT_HOST; pass = MQTT_PASS; port = MQTT_PORT; }   // bench defaults
#endif
  strlcpy(cfg.devId, dev.c_str(), sizeof(cfg.devId));
  strlcpy(cfg.siteId, site.c_str(), sizeof(cfg.siteId));
  strlcpy(cfg.mqttHost, host.c_str(), sizeof(cfg.mqttHost));
  strlcpy(cfg.mqttPass, pass.c_str(), sizeof(cfg.mqttPass));
  strlcpy(cfg.pop, pop.length() ? pop.c_str() : "k2u-setup", sizeof(cfg.pop));
  strlcpy(cfg.apiHost, api.length() ? api.c_str() : "k2u.uz", sizeof(cfg.apiHost));
  cfg.mqttPort = port;
  haveCfg = cfg.devId[0] && cfg.mqttPass[0];
}

// ------------------------------------------------ Wi-Fi setup over Bluetooth (Espressif provisioning)
// QR on the box: {"ver":"v1","name":"PROV_<devId>","pop":"<setup code>","transport":"ble"}
static volatile bool provActive = false, provEndPending = false;
static volatile uint8_t provNote = 0;            // 1 got credentials, 2 wrong password, 3 connected
static uint32_t provStartMs = 0, wifiDownSince = 0, bootHeldSince = 0;
static const uint32_t PROV_WINDOW_MS = 20UL * 60000;   // a setup window lasts 20 min
static const uint32_t WIFI_LOST_MS   = 20UL * 60000;   // open setup after 20 min without Wi-Fi
static const int      PIN_BOOT       = 0;              // BOOT button (SW2), push-pin in the lid
static void provEvent(void *, esp_event_base_t base, int32_t id, void *) {
  if (base != WIFI_PROV_EVENT) return;
  if (id == WIFI_PROV_CRED_RECV) provNote = 1;
  else if (id == WIFI_PROV_CRED_FAIL) provNote = 2;
  else if (id == WIFI_PROV_CRED_SUCCESS) provNote = 3;
  else if (id == WIFI_PROV_END) provEndPending = true;
}
static void bleName(char *out, size_t n) { snprintf(out, n, "PROV_%.23s", cfg.devId); }
static bool hasStoredWifi() {
  wifi_config_t c; memset(&c, 0, sizeof(c));
  return esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0] != 0;
}
static void logEvent(const char *kind, const char *detail);
static void startProvisioning(const char *why) {
  if (provActive || !haveCfg) return;
  wifi_prov_mgr_config_t c = {};
  c.scheme = wifi_prov_scheme_ble;
  // scheme_event_handler left empty: BT memory is kept, so setup can open again later
  if (wifi_prov_mgr_init(c) != ESP_OK) return;
  esp_event_handler_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, provEvent, NULL);
  char name[32]; bleName(name, sizeof(name));
  if (wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, cfg.pop, name, NULL) != ESP_OK) {
    esp_event_handler_unregister(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, provEvent);
    wifi_prov_mgr_deinit();
    return;
  }
  provActive = true; provNote = 0; provStartMs = millis();
  logEvent("SETUP", why);
}
static void serviceProvisioning() {
  // BOOT held 5 s -> setup mode (the client changed router or password)
  if (digitalRead(PIN_BOOT) == LOW) {
    if (!bootHeldSince) bootHeldSince = millis();
    else if (millis() - bootHeldSince > 5000 && !provActive) startProvisioning("BOOT button held");
  } else bootHeldSince = 0;
  bool up = WiFi.status() == WL_CONNECTED;
  if (up) wifiDownSince = 0; else if (!wifiDownSince) wifiDownSince = millis();
  if (!provActive && haveCfg && hasStoredWifi() && wifiDownSince && millis() - wifiDownSince > WIFI_LOST_MS) {
    wifiDownSince = millis();                    // next window not before another 20 min
    startProvisioning("no Wi-Fi for 20 min");
  }
  if (provActive && millis() - provStartMs > PROV_WINDOW_MS && provNote != 1) wifi_prov_mgr_stop_provisioning();
  if (provEndPending) {
    provEndPending = false;
    esp_event_handler_unregister(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, provEvent);
    wifi_prov_mgr_deinit();
    provActive = false;
    logEvent("SETUP", provNote == 3 ? "Wi-Fi set by the app" : "setup window closed");
    if (WiFi.status() != WL_CONNECTED) WiFi.begin();       // stored credentials (old or new)
  }
}

// ------------------------------------------------ angle-zero calibration (runtime)
// Start values = calibration.h (factory default, normally "uncalibrated"); replaced by the
// values the backend sends after a cable session, which are kept in flash (NVS).
static float calAng[3] = {ANGLE_OFFSET[0], ANGLE_OFFSET[1], ANGLE_OFFSET[2]};  // deg, subtracted
static float calU[3]   = {U_TRIM[0], U_TRIM[1], U_TRIM[2]};                    // multiplied
static char  calId[41] = CALIB_ID;
enum CalState : uint8_t { CAL_OFF, CAL_RUN, CAL_DONE, CAL_FAILED };
static CalState calState = CAL_OFF;
static const float    SAME_PHASE_DEG  = 10.0f;   // |B|,|C| vs A below this = calibration cable
static const uint16_t CAL_ENTER_S     = 30;      // seconds of "same phase" before starting
static const uint32_t CAL_WARMUP_S    = 1800;    // the backend ignores the first 30 min
static const uint32_t CAL_NEED_MIN    = 20;      // measuring minutes the backend needs
static const uint32_t CAL_TIMEOUT_S   = 5400;    // no result after 90 min: say so on screen
static uint16_t sameRun = 0, diffRun = 0;
static uint32_t calStartMs = 0, calStartUtc = 0, calMinuteAt = 0;
static char     calSession[12] = "";
static char     calIdAtStart[41] = "";
static char     calMsg[48] = "";
static float    cmB[60], cmC[60], cmUa[60], cmUb[60], cmUc[60];
static uint8_t  cmN = 0;
// set in the MQTT message callback, done in loop() (the client must not publish from its callback)
static bool ackPending = false, ackOk = false;
static char ackId[41] = "", ackErr[48] = "";

// ------------------------------------------------ store-and-forward OUTBOX (SD card)
// Every 10-minute aggregate is appended to /k2u/outbox/live_YYYYMMDD.jsonl on the SD
// card only (no SD card = no backup: aggregates are sent live, or lost while offline). Whenever MQTT is up, the outbox is sent OLDEST FILE
// FIRST at QoS 1 with its original time stamps; the read position advances only on
// PUBACK and is kept in /k2u/state/<file>.off, so a power cut never resends or loses a
// line. A fully acknowledged file is MOVED to /k2u/sent/ (kept as the record, not
// deleted). Any *.jsonl copied into /k2u/outbox/ on a PC (e.g. the mock backlog) is
// sent the same way.
static const char  *OUTBOX_DIR = "/k2u/outbox";
static const char  *SENT_DIR   = "/k2u/sent";
static const char  *STATE_DIR  = "/k2u/state";
static const size_t SD_CAP     = 50UL * 1024 * 1024;   // buf_fill reference, SD
Preferences prefs;
static uint32_t lostNoSd   = 0;                  // aggregates lost: no SD card and offline
static uint32_t aggPending = 0;                  // unsent outbox bytes
static uint32_t aggSeq     = 0;                  // monotonic aggregate sequence
static uint32_t sentTotal  = 0;                  // aggregates acknowledged since boot

// ------------------------------------------------------------------- peripherals
ATM90E32 eic{};
RTC_DS3231 rtc;
WiFiClientSecure net;
MQTTClient mqtt(1024);

// ------------------------------------------------------------------------ state
static bool     haveSD = false, haveRTC = false, timeValid = false;
static File     rawFile;
static char     rawDate[11] = "";
static bool     rawIsCal = false;      // the open raw file is a CAL_ file
static uint32_t rowsWritten = 0, sdErrors = 0, seq = 0;
static char     lastError[64] = "none";

// 10-minute accumulator (UTC epoch windows: :00 :10 :20 ...)
struct Agg {
  uint32_t winStart;          // epoch of the window start
  uint16_t n, nValid;
  double   k2uSq, k0uSq;      // for the RMS (GOST 10-minute value)
  float    k2uMin, k2uMax;
  uint16_t ex2, ex4;          // seconds above 2 % and 4 %
  double   bCos, bSin, cCos, cSin;   // circular means of the angles of B, C vs A
  double   p2Cos, p2Sin; uint16_t nPhi2;
  bool     event;             // dip / swell / interruption inside the window
  bool     timeOk;            // the clock was UTC-correct when this window opened
  double   tempSum;           // node temperature (DS3231), for temp_mean / temp_max
  uint16_t tempN;
  float    tempMax;
  float    k2uBuf[AGG_SECONDS];
} agg;

static void aggReset(uint32_t winStart) {
  memset(&agg, 0, sizeof(agg));
  agg.winStart = winStart;
  agg.timeOk = timeValid;
  agg.k2uMin = 1e9f; agg.k2uMax = -1e9f;
  agg.tempMax = -1e9f;
}

// ------------------------------------------------------------------- helpers
static float norm180(float d) { while (d > 180.0f) d -= 360.0f; while (d <= -180.0f) d += 360.0f; return d; }
static float norm360(float d) { while (d >= 360.0f) d -= 360.0f; while (d < 0.0f) d += 360.0f; return d; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Node temperature from the DS3231's built-in sensor (±3 °C, 0.25 °C steps, the chip
// refreshes it every 64 s). It is the air inside the node's enclosure, not the inverter's
// heat sink, and includes the board's own warming. Read every 10 s; NAN until the first
// plausible reading. Sent as "temp" (telemetry) and "temp_mean"/"temp_max" (aggregates).
static float boardTemp = NAN;
static uint32_t nextTempRead = 0;
static void readBoardTemp() {
  if (!haveRTC || (int32_t)(millis() - nextTempRead) < 0) return;
  nextTempRead = millis() + 10000;
  float t = rtc.getTemperature();
  if (t > -40.0f && t < 85.0f) boardTemp = t;
}

static uint32_t nowUtc() { return haveRTC ? rtc.now().unixtime() : (uint32_t)time(nullptr); }
static void fmtUtc(uint32_t t, char *out, size_t n) {
  DateTime d(t);
  snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02dZ", d.year(), d.month(), d.day(),
           d.hour(), d.minute(), d.second());
}

// ============================================================ ATM90E32 raw read
static uint16_t atmReadReg(uint16_t address) {
  uint16_t addr = address | 0x8000;
  SPI.beginTransaction(SPISettings(200000, MSBFIRST, SPI_MODE3));
  digitalWrite(PIN_ATM_CS, LOW);
  delayMicroseconds(10);
  SPI.transfer((addr >> 8) & 0xFF);
  SPI.transfer(addr & 0xFF);
  delayMicroseconds(4);
  uint16_t hi = SPI.transfer(0x00);
  uint16_t lo = SPI.transfer(0x00);
  digitalWrite(PIN_ATM_CS, HIGH);
  delayMicroseconds(10);
  SPI.endTransaction();
  return (hi << 8) | lo;
}
static float readVoltageAngle(uint8_t phase) {          // RAW angle; offsets in loop()
  return norm180((int16_t)atmReadReg(0xFD + phase) / 10.0f);
}


#ifdef SIMULATE
// ===================================================================== simulator
// Builds Ua, Ub, Uc from chosen symmetrical components, so the K2U the node then
// computes is the K2U that was generated (closed loop through k2u::compute):
//   Ua = U0 + U1 + U2,  Ub = U0 + a^2 U1 + a U2,  Uc = U0 + a U1 + a^2 U2
// Profile (local time = UTC+5): K2U ~0.4 % at night rising to ~1.4 % at the PV
// midday peak, slow phi2 drift, small K0U, rare 2-3 % excursions of a few
// minutes — inside GOST 32144-2013 (95 % of 10-min values <= 2 %, all <= 4 %).
static float simNoise(uint32_t k) {               // deterministic noise in [-1, 1]
  k ^= k >> 16; k *= 0x7feb352d; k ^= k >> 15; k *= 0x846ca68b; k ^= k >> 16;
  return (k & 0xFFFF) / 32767.5f - 1.0f;
}
static void simulatePhasors(uint32_t t, float &ua, float &ub, float &uc,
                            float &aa, float &ab, float &ac, float &fr) {
  const float D2R = M_PI / 180.0f;
  float hourLocal = fmodf((t + 5 * 3600) / 3600.0f, 24.0f);
  float sun = cosf((hourLocal - 13.0f) / 6.5f * (M_PI / 2.0f));
  if (sun < 0) sun = 0;                                         // 06:30-19:30 daylight
  uint32_t minute = t / 60;
  float k2 = 0.40f + 1.00f * sun + 0.10f * simNoise(minute) + 0.03f * simNoise(t);
  if ((minute % 997) < 4) k2 += 1.2f;                           // rare short excursion
  if (k2 < 0.05f) k2 = 0.05f;
  float k0 = 0.60f + 0.40f * sun + 0.05f * simNoise(minute * 7 + 1);
  float u1 = 221.0f - 4.0f * sun + 1.5f * simNoise(minute * 3 + 2) + 0.2f * simNoise(t * 5);
  float th2 = 200.0f + 25.0f * sinf(t / 5400.0f) + 5.0f * simNoise(minute * 11 + 3);
  float th0 = 40.0f + 15.0f * sinf(t / 7200.0f);
  float U1r = u1, U1i = 0;
  float U2r = u1 * k2 / 100.0f * cosf(th2 * D2R), U2i = u1 * k2 / 100.0f * sinf(th2 * D2R);
  float U0r = u1 * k0 / 100.0f * cosf(th0 * D2R), U0i = u1 * k0 / 100.0f * sinf(th0 * D2R);
  const float aR = -0.5f, aI = 0.8660254f, a2R = -0.5f, a2I = -0.8660254f;
  float Ar = U0r + U1r + U2r,                                   Ai = U0i + U1i + U2i;
  float Br = U0r + (a2R*U1r - a2I*U1i) + (aR*U2r - aI*U2i),     Bi = U0i + (a2R*U1i + a2I*U1r) + (aR*U2i + aI*U2r);
  float Cr = U0r + (aR*U1r - aI*U1i) + (a2R*U2r - a2I*U2i),     Ci = U0i + (aR*U1i + aI*U1r) + (a2R*U2i + a2I*U2r);
  ua = hypotf(Ar, Ai); ub = hypotf(Br, Bi); uc = hypotf(Cr, Ci);
  float refA = atan2f(Ai, Ar) / D2R;                            // chip reports angles vs Ua
  aa = 0.0f;
  ab = norm180(atan2f(Bi, Br) / D2R - refA);
  ac = norm180(atan2f(Ci, Cr) / D2R - refA);
  fr = 50.0f + 0.03f * simNoise(t * 13 + 4);
}
#endif

// ==================================================================== SD storage
static void logEvent(const char *kind, const char *detail);

static bool initSD() {
  if (!SD.begin(PIN_SD_CS, SPI, 16000000)) { snprintf(lastError, sizeof(lastError), "SD mount failed"); return false; }
  if (!SD.exists("/k2u")) SD.mkdir("/k2u");
  return true;
}
static bool openRawFor(uint32_t t) {
  DateTime d(t);
  char date[11];
  snprintf(date, sizeof(date), "%04d-%02d-%02d", d.year(), d.month(), d.day());
  bool wantCal = calState != CAL_OFF;
  if (strcmp(date, rawDate) == 0 && rawFile && rawIsCal == wantCal) return true;
  if (rawFile) { rawFile.flush(); rawFile.close(); }
  char path[32];
#ifdef SIMULATE
  snprintf(path, sizeof(path), "/k2u/SIM_%s.csv", date);  // simulated: never mixed with measurements
#else
  if (wantCal) snprintf(path, sizeof(path), "/k2u/CAL_%s.csv", date);  // calibration cable: raw, never mixed
  else         snprintf(path, sizeof(path), "/k2u/%s.csv", date);      // one file per UTC day
#endif
  bool isNew = !SD.exists(path);
  rawFile = SD.open(path, FILE_APPEND);
  if (!rawFile) { sdErrors++; snprintf(lastError, sizeof(lastError), "open %s failed", path); return false; }
  if (isNew) { rawFile.println(F("ts_utc,seq,ua,ub,uc,ang_a,ang_b,ang_c,freq,u1,k2u,k0u,phi2,status,time_ok")); rawFile.flush(); }
  strncpy(rawDate, date, sizeof(rawDate));
  rawIsCal = wantCal;
  logEvent("FILE", path);
  return true;
}
static void appendLine(const char *path, const char *header, const char *line) {
  if (!haveSD) return;
  bool isNew = !SD.exists(path);
  File h = SD.open(path, FILE_APPEND);
  if (!h) { sdErrors++; return; }
  if (isNew) h.println(header);
  h.println(line);
  h.close();
}
static void logEvent(const char *kind, const char *detail) {
  char ts[24]; fmtUtc(nowUtc(), ts, sizeof(ts));
  char line[160];
  snprintf(line, sizeof(line), "%s,%s,%s", ts, kind, detail);
  Serial.printf("# EVENT %s\n", line);
  appendLine("/k2u/events.csv", "ts_utc,kind,detail", line);
}

// ================================================================== outbox (queue)
static fs::FS *queueFs() { return haveSD ? (fs::FS *)&SD : nullptr; }   // the SD card is the only backup

static void ensureDirs(fs::FS &fs) {
  if (!fs.exists("/k2u")) fs.mkdir("/k2u");
  if (!fs.exists(OUTBOX_DIR)) fs.mkdir(OUTBOX_DIR);
  if (!fs.exists(SENT_DIR)) fs.mkdir(SENT_DIR);
  if (!fs.exists(STATE_DIR)) fs.mkdir(STATE_DIR);
}
static void liveName(uint32_t t, char *out, size_t n) {
  DateTime d(t);
  snprintf(out, n, "live_%04d%02d%02d.jsonl", d.year(), d.month(), d.day());
}
static uint32_t readOff(fs::FS &fs, const char *name) {
  char p[112]; snprintf(p, sizeof(p), "%s/%s.off", STATE_DIR, name);
  if (!fs.exists(p)) return 0;
  File f = fs.open(p, FILE_READ);
  if (!f) return 0;
  uint32_t v = f.parseInt(); f.close(); return v;
}
static void writeOff(fs::FS &fs, const char *name, uint32_t off) {
  char p[112]; snprintf(p, sizeof(p), "%s/%s.off", STATE_DIR, name);
  File f = fs.open(p, FILE_WRITE);
  if (f) { f.print(off); f.close(); }
}
// Oldest = lexicographically smallest *.jsonl name (000_mock... sorts before live_...).
static bool oldestFile(fs::FS &fs, char *out, size_t n) {
  File dir = fs.open(OUTBOX_DIR);
  if (!dir || !dir.isDirectory()) return false;
  bool found = false;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    const char *nm = f.name();
    const char *base = strrchr(nm, '/'); base = base ? base + 1 : nm;
    size_t L = strlen(base);
    if (!f.isDirectory() && base[0] != '.' && L > 6 && strcmp(base + L - 6, ".jsonl") == 0 && (!found || strcmp(base, out) < 0)) {
      strncpy(out, base, n - 1); out[n - 1] = 0; found = true;
    }
    f.close();
  }
  dir.close();
  return found;
}
static bool publishAggregateNow(const char *json);
static void enqueueAggregate(const char *json, uint32_t t) {
  fs::FS *fs = queueFs();
  if (!fs) {                                   // no SD card: live only, never internal flash
    if (!publishAggregateNow(json)) { lostNoSd++; snprintf(lastError, sizeof(lastError), "no SD card: aggregate lost (offline)"); }
    return;
  }
  ensureDirs(*fs);
  char nm[40], p[96]; liveName(t, nm, sizeof(nm));
  snprintf(p, sizeof(p), "%s/%s", OUTBOX_DIR, nm);
  File f = fs->open(p, FILE_APPEND);
  if (!f) { sdErrors++; snprintf(lastError, sizeof(lastError), "outbox append failed"); return; }
  f.println(json);
  f.close();
}
static uint32_t outboxPending(fs::FS &fs) {
  uint32_t total = 0;
  File dir = fs.open(OUTBOX_DIR);
  if (!dir || !dir.isDirectory()) return 0;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    const char *nm = f.name(); const char *base = strrchr(nm, '/'); base = base ? base + 1 : nm;
    if (!f.isDirectory() && base[0] != '.') { uint32_t off = readOff(fs, base); if (f.size() > off) total += f.size() - off; }
    f.close();
  }
  dir.close();
  return total;
}
// Send for at most budgetMs. Returns true when the outbox of this filesystem is empty.
static bool drainFs(fs::FS &fs, size_t cap, uint32_t budgetMs) {
  uint32_t t0 = millis();
  char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/aggregate", cfg.devId);
  char today[40]; liveName(nowUtc(), today, sizeof(today));
  while (millis() - t0 < budgetMs) {
    if (!mqtt.connected()) return false;
    char name[64];
    if (!oldestFile(fs, name, sizeof(name))) return true;
    char path[112]; snprintf(path, sizeof(path), "%s/%s", OUTBOX_DIR, name);
    File f = fs.open(path, FILE_READ);
    if (!f) return false;
    size_t size = f.size();
    uint32_t off = readOff(fs, name);
    if (off >= size) {                          // fully acknowledged
      f.close();
      if (strcmp(name, today) == 0) return true;  // today's file is still being written
      char dst[112]; snprintf(dst, sizeof(dst), "%s/%s", SENT_DIR, name);
      if (fs.exists(dst)) fs.remove(dst);
      fs.rename(path, dst);                     // keep it as the record
      char st[112]; snprintf(st, sizeof(st), "%s/%s.off", STATE_DIR, name);
      fs.remove(st);
      logEvent("SENT", name);
      continue;
    }
    f.seek(off);
    bool fail = false;
    while (millis() - t0 < budgetMs && f.available()) {
      String line = f.readStringUntil('\n');
      size_t next = f.position();
      line.trim();
      if (line.length() > 2 && line.endsWith("}")) {
        float fill = clampf((float)(size - off) / (float)cap, 0.0f, 1.0f);
        char extra[32]; snprintf(extra, sizeof(extra), ",\"buf_fill\":%.4f}", fill);
        line.remove(line.length() - 1);
        line += extra;
        esp_task_wdt_reset();
        if (!mqtt.publish(topic, line.c_str(), line.length(), false, 1)) {   // waits for PUBACK
          snprintf(lastError, sizeof(lastError), "agg publish failed (err %d)", mqtt.lastError());
          fail = true; break;
        }
        sentTotal++;
      }
      off = next;
    }
    f.close();
    writeOff(fs, name, off);
    if (fail) return false;
  }
  return false;
}
static void drainOutbox(uint32_t budgetMs) {
  static uint32_t idleUntil = 0;                // nothing to send: look again in 5 s
  if (!mqtt.connected() || (int32_t)(millis() - idleUntil) < 0) return;
  if (!haveSD) { idleUntil = millis() + 5000; return; }
  if (drainFs(SD, SD_CAP, budgetMs)) idleUntil = millis() + 5000;
}


// ============================================================ USB upload to the outbox
// Lets the PC put a file into the outbox WITHOUT taking the card out:
//   PC:    K2U-UPLOAD <name.jsonl> <lines>\n         board: K2U-READY
//   PC:    20 lines                                  board: K2U-ACK <lines so far>
//   ...                                              board: K2U-DONE <lines>
// The file is written to /k2u/upload.tmp and only renamed into the outbox when every
// line has arrived, so an interrupted upload never leaves half a file to be sent.
// Measuring pauses while the upload runs. Tool: tools/upload_outbox.py.
static void serviceSerialUpload() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "K2U-INFO") {                     // read by the k2u.uz installer
    JsonDocument d;
    d["fw"] = FW_VERSION; d["dev_id"] = cfg.devId; d["site_id"] = cfg.siteId; d["calib_id"] = calId;
    d["mac"] = WiFi.macAddress(); d["sd"] = haveSD; d["configured"] = haveCfg;
    wifi_config_t wc; memset(&wc, 0, sizeof(wc));
    d["wifi"] = esp_wifi_get_config(WIFI_IF_STA, &wc) == ESP_OK ? (const char *)wc.sta.ssid : "";
    Serial.print(F("K2U-INFO ")); serializeJson(d, Serial); Serial.println();
    return;
  }
  if (cmd.startsWith("K2U-CFG ")) {              // written by the k2u.uz installer over USB
    JsonDocument d;
    if (deserializeJson(d, cmd.substring(8))) { Serial.println(F("K2U-CFG-ERR bad json")); return; }
    const char *dev = d["dev_id"] | "", *site = d["site_id"] | "", *pass = d["mqtt_pass"] | "";
    const char *host = d["mqtt_host"] | "k2u.uz", *pop = d["pop"] | "";
    uint16_t port = d["mqtt_port"] | 8883;
    if (!dev[0] || strlen(dev) > 40 || !site[0] || strlen(site) > 40 || !pass[0] || strlen(pass) > 64 ||
        strlen(host) > 64 || strlen(pop) < 6 || strlen(pop) > 16) { Serial.println(F("K2U-CFG-ERR missing or too long")); return; }
    Preferences c; c.begin("k2ucfg", false);
    c.putString("dev", dev); c.putString("site", site); c.putString("pass", pass);
    c.putString("host", host); c.putUShort("port", port); c.putString("pop", pop);
    const char *api = d["api_host"] | "";        // optional: web API for the calibration check
    if (api[0] && strlen(api) <= 64) c.putString("api", api);
    c.end();
    const char *ssid = d["wifi_ssid"] | "";     // optional: e.g. the workshop Wi-Fi for calibration
    if (ssid[0]) { WiFi.persistent(true); WiFi.begin(ssid, d["wifi_pass"] | ""); }
    Serial.printf("K2U-CFG-OK %s\n", dev);
    Serial.flush(); delay(800);
    ESP.restart();
  }
  if (cmd == "K2U-CALCLEAR") {                // forget the stored calibration (back to calibration.h)
    prefs.remove("calAng"); prefs.remove("calU"); prefs.remove("calId");
    Serial.println(F("K2U-CALCLEARED (restart to load calibration.h)"));
    return;
  }
  if (!cmd.startsWith("K2U-UPLOAD ")) return;
  int sp = cmd.indexOf(' ', 11);
  String name = sp > 0 ? cmd.substring(11, sp) : "";
  uint32_t want = sp > 0 ? (uint32_t)cmd.substring(sp + 1).toInt() : 0;
  fs::FS *fs = queueFs();
  if (!fs || name.length() < 7 || !name.endsWith(".jsonl") || name.indexOf('/') >= 0 || want == 0) {
    Serial.println(F("K2U-ABORT bad command or no storage")); return;
  }
  ensureDirs(*fs);
  const char *tmp = "/k2u/upload.tmp";
  fs->remove(tmp);
  File f = fs->open(tmp, FILE_WRITE);
  if (!f) { Serial.println(F("K2U-ABORT cannot open temp file")); return; }
  Serial.println(F("K2U-READY"));
  uint32_t got = 0, lastRx = millis();
  while (got < want) {
    esp_task_wdt_reset();
    if (Serial.available()) {
      String l = Serial.readStringUntil('\n');
      l.trim();
      lastRx = millis();
      if (l.length() == 0) continue;
      if (l == "K2U-CANCEL") break;
      f.println(l);
      got++;
      if (got % 20 == 0 || got == want) { f.flush(); Serial.printf("K2U-ACK %lu\n", (unsigned long)got); }
    } else if (millis() - lastRx > 20000) break;
    else delay(1);
  }
  f.close();
  if (got != want) { fs->remove(tmp); Serial.printf("K2U-ABORT got %lu of %lu lines\n", (unsigned long)got, (unsigned long)want); return; }
  char dst[112]; snprintf(dst, sizeof(dst), "%s/%s", OUTBOX_DIR, name.c_str());
  char st[112];  snprintf(st, sizeof(st), "%s/%s.off", STATE_DIR, name.c_str());
  char sent[112]; snprintf(sent, sizeof(sent), "%s/%s", SENT_DIR, name.c_str());
  fs->remove(dst); fs->remove(st); fs->remove(sent);
  bool ok = fs->rename(tmp, dst);
  aggPending = outboxPending(*fs);
  Serial.printf("K2U-DONE %lu %s\n", (unsigned long)got, ok ? "queued" : "RENAME-FAILED");
  logEvent("UPLOAD", name.c_str());
}

// ==================================================================== networking
static uint32_t wifiRetryAt = 0, mqttRetryAt = 0;
static uint8_t  wifiBackoff = 0;

static void syncTimeFromNtp() {
  if (WiFi.status() != WL_CONNECTED) return;
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  time_t t = 0;
  for (int i = 0; i < 30 && t < 1700000000; i++) { delay(100); esp_task_wdt_reset(); t = time(nullptr); }
  if (t > 1700000000) {
    if (haveRTC) rtc.adjust(DateTime((uint32_t)t));
    if (!timeValid) logEvent("TIME", "RTC set to UTC from NTP");
    timeValid = true;
    prefs.putBool("rtcUtc", true);
  }
}

static void publishNoSdAlert();
static void serviceNetwork() {
  if (provActive) { if (mqtt.connected()) mqtt.loop(); return; }   // the setup manager drives Wi-Fi
  if (WiFi.status() != WL_CONNECTED) {
    if ((int32_t)(millis() - wifiRetryAt) >= 0) {
      WiFi.disconnect();
      if (hasStoredWifi()) WiFi.begin();       // credentials from the app / installer (NVS)
      // 15 s, 30 s, 1, 2, 4, 8 min, then every 10 min until the hotspot appears
      wifiBackoff = wifiBackoff < 6 ? wifiBackoff + 1 : 6;
      uint32_t wait = 7500UL << wifiBackoff;
      if (wait > 600000UL) wait = 600000UL;
      wifiRetryAt = millis() + wait;
    }
    return;
  }
  wifiBackoff = 0;
  if (!timeValid) syncTimeFromNtp();
  if (!haveCfg || strlen(cfg.mqttHost) == 0) return;            // not set up yet / MQTT off
  if (mqtt.connected()) { mqtt.loop(); return; }
  if ((int32_t)(millis() - mqttRetryAt) < 0) return;
  mqttRetryAt = millis() + 30000;                             // one attempt per 30 s
  esp_task_wdt_reset();
  if (mqtt.connect(cfg.devId, cfg.devId, cfg.mqttPass)) {
    Serial.printf("# MQTT connected to %s:%d as %s\n", cfg.mqttHost, cfg.mqttPort, cfg.devId);
    char ct[96]; snprintf(ct, sizeof(ct), "k2u/%s/cmd", cfg.devId);
    mqtt.subscribe(ct, 1);                    // calibration from the backend (retained)
    publishNoSdAlert();
    logEvent("MQTT", "connected");
  } else {
    char tlsErr[100] = "";
    net.lastError(tlsErr, sizeof(tlsErr));
    // returnCode: 4 = bad user/password, 5 = not authorised (broker), 0 = TLS/TCP level
    Serial.printf("# MQTT connect FAILED: lwmqtt err %d, broker rc %d, tls '%s'\n",
                  mqtt.lastError(), mqtt.returnCode(), tlsErr);
    snprintf(lastError, sizeof(lastError), "mqtt err %d rc %d", mqtt.lastError(), mqtt.returnCode());
  }
}

static bool publishAggregateNow(const char *json) {
  if (!mqtt.connected()) return false;
  String line(json);
  if (line.endsWith("}")) { line.remove(line.length() - 1); line += ",\"buf_fill\":0}"; }
  char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/aggregate", cfg.devId);
  bool ok = mqtt.publish(topic, line.c_str(), line.length(), false, 1);
  if (ok) sentTotal++;
  return ok;
}
static void publishNoSdAlert() {               // once per connection: k2u.uz shows "NO SD CARD"
  if (haveSD || !mqtt.connected() || !timeValid) return;
  JsonDocument d;
  char ts[24]; fmtUtc(nowUtc(), ts, sizeof(ts));
  d["schema_version"] = 2; d["ts"] = ts; d["dev_id"] = cfg.devId; d["site_id"] = cfg.siteId;
  d["type"] = "NO_SD_CARD";
  char msg[96]; snprintf(msg, sizeof(msg), "no SD card: no backup while offline (%lu aggregates lost since start)", (unsigned long)lostNoSd);
  d["message"] = msg;
  char payload[300]; size_t n = serializeJson(d, payload, sizeof(payload));
  char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/alert", cfg.devId);
  mqtt.publish(topic, payload, n, false, 1);
}

// ==================================================================== payloads
static void publishTelemetry(uint32_t t, float ua, float ub, float uc, float aa, float ab, float ac,
                             float fr, const k2u::Unbalance &u, const char *status) {
  if (!mqtt.connected() || !timeValid) return;
  JsonDocument d;
  char ts[24]; fmtUtc(t, ts, sizeof(ts));
  d["schema_version"] = 2;
  d["ts"] = ts; d["dev_id"] = cfg.devId; d["site_id"] = cfg.siteId;
  d["node_type"] = NODE_TYPE; d["fw_version"] = FW_VERSION; d["calib_id"] = calId;
  d["seq"] = seq;
  d["u_a"] = clampf(ua, 0, 500); d["u_b"] = clampf(ub, 0, 500); d["u_c"] = clampf(uc, 0, 500);
  d["k2u"] = clampf(u.k2u, 0, 100);
  d["k0u"] = clampf(u.k0u, 0, 100);
  if (!isnan(u.phi2)) d["phi2"] = norm360(u.phi2 - u.phi1);       // arg(U2/U1)
  d["angle_b_deg"] = norm180(ab - aa);
  d["angle_c_deg"] = norm180(ac - aa);
  if (fr >= 40.0f && fr <= 70.0f) d["freq"] = fr;
  d["status"] = status;
  d["buf_fill"] = haveSD ? clampf((float)aggPending / (float)SD_CAP, 0, 1) : 0.0f;
  if (!isnan(boardTemp)) d["temp"] = roundf(boardTemp * 100.0f) / 100.0f;
  d["source"] = "device";
  d["simulated"] = IS_SIMULATED;
  char payload[640]; size_t n = serializeJson(d, payload, sizeof(payload));
  char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/telemetry", cfg.devId);
  mqtt.publish(topic, payload, n, false, 0);
}

// Close the 10-minute window: GOST 32144-2013 value = RMS of the 1-s values.
static void closeAggregate() {
  if (agg.n == 0) return;
  JsonDocument d;
  char ts[24]; fmtUtc(agg.winStart + AGG_SECONDS, ts, sizeof(ts));   // END of interval
  d["schema_version"] = 2;
  d["ts"] = ts; d["dev_id"] = cfg.devId; d["site_id"] = cfg.siteId;
  d["node_type"] = NODE_TYPE; d["fw_version"] = FW_VERSION; d["calib_id"] = calId;
  d["seq"] = ++aggSeq; prefs.putUInt("aggSeq", aggSeq);
  bool flag = agg.event || agg.nValid < (uint16_t)(0.9f * AGG_SECONDS);
  if (agg.nValid > 0) {
    float *b = agg.k2uBuf; uint16_t n = agg.nValid;
    for (uint16_t i = 1; i < n; i++) {                       // insertion sort for p95
      float key = b[i]; int16_t j = i - 1;
      while (j >= 0 && b[j] > key) { b[j + 1] = b[j]; j--; }
      b[j + 1] = key;
    }
    d["k2u_avg"] = clampf(sqrt(agg.k2uSq / n), 0, 100);
    d["k2u_min"] = clampf(agg.k2uMin, 0, 100);
    d["k2u_max"] = clampf(agg.k2uMax, 0, 100);
    d["k2u_p95"] = clampf(b[(uint16_t)(0.95f * (n - 1))], 0, 100);
    d["exceed_2pct_s"] = agg.ex2;
    d["exceed_4pct_s"] = agg.ex4;
    d["k0u_avg"] = clampf(sqrt(agg.k0uSq / n), 0, 100);
    d["angle_b_deg"] = norm180(atan2(agg.bSin, agg.bCos) * 180.0 / M_PI);
    d["angle_c_deg"] = norm180(atan2(agg.cSin, agg.cCos) * 180.0 / M_PI);
    if (agg.nPhi2 > 0) d["phi2_deg"] = norm360(atan2(agg.p2Sin, agg.p2Cos) * 180.0 / M_PI);
  }
  if (agg.tempN > 0) {
    d["temp_mean"] = roundf((float)(agg.tempSum / agg.tempN) * 100.0f) / 100.0f;
    d["temp_max"]  = roundf(agg.tempMax * 100.0f) / 100.0f;
  }
  d["flag"] = flag;
  d["simulated"] = IS_SIMULATED;
  char json[768]; serializeJson(d, json, sizeof(json));
  Serial.printf("# AGG %s\n", json);
  if (timeValid && agg.timeOk) enqueueAggregate(json, agg.winStart + AGG_SECONDS);  // only correctly time-stamped windows leave the node
  else Serial.println(F("# AGG not queued: clock was not UTC-correct for this window"));
}

static void accumulate(float ua, float ub, float uc, float aa, float ab, float ac,
                       const k2u::Unbalance &u) {
  agg.n++;
  bool present = ua > U_PRESENT && ub > U_PRESENT && uc > U_PRESENT;
  if (ua < U_DIP || ub < U_DIP || uc < U_DIP || ua > U_SWELL || ub > U_SWELL || uc > U_SWELL) agg.event = true;
  if (!present || agg.nValid >= AGG_SECONDS) return;
  agg.k2uBuf[agg.nValid++] = u.k2u;
  agg.k2uSq += (double)u.k2u * u.k2u;
  agg.k0uSq += (double)u.k0u * u.k0u;
  if (u.k2u < agg.k2uMin) agg.k2uMin = u.k2u;
  if (u.k2u > agg.k2uMax) agg.k2uMax = u.k2u;
  if (u.k2u > 2.0f) agg.ex2++;
  if (u.k2u > 4.0f) agg.ex4++;
  const double D2R = M_PI / 180.0;
  agg.bCos += cos((ab - aa) * D2R); agg.bSin += sin((ab - aa) * D2R);
  agg.cCos += cos((ac - aa) * D2R); agg.cSin += sin((ac - aa) * D2R);
  if (!isnan(u.phi2)) {
    double p = (u.phi2 - u.phi1) * D2R;
    agg.p2Cos += cos(p); agg.p2Sin += sin(p); agg.nPhi2++;
  }
}

// ============================================================ calibration logic
static float medianOf(const float *v, uint8_t n) {
  float s[60];
  for (uint8_t i = 0; i < n; i++) s[i] = v[i];
  for (uint8_t i = 1; i < n; i++) { float k = s[i]; int8_t j = i - 1; while (j >= 0 && s[j] > k) { s[j + 1] = s[j]; j--; } s[j + 1] = k; }
  return n == 0 ? NAN : (n & 1 ? s[n / 2] : 0.5f * (s[n / 2 - 1] + s[n / 2]));
}
static void loadCalibration() {
  if (prefs.getBytesLength("calAng") == sizeof(calAng) && prefs.getBytesLength("calU") == sizeof(calU)) {
    prefs.getBytes("calAng", calAng, sizeof(calAng));
    prefs.getBytes("calU", calU, sizeof(calU));
    String id = prefs.getString("calId", CALIB_ID);
    strlcpy(calId, id.c_str(), sizeof(calId));
  }
}
static uint32_t parseIsoUtc(const char *s) {          // "2026-11-20T09:42:00.000Z" -> epoch
  int Y, M, D, h, m, sec;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
  return DateTime(Y, M, D, h, m, sec).unixtime();
}
static void startCalibration(uint32_t t) {
  calState = CAL_RUN;
  calStartMs = millis(); calStartUtc = timeValid ? t : 0; calMinuteAt = millis() + 60000;
  snprintf(calSession, sizeof(calSession), "%08lx", (unsigned long)esp_random());
  strlcpy(calIdAtStart, calId, sizeof(calIdAtStart));
  cmN = 0; calMsg[0] = 0;
  logEvent("CAL", "calibration cable detected: angle-zero test started");
}
static void stopCalibration() {
  calState = CAL_OFF;
  uint32_t t = nowUtc();
  aggReset(t - (t % AGG_SECONDS));                      // no window mixes cable and grid seconds
  logEvent("CAL", "three-phase supply again: calibration mode left");
}
// A calibration result from the backend: MQTT k2u/<dev>/cmd (retained) or the HTTPS check.
// Checks the limits, stores a CHANGED result in flash (NVS "k2u"), and queues the ack.
// Flash wins over calibration.h at every start, so the node always runs with the last result.
static void applyCalibration(JsonDocument &d, bool ackAlways, const char *via) {
  const char *id = d["calib_id"] | "";
  JsonArrayConst a = d["angle_offset"], u = d["u_scale"];
  bool ok = strcmp(d["dev_id"] | "", cfg.devId) == 0 && strlen(id) > 0 && strlen(id) < sizeof(calId)
            && a.size() == 3 && u.size() == 3;
  float na[3], nu[3];
  for (int i = 0; ok && i < 3; i++) {
    na[i] = a[i] | NAN; nu[i] = u[i] | NAN;
    ok = isfinite(na[i]) && isfinite(nu[i]) && fabsf(na[i]) <= 10.0f && nu[i] >= 0.8f && nu[i] <= 1.25f;
  }
  bool changed = ok && strcmp(id, calId) != 0;
  if (ackAlways || changed || !ok) {
    strlcpy(ackId, id, sizeof(ackId)); ackOk = ok; ackPending = true;
  }
  if (!ok) { strlcpy(ackErr, "values out of range", sizeof(ackErr)); return; }
  ackErr[0] = 0;
  if (changed) {
    memcpy(calAng, na, sizeof(calAng)); memcpy(calU, nu, sizeof(calU)); strlcpy(calId, id, sizeof(calId));
    prefs.putBytes("calAng", calAng, sizeof(calAng));
    prefs.putBytes("calU", calU, sizeof(calU));
    prefs.putString("calId", calId);
    char msg[80]; snprintf(msg, sizeof(msg), "%s (via %s)", calId, via);
    logEvent("CAL", msg);
    Serial.printf("# calibration %s applied via %s: B %+.3f C %+.3f deg\n", calId, via, calAng[1], calAng[2]);
  }
  // a NEW result for this cable session (the retained old one also arrives on connect)
  uint32_t issued = parseIsoUtc(d["issued_at"] | "");
  if (calState == CAL_RUN && strcmp(id, calIdAtStart) != 0 && (calStartUtc == 0 || issued + 120 >= calStartUtc)) {
    calState = CAL_DONE;
    strlcpy(calMsg, calId, sizeof(calMsg));
  }
}

// Backend -> node on k2u/<cfg.devId>/cmd. Never publishes here (see ackPending).
static void onMqttMessage(String &topic, String &payload) {
  JsonDocument d;
  if (deserializeJson(d, payload)) return;
  const char *cmd = d["cmd"] | "";
  if (strcmp(cmd, "set_calibration") == 0) {
    applyCalibration(d, true, "mqtt");
  } else if (strcmp(cmd, "calibration_failed") == 0 && calState == CAL_RUN) {
    calState = CAL_FAILED;
    strlcpy(calMsg, d["reason"] | "failed", sizeof(calMsg));
  }
}

// ---- calibration check over HTTPS: GET https://<apiHost>/api/calibration/<dev>/active
// At the first Wi-Fi connection after start-up and then every 6 h. Runs in its own task on
// core 0 so the 1 Hz sampling on core 1 never waits for the TLS handshake. Backup path to
// the retained MQTT command (e.g. after a broker reset); a failed check changes nothing.
static const uint32_t CAL_CHECK_PERIOD_MS = 6UL * 3600UL * 1000UL;
static const uint32_t CAL_CHECK_RETRY_MS  = 10UL * 60UL * 1000UL;
static volatile bool calFetchBusy = false, calFetchReady = false;
static volatile int  calFetchCode = 0;
static char     calFetchBody[640];
static uint32_t calCheckAt = 0;                 // 0: as soon as Wi-Fi is up
static bool     calCheckedOnce = false;

static void calFetchTask(void *) {
  {
    WiFiClientSecure c;
    c.setCACert(WEB_CA_ROOTS);
    HTTPClient h;
    h.setTimeout(10000); h.setConnectTimeout(10000); h.setReuse(false);
    char url[180];
    snprintf(url, sizeof(url), "https://%s/api/calibration/%s/active", cfg.apiHost, cfg.devId);
    int code = -1;
    if (h.begin(c, url)) {
      h.addHeader("Accept", "application/json");
      h.setUserAgent(String("k2u-node/") + FW_VERSION);
      code = h.GET();
      if (code == 200) {
        String b = h.getString();
        if (b.length() < sizeof(calFetchBody)) strlcpy(calFetchBody, b.c_str(), sizeof(calFetchBody));
        else code = -2;
      }
      h.end();
    }
    calFetchCode = code;
    calFetchReady = true;
  }                                              // client and TLS context freed here
  calFetchBusy = false;
  vTaskDelete(NULL);
}

static void serviceCalCheck() {
  if (calFetchReady) {                           // result of the last check (read on core 1)
    calFetchReady = false;
    if (calFetchCode == 200) {
      JsonDocument d;
      if (!deserializeJson(d, calFetchBody)) {
        if (d["calib_id"].is<const char *>()) applyCalibration(d, false, "api");
        else Serial.println(F("# calibration check: none on the server yet"));
      }
      calCheckAt = millis() + CAL_CHECK_PERIOD_MS;
    } else {
      Serial.printf("# calibration check failed (%d), retry in 10 min\n", (int)calFetchCode);
      calCheckAt = millis() + CAL_CHECK_RETRY_MS;
    }
  }
#ifdef SIMULATE
  return;                                        // simulator: keeps its own fixed calibration
#endif
  if (!haveCfg || calFetchBusy || WiFi.status() != WL_CONNECTED || !cfg.apiHost[0]) return;
  if (calCheckedOnce && (int32_t)(millis() - calCheckAt) < 0) return;
  if (calState == CAL_RUN) return;               // on the cable: the result comes over MQTT
  if (ESP.getFreeHeap() < 60000) { calCheckAt = millis() + CAL_CHECK_RETRY_MS; calCheckedOnce = true; return; }
  calCheckedOnce = true;
  calCheckAt = millis() + CAL_CHECK_PERIOD_MS;   // replaced when the result arrives
  calFetchBusy = true;
  if (xTaskCreatePinnedToCore(calFetchTask, "calcheck", 12288, NULL, 1, NULL, 0) != pdPASS) {
    calFetchBusy = false;
    calCheckAt = millis() + CAL_CHECK_RETRY_MS;
  }
}
static void serviceAck() {
  if (!ackPending || !mqtt.connected()) return;
  JsonDocument d;
  char ts[24]; fmtUtc(nowUtc(), ts, sizeof(ts));
  d["cmd"] = "set_calibration"; d["dev_id"] = cfg.devId; d["calib_id"] = ackId; d["ok"] = ackOk; d["ts"] = ts;
  if (!ackOk) d["error"] = ackErr;
  char payload[200]; size_t n = serializeJson(d, payload, sizeof(payload));
  char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/ack", cfg.devId);
  if (mqtt.publish(topic, payload, n, false, 1)) ackPending = false;
}
// One raw summary per minute on k2u/<cfg.devId>/calib (medians of the 1-s readings).
static void publishCalMinute(uint32_t t) {
  uint32_t el = (millis() - calStartMs) / 1000;
  if (cmN > 0 && calState == CAL_RUN) {
    JsonDocument d;
    char ts[24]; fmtUtc(t, ts, sizeof(ts));
    d["dev_id"] = cfg.devId; d["session"] = calSession; d["phase"] = el < CAL_WARMUP_S ? "warmup" : "measure";
    d["ts"] = ts; d["elapsed_s"] = el; d["n"] = cmN;
    d["ang_b"] = roundf(medianOf(cmB, cmN) * 1000) / 1000; d["ang_c"] = roundf(medianOf(cmC, cmN) * 1000) / 1000;
    d["ua"] = roundf(medianOf(cmUa, cmN) * 100) / 100; d["ub"] = roundf(medianOf(cmUb, cmN) * 100) / 100;
    d["uc"] = roundf(medianOf(cmUc, cmN) * 100) / 100;
    if (!isnan(boardTemp)) d["temp"] = roundf(boardTemp * 10) / 10;
    d["fw_version"] = FW_VERSION; d["calib_id"] = calIdAtStart;
    char payload[400]; size_t n = serializeJson(d, payload, sizeof(payload));
    Serial.printf("# CAL %s\n", payload);
    if (mqtt.connected() && timeValid) {
      char topic[96]; snprintf(topic, sizeof(topic), "k2u/%s/calib", cfg.devId);
      mqtt.publish(topic, payload, n, false, 1);
    }
  }
  cmN = 0;
}

// ===================================================================== OLED (J6)
// 0.96" SSD1306 turned 90 deg on the v1.2 board: portrait, 64 px wide (10 chars of 6x10).
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R1, U8X8_PIN_NONE);
static void drawScreen(float k2uNow, const char *status, float rb, float rc) {
  char l[24];
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tf);
  uint32_t el = calState == CAL_OFF ? 0 : (millis() - calStartMs) / 1000;
  if (calState == CAL_RUN) {
    oled.drawStr(0, 10, "CALIBRATE");
    if (el < CAL_WARMUP_S) {
      oled.drawStr(0, 26, "warm-up");
      uint32_t left = CAL_WARMUP_S - el; snprintf(l, sizeof(l), "%02lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
      oled.setFont(u8g2_font_10x20_tf); oled.drawStr(0, 46, l); oled.setFont(u8g2_font_6x10_tf);
    } else {
      oled.drawStr(0, 26, "measuring");
      uint32_t m = (el - CAL_WARMUP_S) / 60; if (m > 99) m = 99;
      snprintf(l, sizeof(l), "%lu/%lu", (unsigned long)m, (unsigned long)CAL_NEED_MIN);
      oled.setFont(u8g2_font_10x20_tf); oled.drawStr(0, 46, l); oled.setFont(u8g2_font_6x10_tf);
    }
    snprintf(l, sizeof(l), "B %+.2f", rb); oled.drawStr(0, 64, l);
    snprintf(l, sizeof(l), "C %+.2f", rc); oled.drawStr(0, 76, l);
    if (el > CAL_TIMEOUT_S) { oled.drawStr(0, 96, "NO RESULT"); oled.drawStr(0, 108, "check"); oled.drawStr(0, 120, "Wi-Fi"); }
    else if (!mqtt.connected()) { oled.drawStr(0, 96, "no server"); oled.drawStr(0, 108, "(waiting)"); }
    else { oled.drawStr(0, 100, "keep it"); oled.drawStr(0, 112, "plugged"); }
  } else if (calState == CAL_DONE) {
    oled.drawStr(0, 10, "CALIBRATED");
    oled.setFont(u8g2_font_5x8_tf);
    oled.drawStr(0, 24, calId);
    oled.setFont(u8g2_font_6x10_tf);
    snprintf(l, sizeof(l), "B %+.2f", calAng[1]); oled.drawStr(0, 44, l);
    snprintf(l, sizeof(l), "C %+.2f", calAng[2]); oled.drawStr(0, 56, l);
    oled.setFont(u8g2_font_10x20_tf); oled.drawStr(0, 90, "UNPLUG"); oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 108, "ready to"); oled.drawStr(0, 120, "ship");
  } else if (calState == CAL_FAILED) {
    oled.drawStr(0, 10, "CAL FAILED");
    oled.setFont(u8g2_font_5x8_tf);
    oled.drawStr(0, 26, calMsg);
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 50, "check the"); oled.drawStr(0, 62, "cable,");
    oled.drawStr(0, 74, "then"); oled.drawStr(0, 86, "re-plug");
  } else if (provActive) {
    oled.drawStr(0, 10, "WI-FI SETUP");
    oled.drawStr(0, 28, "app: ESP");
    oled.drawStr(0, 40, "BLE Provis.");
    oled.drawStr(0, 56, "scan QR on");
    oled.drawStr(0, 68, "the box");
    oled.setFont(u8g2_font_5x8_tf);
    oled.drawStr(0, 86, cfg.devId);
    snprintf(l, sizeof(l), "code %s", cfg.pop); oled.drawStr(0, 98, l);
    oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 120, provNote == 2 ? "wrong pass" : provNote == 1 ? "connecting" : provNote == 3 ? "connected" : "waiting");
  } else if (!haveCfg) {
    oled.drawStr(0, 10, "NOT SET UP");
    oled.drawStr(0, 30, "install");
    oled.drawStr(0, 42, "firmware");
    oled.drawStr(0, 54, "from the");
    oled.drawStr(0, 66, "k2u.uz");
    oled.drawStr(0, 78, "device page");
  } else {
    oled.drawStr(0, 10, "K2U node");
    oled.drawStr(0, 30, "K2U %");
    if (isnan(k2uNow)) strcpy(l, "--"); else snprintf(l, sizeof(l), "%.2f", k2uNow);
    oled.setFont(u8g2_font_10x20_tf); oled.drawStr(0, 52, l); oled.setFont(u8g2_font_6x10_tf);
    oled.drawStr(0, 66, status);
    oled.drawStr(0, 88, strcmp(calId, "uncalibrated") == 0 ? "NOT CALIB." : "calibrated");
    oled.drawStr(0, 104, mqtt.connected() ? "online" : "offline");
    if (!haveSD) oled.drawStr(0, 120, "NO SD CARD");
  }
  oled.sendBuffer();
}

// ======================================================================== setup
void setup() {
  Serial.setRxBufferSize(16384);            // USB upload of outbox files
  Serial.begin(115200);
  delay(300);
  Serial.printf("\n# K2U Gen-2 phasor node  fw %s\n", FW_VERSION);
#ifdef SIMULATE
  Serial.println(F("# *** SIMULATION BUILD: synthetic data, NOT a measurement ***"));
#endif
  pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, LOW);

  pinMode(PIN_ATM_CS, OUTPUT); digitalWrite(PIN_ATM_CS, HIGH);
  pinMode(PIN_SD_CS,  OUTPUT); digitalWrite(PIN_SD_CS,  HIGH);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);

  prefs.begin("k2u", false);
  loadConfig();
  pinMode(PIN_BOOT, INPUT_PULLUP);
  Wire.begin(21, 22);
  oled.setBusClock(400000);
  oled.begin();
  haveRTC = rtc.begin();
  timeValid = haveRTC && prefs.getBool("rtcUtc", false) && !rtc.lostPower();
  if (haveRTC && rtc.lostPower()) {
    // Compile time is Tashkent local (UTC+5): rough start, NTP corrects it.
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)) - TimeSpan(5 * 3600));
    prefs.putBool("rtcUtc", false);
  }

  eic.begin(PIN_ATM_CS, LINE_FREQ, PGA_GAIN, UGAIN, IGAIN, IGAIN, IGAIN);
  delay(500);

  haveSD = initSD();
  aggSeq = prefs.getUInt("aggSeq", 0);
  loadCalibration();
  if (haveSD) ensureDirs(SD);
  if (queueFs()) aggPending = outboxPending(*queueFs());

  Serial.printf("# outbox: %lu bytes waiting to be sent\n", (unsigned long)aggPending);
  Serial.printf("# SD %s (the only backup)  RTC %s  time %s  calib %s\n",
                haveSD ? "ok" : "ABSENT", haveRTC ? "ok" : "FAILED",
                timeValid ? "UTC ok" : "waiting for NTP", calId);

  net.setCACert(CA_ROOTS);
  net.setHandshakeTimeout(12);
  mqtt.begin(cfg.mqttHost, cfg.mqttPort, net);
  mqtt.setOptions(60, true, 8000);                 // keep-alive 60 s, clean session, 8 s timeout
  mqtt.onMessage(onMqttMessage);

  Serial.printf("# device %s  site %s  broker %s:%u  %s\n", haveCfg ? cfg.devId : "(not set up)", cfg.siteId,
                cfg.mqttHost, cfg.mqttPort, haveCfg ? "" : "-> use Install firmware on k2u.uz");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
#ifdef WIFI_SSID
  if (!hasStoredWifi()) { WiFi.persistent(true); WiFi.begin(WIFI_SSID, WIFI_PASS); }   // bench default
  else
#endif
  if (hasStoredWifi()) WiFi.begin();
  for (int i = 0; i < 40 && hasStoredWifi() && WiFi.status() != WL_CONNECTED; i++) delay(250);
  if (haveCfg && !hasStoredWifi()) startProvisioning("first start: no Wi-Fi stored");
  Serial.printf("# Wi-Fi %s\n", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "not yet");
  syncTimeFromNtp();

  uint32_t t = nowUtc();
  aggReset(t - (t % AGG_SECONDS));
  logEvent("BOOT", haveSD ? "logger started" : "started WITHOUT SD");

  esp_task_wdt_init(WDT_TIMEOUT_S, true);
  esp_task_wdt_add(NULL);
  Serial.println(F("# ts_utc,seq,ua,ub,uc,ang_a,ang_b,ang_c,freq,u1,k2u,k0u,phi2,status,time_ok"));
}

// ========================================================================= loop
static uint32_t nextLog = 0, nextFlush = 0, nextTelem = 0, nextStatus = 0;
static int lastNtpDay = -1;

void loop() {
  esp_task_wdt_reset();
  serviceSerialUpload();                  // K2U-CFG / K2U-INFO from the installer, outbox upload
  serviceProvisioning();                  // Bluetooth Wi-Fi setup (QR on the box)
  serviceNetwork();
  serviceAck();
  serviceCalCheck();                      // ask k2u.uz which calibration to run with
  if (calState == CAL_OFF) drainOutbox(150);   // backlog goes out between the 1 Hz samples

  if ((int32_t)(millis() - nextLog) < 0) { delay(5); return; }
  nextLog = millis() + LOG_PERIOD_MS;

#ifdef SIMULATE
  float ua, ub, uc, aa, ab, ac, fr;
  simulatePhasors(nowUtc(), ua, ub, uc, aa, ab, ac, fr);
#else
  float ua = eic.GetLineVoltageA(), ub = eic.GetLineVoltageB(), uc = eic.GetLineVoltageC();
  float aa = readVoltageAngle(0), ab = readVoltageAngle(1), ac = readVoltageAngle(2);
  float fr = eic.GetFrequency();
#endif

  uint32_t t = nowUtc();

  // ---- calibration cable? (one phase on L1, L2, L3: B and C near 0 deg instead of -120/+120)
  float rb = norm180(ab - aa), rc = norm180(ac - aa);
  bool presentRaw = ua > U_PRESENT && ub > U_PRESENT && uc > U_PRESENT;
  bool same = presentRaw && fabsf(rb) < SAME_PHASE_DEG && fabsf(rc) < SAME_PHASE_DEG;
  sameRun = same ? (sameRun < 60000 ? sameRun + 1 : sameRun) : 0;
  diffRun = (presentRaw && !same) ? (diffRun < 60000 ? diffRun + 1 : diffRun) : 0;
  if (calState == CAL_OFF && sameRun >= CAL_ENTER_S) startCalibration(t);
  else if (calState != CAL_OFF && diffRun >= CAL_ENTER_S) stopCalibration();

  if (calState != CAL_OFF) {
    // raw readings only: no K2U, no telemetry, no aggregates while on the cable
    if (presentRaw && cmN < 60) { cmB[cmN] = rb; cmC[cmN] = rc; cmUa[cmN] = ua; cmUb[cmN] = ub; cmUc[cmN] = uc; cmN++; }
    char ts[24]; fmtUtc(t, ts, sizeof(ts));
    char line[200];
    snprintf(line, sizeof(line), "%s,%lu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,0,nan,nan,,%s,%d",
             ts, (unsigned long)seq, ua, ub, uc, aa, ab, ac, fr, presentRaw ? "CAL" : "NO_MAINS", timeValid ? 1 : 0);
    Serial.println(line);
    if (haveSD && openRawFor(t)) { if (rawFile.println(line) > 0) rowsWritten++; }
    if ((int32_t)(millis() - calMinuteAt) >= 0) { calMinuteAt += 60000; publishCalMinute(t); }
    readBoardTemp();
    drawScreen(NAN, "", rb, rc);
    digitalWrite(PIN_LED, calState == CAL_DONE ? HIGH : (seq & 1));
    seq++;
    return;
  }

  // ---- calibrated reading: angle = raw - offset, U = raw * scale
  ab = norm180(ab - calAng[1]); ac = norm180(ac - calAng[2]); aa = norm180(aa - calAng[0]);
  ua *= calU[0]; ub *= calU[1]; uc *= calU[2];

  k2u::Unbalance u = k2u::compute(ua, aa, ub, ab, uc, ac);
  bool present = ua > U_PRESENT && ub > U_PRESENT && uc > U_PRESENT;
  const char *status = k2u::classify(u.k2u);
  char ts[24]; fmtUtc(t, ts, sizeof(ts));
  char phi[12] = "";
  if (!isnan(u.phi2)) snprintf(phi, sizeof(phi), "%.2f", norm360(u.phi2 - u.phi1));

  char line[200];
  snprintf(line, sizeof(line), "%s,%lu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.4f,%.4f,%s,%s,%d",
           ts, (unsigned long)seq, ua, ub, uc, aa, ab, ac, fr, u.u1, u.k2u, u.k0u, phi,
           present ? status : "NO_MAINS", timeValid ? 1 : 0);
  Serial.println(line);

  if (haveSD && openRawFor(t)) {
    if (rawFile.println(line) > 0) rowsWritten++;
    else { sdErrors++; snprintf(lastError, sizeof(lastError), "write failed"); }
  } else if (haveSD) haveSD = false;

  if ((int32_t)(millis() - nextFlush) >= 0) {
    nextFlush = millis() + FLUSH_PERIOD_MS;
    if (rawFile) rawFile.flush();
    if (!haveSD) { SD.end(); haveSD = initSD(); if (haveSD) logEvent("SD", "remounted"); }
  }

  // ---- 10-minute window (UTC-aligned)
  uint32_t win = t - (t % AGG_SECONDS);
  if (win != agg.winStart) { closeAggregate(); aggReset(win); }
  accumulate(ua, ub, uc, aa, ab, ac, u);
  readBoardTemp();
  if (!isnan(boardTemp)) {
    agg.tempSum += boardTemp; agg.tempN++;
    if (boardTemp > agg.tempMax) agg.tempMax = boardTemp;
  }

  // ---- live telemetry, only with mains present (no misleading 0 % values)
  if ((int32_t)(millis() - nextTelem) >= 0) {
    nextTelem = millis() + TELEM_PERIOD_MS;
    if (present) publishTelemetry(t, ua, ub, uc, aa, ab, ac, fr, u, status);
  }

  // ---- status line + daily NTP + backlog replay
  if ((int32_t)(millis() - nextStatus) >= 0) {
    nextStatus = millis() + STATUS_MS;
    Serial.printf("# STATUS wifi %s rssi %d  mqtt %s  time %s  sd %s rows %lu  agg_seq %lu  outbox %lu B  sent %lu  temp %.2f C  heap %u  last_error '%s'\n",
                  WiFi.status() == WL_CONNECTED ? "ok" : "--", WiFi.RSSI(),
                  mqtt.connected() ? "ok" : "--", timeValid ? "UTC" : "NOT SET",
                  haveSD ? "ok" : "--", (unsigned long)rowsWritten, (unsigned long)aggSeq,
                  (unsigned long)aggPending, (unsigned long)sentTotal, (double)boardTemp, ESP.getFreeHeap(), lastError);
    if (queueFs()) aggPending = outboxPending(*queueFs());
    DateTime d(t);
    if (d.day() != lastNtpDay) { lastNtpDay = d.day(); syncTimeFromNtp(); }
  }

  drawScreen(present ? u.k2u : NAN, present ? status : "NO MAINS", 0, 0);

  // blue LED: on = MQTT connected, blinking = measuring without the platform
  digitalWrite(PIN_LED, mqtt.connected() ? HIGH : (seq & 1));
  seq++;
}
