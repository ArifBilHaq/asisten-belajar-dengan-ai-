#pragma once
// =====================================================================
//  KONFIGURASI - Smart Study Desk Assistant (ESP32-S3 DevKitC-1)
//  Sesuaikan WiFi & threshold di sini.
// =====================================================================

// ---------- WiFi ----------
#define WIFI_SSID       "aaaaaaaaa"
#define WIFI_PASSWORD   "12345678"

// Fallback Access Point
#define AP_SSID         "StudyDesk-AP"
#define AP_PASS         "studydesk123"

// =====================================================================
//  PETA PIN
// =====================================================================

// --- I2C: RTC DS3231 (satu-satunya perangkat I2C) ---
#define I2C_SDA         1
#define I2C_SCL         2

// --- Ultrasonik HC-SR04 (deteksi kehadiran = TRIGGER AI) ---
#define PIN_TRIG        35
#define PIN_ECHO        36

// --- LDR (cahaya) ---
// PERINGATAN: GPIO47 BUKAN pin ADC di ESP32-S3 (ADC hanya GPIO 1-20).
//   analogRead(47) kemungkinan baca 0 atau acak.
//   Kalau nanti nilainya aneh, pindahkan LDR ke GPIO 10 (ADC1_CH9)
//   dan ganti define di bawah.
#define PIN_LDR         10

// --- Rotary encoder KY-040 (termasuk tombol SW) ---
#define PIN_ENC_CLK     38
#define PIN_ENC_DT      39
#define PIN_ENC_SW      40

// --- 7-segment 5161BS (common anode, direct drive) ---
//     Pin segmen (A-G + DP) — shared untuk 4 digit
#define SEG_A           4
#define SEG_B           5
#define SEG_C           6
#define SEG_D           7
#define SEG_E           15
#define SEG_F           16
#define SEG_G           18
#define SEG_DP          17

//     Pin common anode per digit (HIGH = digit nyala)
#define COM_1           13      // digit paling kiri
#define COM_2           9
#define COM_3           48      // ⚠ GPIO45 = strapping pin, OK setelah boot
#define COM_4           47      // digit paling kanan

// =====================================================================
//  AMBANG / PERILAKU
// =====================================================================
#define PRESENCE_CM            70
#define PRESENCE_DEBOUNCE_MS   3000
#define MIN_SESSION_SEC        60
#define BREAK_REMINDER_MIN     45
#define ENC_DWELL_MS           1500    // alternatif: diam X ms = pilihan dikunci
#define SENSOR_INTERVAL_MS     2000
#define MENU_COUNT             4

// --- Blink 7-segment (pengganti servo) ---
#define BLINK_DURATION_MS      5000    // durasi kedip pengingat
#define BLINK_PERIOD_MS        300     // kecepatan kedip (hidup/mati tiap X ms)

// --- Display ---
#define MUX_INTERVAL_US        3000    // interval multiplexing display (µs)

// --- Penyimpanan ---
#define MAX_SESSIONS           100