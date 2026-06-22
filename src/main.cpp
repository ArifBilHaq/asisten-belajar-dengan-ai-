/**
 * ============================================================================
 *  SMART STUDY DESK ASSISTANT  -  Firmware ESP32-S3
 * ============================================================================
 *  Komponen:
 *    - RTC DS3231 (I2C SDA=1/SCL=2)
 *    - Ultrasonik HC-SR04 (Trig=35/Echo=36) → deteksi kehadiran = TRIGGER AI
 *    - Rotary encoder KY-040 (CLK=38/DT=39/SW=40) → pilih mode + konfirmasi
 *    - 7-segment 5161BS common anode (8 segmen + 4 COM, multiplexing manual)
 *    - LDR (GPIO47, analog)
 *
 *  Alur:
 *    1. Sensor dibaca tiap 2 detik (cahaya LDR, jarak ultrasonik, waktu RTC).
 *    2. Ultrasonik mendeteksi kehadiran → mulai/akhiri sesi belajar.
 *    3. Akhir sesi → record ke /sessions.json, flag "trigger AI" diset.
 *    4. Rotary memilih mode 1-4, tekan SW (atau diam 1.5 dtk) → trigger AI.
 *    5. Bridge Python polling /api/trigger → panggil Claude → POST insight.
 *    6. Dashboard menampilkan insight + chart. 7-segment berkedip (pengingat).
 *
 *  TRIGGER AI = peristiwa hardware (bukan ketik).
 * ============================================================================
 */

#include <Arduino.h>
#include <Wire.h>
#include <RTClib.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include "config.h"

// ================================================================ objek global
RTC_DS3231     rtc;
AsyncWebServer server(80);
bool hasRTC = false;

// ============================================================ 7-SEGMENT DRIVER
// Font: bit 0=A, 1=B, 2=C, 3=D, 4=E, 5=F, 6=G, 7=DP
// Bit=1 artinya segmen NYALA (kode tulis LOW ke pin karena common anode)
static const uint8_t FONT[10] = {
  0x3F, // 0: A B C D E F
  0x06, // 1: B C
  0x5B, // 2: A B D E G
  0x4F, // 3: A B C D G
  0x66, // 4: B C F G
  0x6D, // 5: A C D F G
  0x7D, // 6: A C D E F G
  0x07, // 7: A B C
  0x7F, // 8: semua
  0x6F, // 9: A B C D F G
};
static const uint8_t FONT_DASH = 0x40;   // hanya segmen G (karakter "-")
static const uint8_t FONT_BLANK = 0x00;

static const int segPins[8] = {SEG_A, SEG_B, SEG_C, SEG_D, SEG_E, SEG_F, SEG_G, SEG_DP};
static const int comPins[4] = {COM_1, COM_2, COM_3, COM_4};

volatile uint8_t segBuf[4] = {0, 0, 0, 0};  // isi display saat ini
uint8_t muxIdx = 0;
unsigned long lastMuxUs = 0;

// Tulis satu digit ke hardware (dipanggil dari loop, cepat)
void muxDisplay() {
  // matikan digit sebelumnya
  digitalWrite(comPins[muxIdx], LOW);

  // pindah ke digit berikutnya
  muxIdx = (muxIdx + 1) & 3;

  // set pin segmen (common anode: LOW = nyala, HIGH = mati)
  uint8_t pat = segBuf[muxIdx];
  for (int i = 0; i < 8; i++) {
    digitalWrite(segPins[i], (pat & (1 << i)) ? LOW : HIGH);
  }

  // nyalakan digit ini
  digitalWrite(comPins[muxIdx], HIGH);
}

// Helper: isi segBuf untuk tampilan waktu HH:MM (colon via DP digit ke-2)
void dispTime(int hh, int mm, bool colon) {
  segBuf[0] = FONT[(hh / 10) % 10];
  segBuf[1] = FONT[hh % 10] | (colon ? 0x80 : 0x00);  // DP = titik dua
  segBuf[2] = FONT[(mm / 10) % 10];
  segBuf[3] = FONT[mm % 10];
}

// Helper: isi segBuf untuk timer sesi MM:SS
void dispTimer(int mm, int ss) {
  segBuf[0] = FONT[(mm / 10) % 10];
  segBuf[1] = FONT[mm % 10] | 0x80;                    // DP selalu nyala
  segBuf[2] = FONT[(ss / 10) % 10];
  segBuf[3] = FONT[ss % 10];
}

// Helper: tampilkan angka mode di digit kanan ("   N")
void dispMenu(int n) {
  segBuf[0] = FONT_BLANK;
  segBuf[1] = FONT_BLANK;
  segBuf[2] = FONT_BLANK;
  segBuf[3] = FONT[n % 10];
}

// Helper: tampilkan "----" (pengingat / indikator)
void dispDash() {
  segBuf[0] = segBuf[1] = segBuf[2] = segBuf[3] = FONT_DASH;
}

// Helper: display kosong (mati total)
void dispOff() {
  segBuf[0] = segBuf[1] = segBuf[2] = segBuf[3] = FONT_BLANK;
}

// ================================================================ state sensor
int  curLight = 0;
long curDist  = -1;
char nowStr[24] = "-";

// ================================================================= state sesi
bool          present = false;
bool          lastCandidate = false;
unsigned long candidateSince = 0;
bool          sessionActive = false;
uint32_t      sessionStartEpoch = 0;
char          sessionStartStr[24] = "-";
long          lSum = 0;
uint32_t      sampleN = 0;
unsigned long focusStart = 0;
uint32_t      sessionId = 0;
int           sessionsToday = 0;
int           lastDay = -1;

// ============================================================= trigger ke AI
volatile bool triggerPending = false;
String        triggerMode = "";
uint32_t      triggerTs = 0;

// ============================================================ blink (pengingat)
bool          blinking = false;
unsigned long blinkEnd = 0;

// ============================================================== state rotary
volatile long          encoderPos = 0;
volatile int           lastClk = HIGH;
volatile unsigned long lastEncUs = 0;
long          shownPos = 0;
bool          menuMode = false;
unsigned long lastEncMove = 0;
int           menuSelection = 1;

// state SW (debounce)
bool          lastSW = HIGH;
unsigned long lastSWms = 0;

// ================================================================ timing lain
unsigned long lastSensor = 0;
unsigned long lastDisp = 0;
unsigned long lastColon = 0;
bool          colonOn = true;

// ================================================================ buffer POST
String g_body;

// ======================================================= ROTARY ISR (rotasi)
void IRAM_ATTR encISR() {
  unsigned long us = micros();
  if (us - lastEncUs < 1000) return;       // debounce 1 ms
  int clk = digitalRead(PIN_ENC_CLK);
  int dt  = digitalRead(PIN_ENC_DT);
  if (clk != lastClk) {
    if (dt != clk) encoderPos++; else encoderPos--;
    lastClk = clk;
    lastEncUs = us;
  }
}

// =============================================================== SENSOR
long readUltrasonic() {
  digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(2);
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  // timeout 6ms → maks ±100 cm (cukup untuk PRESENCE_CM = 70)
  long dur = pulseIn(PIN_ECHO, HIGH, 6000);
  if (dur == 0) return -1;
  return dur / 58;
}

void checkDay(const DateTime &n) {
  if (n.day() != lastDay) { lastDay = n.day(); sessionsToday = 0; }
}

void readSensors() {
  curLight = analogRead(PIN_LDR);
  curDist  = readUltrasonic();
  if (hasRTC) {
    DateTime n = rtc.now();
    sprintf(nowStr, "%04d-%02d-%02d %02d:%02d:%02d",
            n.year(), n.month(), n.day(), n.hour(), n.minute(), n.second());
    checkDay(n);
  }
}

// ============================================================== BLINK (pengingat)
void startBlink() {
  blinking = true;
  blinkEnd = millis() + BLINK_DURATION_MS;
}

// ============================================================== TRIGGER
void setTrigger(const String &m) {
  triggerMode = m;
  triggerTs   = hasRTC ? rtc.now().unixtime() : (millis() / 1000);
  triggerPending = true;
}

// ======================================================= PENYIMPANAN SESI
void logSession(const char *sStart, const char *sEnd, uint32_t durSec,
                int avgLight) {
  JsonDocument doc;
  File f = LittleFS.open("/sessions.json", "r");
  if (f) {
    if (deserializeJson(doc, f)) doc.clear();
    f.close();
  }
  JsonArray arr = doc["sessions"].is<JsonArray>()
                    ? doc["sessions"].as<JsonArray>()
                    : doc["sessions"].to<JsonArray>();
  while (arr.size() >= MAX_SESSIONS) arr.remove(0);

  JsonObject o = arr.add<JsonObject>();
  o["id"]           = ++sessionId;
  o["start"]        = sStart;
  o["end"]          = sEnd;
  o["duration_min"] = round((durSec / 60.0) * 10) / 10.0;
  o["avg_light"]    = avgLight;

  File w = LittleFS.open("/sessions.json", "w");
  if (w) { serializeJson(doc, w); w.close(); }
}

// ======================================================== LOGIKA SESI
void startSession() {
  if (!hasRTC) return;
  sessionActive     = true;
  sessionStartEpoch = rtc.now().unixtime();
  strncpy(sessionStartStr, nowStr, sizeof(sessionStartStr));
  lSum = 0; sampleN = 0;
  focusStart = millis();
  Serial.println(F("[SESI] mulai"));
}

void endSession() {
  if (!sessionActive) return;
  sessionActive = false;

  uint32_t endE = hasRTC ? rtc.now().unixtime() : 0;
  uint32_t dur  = (endE > sessionStartEpoch) ? (endE - sessionStartEpoch) : 0;

  if (dur >= MIN_SESSION_SEC && sampleN > 0) {
    char endStr[24]; strncpy(endStr, nowStr, sizeof(endStr));
    logSession(sessionStartStr, endStr, dur, (int)(lSum / sampleN));
    sessionsToday++;
    setTrigger("session_summary");
    startBlink();
    Serial.printf("[SESI] selesai %us -> TRIGGER AI\n", dur);
  } else {
    Serial.println(F("[SESI] terlalu singkat, diabaikan"));
  }
}

void handlePresence() {
  bool cand = (curDist > 0 && curDist < PRESENCE_CM);
  if (cand != lastCandidate) { lastCandidate = cand; candidateSince = millis(); }
  if (cand != present && (millis() - candidateSince >= PRESENCE_DEBOUNCE_MS)) {
    present = cand;
    if (present) startSession(); else endSession();
  }
}

void accumulate() {
  lSum += curLight; sampleN++;
  // pengingat istirahat tiap BREAK_REMINDER_MIN
  if (millis() - focusStart >= (unsigned long)BREAK_REMINDER_MIN * 60000UL) {
    startBlink();
    focusStart = millis();
    Serial.println(F("[REMINDER] waktunya istirahat — 7-segment berkedip"));
  }
}

// ========================================================= ROTARY + SW
void handleRotary() {
  // --- rotasi ---
  long pos = encoderPos;
  if (pos != shownPos) {
    shownPos = pos;
    menuMode = true;
    lastEncMove = millis();
    menuSelection = (int)(((pos % MENU_COUNT) + MENU_COUNT) % MENU_COUNT) + 1;
  }

  // --- konfirmasi: tekan SW ATAU diam 1.5 dtk ---
  if (menuMode) {
    // cek tombol SW (debounce)
    bool sw = digitalRead(PIN_ENC_SW);
    if (sw == LOW && lastSW == HIGH && (millis() - lastSWms > 200)) {
      lastSWms = millis();
      menuMode = false;
      setTrigger("mode_" + String(menuSelection));
      startBlink();
      Serial.printf("[ROTARY] SW ditekan → mode %d → TRIGGER AI\n", menuSelection);
    }
    lastSW = sw;

    // dwell timeout (cadangan tanpa menekan)
    if (menuMode && (millis() - lastEncMove >= ENC_DWELL_MS)) {
      menuMode = false;
      setTrigger("mode_" + String(menuSelection));
      startBlink();
      Serial.printf("[ROTARY] dwell → mode %d → TRIGGER AI\n", menuSelection);
    }
  }
}

// =========================================================== DISPLAY UPDATE
void updateDisplay() {
  if (millis() - lastColon > 500) { colonOn = !colonOn; lastColon = millis(); }

  // blink aktif → display kedip antara konten dan blank
  if (blinking) {
    if (millis() > blinkEnd) { blinking = false; }
    else if ((millis() / BLINK_PERIOD_MS) % 2 == 0) { dispDash(); return; }
    else { dispOff(); return; }
  }

  if (menuMode) {
    dispMenu(menuSelection);
  } else if (sessionActive && hasRTC) {
    uint32_t el = rtc.now().unixtime() - sessionStartEpoch;
    int mm = (el / 60) % 100, ss = el % 60;
    dispTimer(mm, ss);
  } else if (hasRTC) {
    DateTime n = rtc.now();
    dispTime(n.hour(), n.minute(), colonOn);
  } else {
    dispDash();
  }
}

// ============================================================== WEB SERVER
void setupWeb() {

  // status live
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *r) {
    JsonDocument d;
    d["time"]           = nowStr;
    d["light"]          = curLight;
    d["distance"]       = curDist;
    d["present"]        = present;
    d["session_active"] = sessionActive;
    uint32_t el = (sessionActive && hasRTC)
                    ? (rtc.now().unixtime() - sessionStartEpoch) : 0;
    d["elapsed_sec"]    = el;
    d["sessions_today"] = sessionsToday;
    String out; serializeJson(d, out);
    r->send(200, "application/json", out);
  });

  // record sesi
  server.on("/api/records", HTTP_GET, [](AsyncWebServerRequest *r) {
    if (LittleFS.exists("/sessions.json"))
      r->send(LittleFS, "/sessions.json", "application/json");
    else
      r->send(200, "application/json", "{\"sessions\":[]}");
  });

  // trigger (di-poll bridge)
  server.on("/api/trigger", HTTP_GET, [](AsyncWebServerRequest *r) {
    JsonDocument d;
    d["pending"] = triggerPending;
    d["mode"]    = triggerMode;
    d["ts"]      = triggerTs;
    String out; serializeJson(d, out);
    r->send(200, "application/json", out);
  });

  // GET insight
  server.on("/api/insight", HTTP_GET, [](AsyncWebServerRequest *r) {
    if (LittleFS.exists("/insight.json"))
      r->send(LittleFS, "/insight.json", "application/json");
    else
      r->send(200, "application/json",
              "{\"text\":\"Belum ada insight. Duduk lalu pergi dari meja, "
              "atau putar rotary untuk memicu AI.\",\"reminder\":\"\"}");
  });

  // POST insight (ditulis oleh bridge)
  server.on("/api/insight", HTTP_POST,
    [](AsyncWebServerRequest *r) {
      File w = LittleFS.open("/insight.json", "w");
      bool ok = false;
      if (w) { w.print(g_body); w.close(); ok = true; }
      startBlink();                          // pengingat fisik (7-seg kedip)
      triggerPending = false; triggerMode = "";
      r->send(ok ? 200 : 500, "application/json",
              ok ? "{\"ok\":true}" : "{\"ok\":false}");
    },
    NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len,
       size_t index, size_t total) {
      if (index == 0) g_body = "";
      for (size_t i = 0; i < len; i++) g_body += (char)data[i];
    });

  // sajikan dashboard dari LittleFS
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");
}

// ================================================================ SETUP
void setup() {
  Serial.begin(115200);
  delay(3000);   // tunggu serial + modul WiFi siap (penting di ESP32-S3)
  Serial.println(F("\n=== Smart Study Desk Assistant ==="));

  // pin I/O
  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_ENC_CLK, INPUT_PULLUP);
  pinMode(PIN_ENC_DT,  INPUT_PULLUP);
  pinMode(PIN_ENC_SW,  INPUT_PULLUP);
  lastClk = digitalRead(PIN_ENC_CLK);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_CLK), encISR, CHANGE);

  // 7-segment: semua pin segmen & COM = output
  for (int i = 0; i < 8; i++) { pinMode(segPins[i], OUTPUT); digitalWrite(segPins[i], HIGH); }  // HIGH=mati (common anode)
  for (int i = 0; i < 4; i++) { pinMode(comPins[i], OUTPUT); digitalWrite(comPins[i], LOW); }   // LOW=digit mati

  // I2C: RTC DS3231
  Wire.begin(I2C_SDA, I2C_SCL);
  if (rtc.begin()) {
    hasRTC = true;
    if (rtc.lostPower()) {
      Serial.println(F("[RTC] set ke waktu kompilasi"));
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
    Serial.println(F("[RTC] DS3231 OK (I2C 0x68)"));
  } else Serial.println(F("[ERR] RTC DS3231 tidak terdeteksi (I2C 0x68)"));

  // filesystem
  if (!LittleFS.begin(true)) Serial.println(F("[ERR] LittleFS gagal mount"));

  // WiFi (STA, fallback AP)
  WiFi.disconnect(true);      // reset WiFi state dulu
  delay(1000);
  WiFi.mode(WIFI_STA);
  Serial.printf("[WiFi] menghubungkan ke %s ", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 30000) {
    delay(500); Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WiFi] terhubung. IP = %s\n",
                  WiFi.localIP().toString().c_str());
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.printf("\n[WiFi] mode AP. IP = %s (SSID: %s)\n",
                  WiFi.softAPIP().toString().c_str(), AP_SSID);
  }
  if (MDNS.begin("studydesk")) Serial.println(F("[mDNS] http://studydesk.local"));

  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");

  setupWeb();
  server.begin();
  Serial.println(F("[WEB] server siap."));
  Serial.printf("[LDR] pin %d — jika baca 0 terus, pindahkan ke GPIO 10\n", PIN_LDR);
}

// ================================================================ LOOP
void loop() {
  unsigned long now = millis();
  unsigned long nowUs = micros();

  // multiplexing 7-segment (tiap ~3 ms = ~83 Hz/digit, bebas flicker)
  if (nowUs - lastMuxUs >= MUX_INTERVAL_US) {
    muxDisplay();
    lastMuxUs = nowUs;
  }

  // baca sensor (tiap 2 dtk)
  if (now - lastSensor >= SENSOR_INTERVAL_MS) {
    readSensors();
    handlePresence();
    if (sessionActive) accumulate();
    lastSensor = now;
  }

  handleRotary();

  // update konten display (tiap 250 ms)
  if (now - lastDisp >= 250) {
    updateDisplay();
    lastDisp = now;
  }
}