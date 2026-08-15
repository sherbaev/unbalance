// =============================================================================
//  K2U NODE — 30-DAY UNATTENDED LOGGER
//
//  Reads three phase voltages, their PHASE ANGLES and three currents from an
//  ATM90E32/E36, computes true symmetrical components, and writes the result to
//  an SD card once a second for a month without being touched.
//
//  DESIGN PRIORITY: THE SD CARD IS THE RECORD. Wi-Fi and MQTT are for knowing
//  the box is still alive. If the network disappears for three weeks you lose
//  nothing. This is the opposite of the usual IoT arrangement and it is the
//  right way round for a dataset you only get one chance to collect.
//
//  FILES WRITTEN
//    /k2u/YYYYMMDD.csv   1 Hz raw — a new file each day, so corruption costs
//                        one day rather than the month
//    /k2u/agg.csv        10-minute aggregates, RTC-aligned to :00 :10 :20 ...
//    /k2u/events.csv     threshold crossings, power events, faults
//
//  THE REGISTER THAT MATTERS
//    UangleA/B/C (0xFD/0xFE/0xFF) = VOLTAGE phasor angle  <- what K2U needs
//    PAngleA/B/C (0xF9/0xFA/0xFB) = voltage-to-current angle (power factor)
//  The CircuitSetup library's GetPhaseA() and ESPHome's `phase_angle` both read
//  PAngle. Build K2U on those and you get a confidently wrong answer. This file
//  reads 0xFD-0xFF directly — see atmReadReg().
//
//  WIRING (DitroniX IPEM, but any ATM90E32 board on VSPI works)
//    ATM90E32   CS=GPIO5   SCK=GPIO18  MISO=GPIO19  MOSI=GPIO23
//    SD card    CS=GPIO17  (shares the SPI bus — see the note in initSD)
//    I2C        SDA=GPIO21 SCL=GPIO22  (DS3231 @0x68, OLED @0x3C, EEPROM @0x50)
//    1-Wire     GPIO16     (DS18B20 probes, optional)
//    Do NOT use GPIO4 on the IPEM — it is the green LED.
// =============================================================================

#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <RTClib.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <esp_task_wdt.h>
#include <time.h>
#include <math.h>

#include "config.h"
#include "k2u.h"
#include <ATM90E32.h>

// ------------------------------------------------------------------- constants
static const int PIN_ATM_CS = 5;
static const int PIN_SD_CS  = 17;
static const int PIN_SCK    = 18;
static const int PIN_MISO   = 19;
static const int PIN_MOSI   = 23;

static const uint32_t LOG_PERIOD_MS   = 1000;    // one sample per second
static const uint32_t FLUSH_PERIOD_MS = 10000;   // fsync every 10 s
static const uint32_t HEARTBEAT_MS    = 60000;   // MQTT status once a minute
static const uint32_t WDT_TIMEOUT_S   = 30;
static const uint16_t AGG_SECONDS     = 600;     // 10-minute aggregation window

static const unsigned short LINE_FREQ = 4485;    // 4485 = 50 Hz
static const unsigned short PGA_GAIN  = 21;      // 21 = 1x
static const unsigned short UGAIN     = 36650;   // set during bench calibration
static const unsigned short IGAIN     = 25498;

// Per-channel voltage-angle offsets, degrees. Obtained ONCE on the bench by
// feeding all three inputs from the same source and recording what the chip
// reports. Removes fixed differences between the three transformers and the
// board's input stages. See DEPLOYMENT.md.
static const float ANGLE_OFFSET[3] = {0.0f, 0.0f, 0.0f};

// ---------------------------------------------------- flash fallback (no SD card)
// Makes the SD card OPTIONAL. Every 10-minute aggregate is appended to internal
// flash as well, and replayed to MQTT when the network comes back. With the
// default 4 MB partition table that is ~1.5 MB of LittleFS, about 12,500
// aggregate rows, or roughly 87 days — comfortably longer than the run.
//
// So: with Wi-Fi up you get the full 1 Hz stream on your server. With Wi-Fi down
// for a week you still lose nothing at 10-minute resolution, which is the
// resolution GOST 32144-2013 is actually defined on. Fit the SD card as well and
// you also keep the 1 Hz data through an outage.
static const char *AGG_FLASH_PATH = "/agg.csv";
static const size_t AGG_FLASH_MAX = 1400000;   // stop before the filesystem fills
Preferences prefs;
static bool     haveFS      = false;
static uint32_t aggSentAt   = 0;               // byte offset already published
static uint32_t aggPending  = 0;

// ------------------------------------------------------------------- peripherals
ATM90E32 eic{};
RTC_DS3231 rtc;
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
WiFiClient netClient;
PubSubClient mqtt(netClient);

// ------------------------------------------------------------------------ state
static bool     haveSD    = false;
static bool     haveRTC   = false;
static bool     haveOLED  = false;
static File     rawFile;
static char     rawDate[11] = "";        // YYYY-MM-DD of the open raw file
static uint32_t rowsWritten = 0;
static uint32_t sdErrors    = 0;
static uint32_t seq         = 0;
static uint32_t bootEpoch   = 0;
static char     lastError[48] = "none";

// 10-minute aggregate accumulator
struct Agg {
  uint16_t n;
  double   ua, ub, uc, ia, ib, ic, k2u, k0u, p_total;
  float    k2uMax, k2uMin;
  uint16_t windowStart;                  // minutes-of-day the window began
  float    k2uBuf[AGG_SECONDS];          // for the 95th percentile
} agg;

static void aggReset(uint16_t startMin) {
  memset(&agg, 0, sizeof(agg));
  agg.k2uMin = 1e9f;
  agg.k2uMax = -1e9f;
  agg.windowStart = startMin;
}

// ============================================================ ATM90E32 raw read
// The library keeps CommEnergyIC() private and offers no Uangle getter, so this
// one transaction is ours. Datasheet sequence: CS low, 16-bit address MSB first
// with bit 15 set for a read, settle, then 16 bits of data.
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

static float readVoltageAngle(uint8_t phase) {          // 0 = A, 1 = B, 2 = C
  float deg = (int16_t)atmReadReg(0xFD + phase) / 10.0f;
  deg -= ANGLE_OFFSET[phase];
  while (deg > 180.0f)   deg -= 360.0f;
  while (deg <= -180.0f) deg += 360.0f;
  return deg;
}

// ==================================================================== SD storage
static void logEvent(const char *kind, const char *detail);

static bool initSD() {
  // The SD card shares the SPI bus with the metering IC. That is fine because
  // every access on both sides is wrapped in beginTransaction/endTransaction,
  // but it IS the most likely thing to misbehave — if register reads start
  // returning rubbish after an SD write, this is the first suspect. Dropping
  // the SD clock below is the usual fix.
  if (!SD.begin(PIN_SD_CS, SPI, 16000000)) {
    snprintf(lastError, sizeof(lastError), "SD mount failed");
    return false;
  }
  if (!SD.exists("/k2u")) SD.mkdir("/k2u");
  return true;
}

// One file per day. Corruption then costs a day, not the month.
static bool openRawFor(const DateTime &now) {
  char date[11];
  snprintf(date, sizeof(date), "%04d-%02d-%02d", now.year(), now.month(), now.day());
  if (strcmp(date, rawDate) == 0 && rawFile) return true;

  if (rawFile) { rawFile.flush(); rawFile.close(); }

  char path[32];
  snprintf(path, sizeof(path), "/k2u/%s.csv", date);
  bool isNew = !SD.exists(path);
  rawFile = SD.open(path, FILE_APPEND);
  if (!rawFile) {
    sdErrors++;
    snprintf(lastError, sizeof(lastError), "open %s failed", path);
    return false;
  }
  if (isNew) {
    rawFile.println(F("ts,seq,ua,ub,uc,ang_a,ang_b,ang_c,ia,ib,ic,freq,"
                      "pa,pb,pc,u1,k2u,k0u,phi2,status"));
    rawFile.flush();
  }
  strncpy(rawDate, date, sizeof(rawDate));
  logEvent("FILE", path);
  return true;
}

static void appendCsv(File &f, const char *path, const char *header, const char *line) {
  bool isNew = !SD.exists(path);
  File h = SD.open(path, FILE_APPEND);
  if (!h) { sdErrors++; return; }
  if (isNew) h.println(header);
  h.println(line);
  h.flush();
  h.close();
  (void)f;
}

static void logEvent(const char *kind, const char *detail) {
  if (!haveSD) return;
  DateTime now = haveRTC ? rtc.now() : DateTime((uint32_t)time(nullptr));
  char line[160];
  snprintf(line, sizeof(line), "%04d-%02d-%02dT%02d:%02d:%02d,%s,%s",
           now.year(), now.month(), now.day(), now.hour(), now.minute(), now.second(),
           kind, detail);
  File dummy;
  appendCsv(dummy, "/k2u/events.csv", "ts,kind,detail", line);
}

// ======================================================== flash aggregate buffer
static void aggFlashAppend(const char *line) {
  if (!haveFS) return;
  File f = LittleFS.open(AGG_FLASH_PATH, FILE_APPEND);
  if (!f) return;
  if (f.size() > AGG_FLASH_MAX) {              // full: keep the oldest, stop writing
    snprintf(lastError, sizeof(lastError), "flash buffer full");
    f.close();
    return;
  }
  f.println(line);
  f.close();
}

// Replay anything the broker has not seen. Called whenever MQTT is up; sends a
// bounded number per call so the 1 Hz measurement loop is never starved.
static void aggFlashReplay(uint8_t maxLines) {
  if (!haveFS || !mqtt.connected()) return;
  File f = LittleFS.open(AGG_FLASH_PATH, FILE_READ);
  if (!f) return;
  if (aggSentAt >= f.size()) { aggPending = 0; f.close(); return; }
  f.seek(aggSentAt);

  char topic[128];
  snprintf(topic, sizeof(topic), "site/%s/dev/%s/aggregate", SITE_ID, DEV_ID);

  uint8_t sent = 0;
  while (sent < maxLines && f.available()) {
    String line = f.readStringUntil('\n');     // bounded: one CSV row
    line.trim();
    if (line.length() == 0) continue;
    if (!mqtt.publish(topic, line.c_str(), true)) break;   // retained
    aggSentAt = f.position();
    sent++;
  }
  aggPending = (f.size() > aggSentAt) ? (f.size() - aggSentAt) : 0;
  f.close();
  if (sent) prefs.putUInt("aggSent", aggSentAt);
}

// ==================================================================== networking
static uint32_t wifiRetryAt = 0;
static uint8_t  wifiBackoff = 0;

// Never blocks. A month of logging must not stall because an access point
// rebooted.
static void serviceNetwork() {
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() >= wifiRetryAt) {
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS);
      wifiBackoff = wifiBackoff < 6 ? wifiBackoff + 1 : 6;   // 2,4,8...64 s
      wifiRetryAt = millis() + (1000UL << wifiBackoff);
    }
    return;
  }
  wifiBackoff = 0;
  if (!mqtt.connected()) {
    mqtt.setServer(MQTT_HOST, MQTT_PORT);
    mqtt.connect(DEV_ID, MQTT_USER, MQTT_PASS);
  } else {
    mqtt.loop();
  }
}

static void syncTimeFromNtp() {
  if (WiFi.status() != WL_CONNECTED) return;
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  time_t t = 0;
  for (int i = 0; i < 20 && t < 1700000000; i++) { delay(100); t = time(nullptr); }
  if (t > 1700000000 && haveRTC) {
    rtc.adjust(DateTime((uint32_t)t));
    logEvent("TIME", "RTC set from NTP");
  }
}

// ========================================================================= OLED
static void drawStatus(float ua, float ub, float uc, const k2u::Unbalance &u,
                       const char *status) {
  if (!haveOLED) return;
  uint32_t up = haveRTC ? (rtc.now().unixtime() - bootEpoch) : millis() / 1000;
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);

  oled.setCursor(0, 0);
  oled.printf("K2U %6.3f %% %s", u.k2u, status);
  oled.setCursor(0, 12);
  oled.printf("A%5.1f B%5.1f C%5.1f", ua, ub, uc);
  oled.setCursor(0, 24);
  if (isnan(u.phi2)) oled.print("phi2   n/a (balanced)");
  else               oled.printf("phi2 %7.1f deg", u.phi2);
  oled.setCursor(0, 36);
  if (haveSD) oled.printf("SD OK %lu rows", (unsigned long)rowsWritten);
  else        oled.printf("MQTT only  q%lu", (unsigned long)aggPending);
  oled.setCursor(0, 48);
  oled.printf("up %lud%02luh  wifi %s", up / 86400UL, (up % 86400UL) / 3600UL,
              WiFi.status() == WL_CONNECTED ? "OK" : "--");
  oled.display();
}

// ======================================================================== setup
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println(F("\n# K2U 30-day logger"));

  pinMode(PIN_ATM_CS, OUTPUT); digitalWrite(PIN_ATM_CS, HIGH);
  pinMode(PIN_SD_CS,  OUTPUT); digitalWrite(PIN_SD_CS,  HIGH);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);

  Wire.begin(21, 22);
  haveRTC = rtc.begin();
  if (haveRTC && rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));   // rough; NTP fixes it
  }
  haveOLED = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (haveOLED) { oled.clearDisplay(); oled.display(); }

  eic.begin(PIN_ATM_CS, LINE_FREQ, PGA_GAIN, UGAIN, IGAIN, IGAIN, IGAIN);
  delay(500);

  haveSD = initSD();

  // Flash fallback. Works with no SD card fitted at all.
  haveFS = LittleFS.begin(true);
  prefs.begin("k2u", false);
  aggSentAt = prefs.getUInt("aggSent", 0);
  if (haveFS) {
    File f = LittleFS.open(AGG_FLASH_PATH, FILE_READ);
    if (f) {
      if (aggSentAt > f.size()) aggSentAt = 0;   // filesystem was wiped
      aggPending = f.size() > aggSentAt ? f.size() - aggSentAt : 0;
      f.close();
    }
  }

  Serial.printf("# SD %s  flash %s  RTC %s  OLED %s\n",
                haveSD ? "ok" : "ABSENT", haveFS ? "ok" : "FAILED",
                haveRTC ? "ok" : "FAILED", haveOLED ? "ok" : "absent");
  if (!haveSD)
    Serial.println(F("# no SD card: 1 Hz data goes to MQTT only, 10-min "
                     "aggregates are buffered in flash and replayed"));

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  serviceNetwork();
  syncTimeFromNtp();

  bootEpoch = haveRTC ? rtc.now().unixtime() : 0;
  logEvent("BOOT", haveSD ? "logger started" : "started WITHOUT SD");

  DateTime now = haveRTC ? rtc.now() : DateTime((uint32_t)0);
  aggReset(now.hour() * 60 + (now.minute() / 10) * 10);

  // If anything hangs for 30 s the watchdog reboots us and logging resumes.
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
  esp_task_wdt_add(NULL);

  Serial.println(F("# ts,seq,ua,ub,uc,ang_a,ang_b,ang_c,ia,ib,ic,freq,pa,pb,pc,u1,k2u,k0u,phi2,status"));
}

// ========================================================================= loop
static uint32_t nextLog = 0, nextFlush = 0, nextBeat = 0;
static uint8_t  lastNtpDay = 255;

void loop() {
  esp_task_wdt_reset();
  serviceNetwork();

  if ((int32_t)(millis() - nextLog) < 0) { delay(5); return; }
  nextLog = millis() + LOG_PERIOD_MS;

  // ---- acquire. All six channels were sampled by the chip simultaneously.
  float ua = eic.GetLineVoltageA();
  float ub = eic.GetLineVoltageB();
  float uc = eic.GetLineVoltageC();
  float aa = readVoltageAngle(0);
  float ab = readVoltageAngle(1);
  float ac = readVoltageAngle(2);
  float ia = eic.GetLineCurrentA();
  float ib = eic.GetLineCurrentB();
  float ic = eic.GetLineCurrentC();
  float pa = eic.GetActivePowerA();
  float pb = eic.GetActivePowerB();
  float pc = eic.GetActivePowerC();
  float fr = eic.GetFrequency();

  k2u::Unbalance u = k2u::compute(ua, aa, ub, ab, uc, ac);
  const char *status = k2u::classify(u.k2u);

  DateTime now = haveRTC ? rtc.now() : DateTime((uint32_t)time(nullptr));
  char ts[24];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02dT%02d:%02d:%02d",
           now.year(), now.month(), now.day(), now.hour(), now.minute(), now.second());

  char phi[12];
  if (isnan(u.phi2)) strcpy(phi, "");      // empty cell = undefined, not zero
  else snprintf(phi, sizeof(phi), "%.2f", u.phi2);

  char line[224];
  snprintf(line, sizeof(line),
           "%s,%lu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%.2f,"
           "%.1f,%.1f,%.1f,%.2f,%.4f,%.4f,%s,%s",
           ts, (unsigned long)seq, ua, ub, uc, aa, ab, ac, ia, ib, ic, fr,
           pa, pb, pc, u.u1, u.k2u, u.k0u, phi, status);

  Serial.println(line);

  // ---- the record
  if (haveSD && openRawFor(now)) {
    if (rawFile.println(line) > 0) rowsWritten++;
    else { sdErrors++; snprintf(lastError, sizeof(lastError), "write failed"); }
  } else if (haveSD) {
    haveSD = false;                        // openRawFor already logged why
  }

  if ((int32_t)(millis() - nextFlush) >= 0) {
    nextFlush = millis() + FLUSH_PERIOD_MS;
    if (rawFile) rawFile.flush();          // bounded loss: at most 10 s
    if (!haveSD) {                         // periodic remount attempt
      SD.end();
      haveSD = initSD();
      if (haveSD) logEvent("SD", "remounted");
    }
  }

  // ---- 10-minute aggregate, RTC-aligned so devices are comparable
  uint16_t winNow = now.hour() * 60 + (now.minute() / 10) * 10;
  if (winNow != agg.windowStart && agg.n > 0) {
    float *b = agg.k2uBuf;
    uint16_t n = agg.n;
    for (uint16_t i = 1; i < n; i++) {     // insertion sort for the percentile
      float key = b[i]; int16_t j = i - 1;
      while (j >= 0 && b[j] > key) { b[j + 1] = b[j]; j--; }
      b[j + 1] = key;
    }
    float p95 = b[(uint16_t)(0.95f * (n - 1))];
    char al[224];
    snprintf(al, sizeof(al),
             "%s,%u,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f,%.1f",
             ts, n, agg.ua / n, agg.ub / n, agg.uc / n,
             agg.ia / n, agg.ib / n, agg.ic / n, agg.p_total / n,
             agg.k2u / n, agg.k2uMin, agg.k2uMax, p95, agg.k0u / n);
    File dummy;
    appendCsv(dummy, "/k2u/agg.csv",
              "window_end,n,ua,ub,uc,ia,ib,ic,p_total,k2u_mean,k2u_min,k2u_max,k2u_p95,k0u_mean",
              al);
    aggFlashAppend(al);          // the copy that survives a card-less build
    aggFlashReplay(4);
    aggReset(winNow);
  }
  if (agg.n < AGG_SECONDS) {
    agg.k2uBuf[agg.n] = u.k2u;
    agg.ua += ua; agg.ub += ub; agg.uc += uc;
    agg.ia += ia; agg.ib += ib; agg.ic += ic;
    agg.k2u += u.k2u; agg.k0u += u.k0u;
    agg.p_total += (pa + pb + pc);
    if (u.k2u > agg.k2uMax) agg.k2uMax = u.k2u;
    if (u.k2u < agg.k2uMin) agg.k2uMin = u.k2u;
    agg.n++;
  }

  // ---- threshold events, so you can find the interesting minutes later
  static const char *prevStatus = "NORMAL";
  if (strcmp(status, prevStatus) != 0) {
    char d[64];
    snprintf(d, sizeof(d), "%s->%s k2u=%.3f", prevStatus, status, u.k2u);
    logEvent("THRESHOLD", d);
    prevStatus = status;
  }

  // ---- live telemetry (best effort — losing this loses nothing)
  if (mqtt.connected()) {
    JsonDocument doc;
    doc["ts"] = ts; doc["site_id"] = SITE_ID; doc["dev_id"] = DEV_ID; doc["seq"] = seq;
    doc["u_a"] = ua; doc["u_b"] = ub; doc["u_c"] = uc;
    doc["ang_a"] = aa; doc["ang_b"] = ab; doc["ang_c"] = ac;
    doc["i_a"] = ia; doc["i_b"] = ib; doc["i_c"] = ic;
    doc["p_total"] = pa + pb + pc; doc["freq"] = fr;
    doc["k2u"] = u.k2u; doc["k0u"] = u.k0u;
    if (isnan(u.phi2)) doc["phi2"] = nullptr; else doc["phi2"] = u.phi2;
    doc["status"] = status;
    char payload[512];
    size_t n = serializeJson(doc, payload);
    char topic[128];
    snprintf(topic, sizeof(topic), "site/%s/dev/%s/telemetry", SITE_ID, DEV_ID);
    mqtt.publish(topic, (const uint8_t *)payload, n, false);
  }

  // ---- heartbeat: the message that tells you the box is still alive
  if ((int32_t)(millis() - nextBeat) >= 0) {
    nextBeat = millis() + HEARTBEAT_MS;
    if (mqtt.connected()) {
      uint32_t up = haveRTC ? (now.unixtime() - bootEpoch) : millis() / 1000;
      JsonDocument hb;
      hb["dev_id"] = DEV_ID;
      hb["uptime_s"] = up;
      hb["rows"] = rowsWritten;
      hb["sd_ok"] = haveSD;
      hb["sd_errors"] = sdErrors;
      hb["agg_unsent_bytes"] = aggPending;   // >0 means the broker missed some
      hb["rssi"] = WiFi.RSSI();
      hb["heap"] = ESP.getFreeHeap();
      hb["file"] = rawDate;
      hb["last_error"] = lastError;
      char p2[384]; size_t n2 = serializeJson(hb, p2);
      char t2[128];
      snprintf(t2, sizeof(t2), "site/%s/dev/%s/status", SITE_ID, DEV_ID);
      mqtt.publish(t2, (const uint8_t *)p2, n2, true);   // retained
      aggFlashReplay(8);        // catch up on anything missed while offline
    }
    if (now.day() != lastNtpDay) { lastNtpDay = now.day(); syncTimeFromNtp(); }
  }

  drawStatus(ua, ub, uc, u, status);
  seq++;
}
