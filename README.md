# Smart Study Desk Assistant & AI Reminder

Asisten meja belajar berbasis **ESP32-S3** yang memantau sesi belajar dan
kondisi cahaya, lalu memakai **AI (Google Gemini, gratis)** untuk memberi insight &
pengingat. AI **tidak dipicu dengan mengetik** — melainkan oleh **kejadian
hardware** (kamu duduk lalu meninggalkan meja, atau memutar rotary encoder).
Hasil AI ditulis ke file, ditampilkan di dashboard web, dan 7-segment
berkedip sebagai pengingat fisik.

---

## 1. Ringkasan Konsep

```
  SENSOR  ──►  ESP32-S3  ──►  catat sesi ke file (LittleFS)
                  │
   kejadian hardware (selesai sesi / putar rotary + tekan SW)
                  │
                  ▼
            flag "trigger AI"
                  │
   bridge Python baca trigger ─► panggil Gemini ─► tulis insight ke file
                  │                                        │
                  ▼                                        ▼
        POST insight ke ESP32                     insights_log.md (di PC)
                  │
        ┌─────────┴─────────┐
        ▼                   ▼
   dashboard web      7-segment berkedip
 (kalimat + chart)      (pengingat fisik)
```

---

## 2. Pemenuhan Syarat Tugas

| Syarat | Pemenuhan |
|---|---|
| **Pakai I2C (minimal)** | RTC **DS3231** menggunakan bus I2C (SDA=GPIO1, SCL=GPIO2, alamat 0x68). |
| **Tanpa push button** | Input pakai **rotary encoder**; tombol SW-nya bagian dari modul encoder (bukan push button terpisah). Alternatif: mode juga bisa dikunci dengan **didiamkan 1,5 dtk** tanpa menekan apapun. |
| **AI dipicu input lain (bukan ketik) untuk edit file** | AI dipicu **ultrasonik** (selesai duduk) atau **rotary**. Bridge menulis `insight.json` (ESP32) dan `insights_log.md` (PC). |
| **AI beri insight tampilan (kalimat/chart/web)** | Dashboard web: kalimat insight + grafik durasi sesi. |
| **AI sebagai reminder** | AI menghasilkan field `reminder`; 7-segment berkedip + dashboard tampilkan pengingat. |
| **Insight interaktif (AI baca record, jawab status)** | Rotary memilih **4 mode**; AI membaca record sesi lalu menjawab sesuai mode. |
| **Model komputer bebas** | Google Gemini (`gemini-2.0-flash`, gratis) via bridge Python. |

---

## 3. Struktur Proyek

```
smart-study-desk/
├── platformio.ini
├── include/
│   └── config.h            # WiFi, peta pin, threshold
├── src/
│   └── main.cpp            # firmware ESP32
├── data/
│   └── index.html          # dashboard web (LittleFS)
├── bridge/
│   ├── ai_bridge.py        # jembatan Python ↔ Gemini
│   ├── requirements.txt
│   └── .env.example
└── README.md
```

---

## 4. Daftar Komponen

| Komponen | Antarmuka | Fungsi |
|---|---|---|
| ESP32-S3 DevKitC-1 | — | Otak utama |
| RTC DS3231 | **I2C** | Jam akurat (cap waktu sesi) |
| Ultrasonik HC-SR04 | GPIO | Deteksi kehadiran → **trigger AI** |
| Rotary encoder KY-040 | GPIO + ISR | Pilih mode insight (rotasi + SW) |
| 7-segment 5161BS | GPIO (mux) | Tampilkan jam / timer / mode / kedip pengingat |
| LDR + resistor | ADC | Ukur tingkat cahaya meja |

---

## 5. Wiring (Pengkabelan)

### 5.1 Tabel Pin

| Modul | Pin Modul | → | GPIO ESP32-S3 | Catatan |
|---|---|---|---|---|
| **RTC DS3231** | SDA | → | **GPIO1** | I2C (alamat 0x68) |
| | SCL | → | **GPIO2** | |
| **HC-SR04** | Trig | → | **GPIO35** | |
| | Echo | → | **GPIO36** | **lewat pembagi tegangan 5V→3.3V** |
| **Rotary KY-040** | CLK | → | **GPIO38** | |
| | DT | → | **GPIO39** | |
| | SW | → | **GPIO40** | tekan untuk konfirmasi mode |
| **LDR** | (divider) | → | **GPIO47** | ⚠ lihat catatan ADC di bawah |
| **7-seg 5161BS** | A | → | **GPIO4** | |
| (pin segmen) | B | → | **GPIO5** | pasang resistor 220Ω tiap segmen! |
| | C | → | **GPIO6** | |
| | D | → | **GPIO7** | |
| | E | → | **GPIO15** | |
| | F | → | **GPIO16** | |
| | G | → | **GPIO18** | |
| | DP | → | **GPIO17** | titik desimal / "titik dua" |
| **7-seg COM** | COM1 (kiri) | → | **GPIO21** | digit 1 |
| (common anode) | COM2 | → | **GPIO9** | digit 2 |
| | COM3 | → | **GPIO45** | ⚠ strapping pin (OK setelah boot) |
| | COM4 (kanan) | → | **GPIO14** | digit 4 |

### 5.2 Pembagi Tegangan Echo HC-SR04

```
   Echo (5V) ──[ R1 = 1kΩ ]──┬── ke GPIO36 (≈3.3V)
                              │
                           [ R2 = 2kΩ ]
                              │
                             GND
```

### 5.3 Resistor untuk 7-Segment

7-segment 5161BS (common anode) dikendalikan langsung oleh GPIO ESP32.
**Pasang resistor 220–330Ω di setiap pin segmen (A–G, DP)** untuk membatasi
arus. Tanpa resistor, LED bisa terlalu terang dan membebankan GPIO.

### 5.4 Catatan Penting

> **⚠ GPIO47 dan ADC:** pada ESP32-S3, pin ADC hanya tersedia di GPIO 1–20.
> GPIO47 **bukan** pin ADC secara hardware. Jika `analogRead(47)` selalu
> membaca 0 atau nilai acak, **pindahkan LDR ke GPIO10** (ADC1_CH9) dan
> ubah `PIN_LDR` di `config.h`.

> **⚠ GPIO45 (COM3):** ini strapping pin yang menentukan tegangan VDD_SPI
> saat boot. Selama pin ini **tidak ditahan HIGH saat reset/boot**, operasi
> normal tidak bermasalah. Jika ada masalah boot, pertimbangkan pindah ke
> GPIO lain.

---

## 6. Arsitektur Daya

Tanpa servo, semua komponen bisa disuplai dari **USB saja**:

| Bagian | Sumber | Catatan |
|---|---|---|
| ESP32 + semua sensor/modul | **5V USB** (≈500 mA) | arus total kecil, USB cukup |
| HC-SR04 VCC | 5V dari USB | ~15 mA |
| RTC DS3231 | 3.3V dari ESP32 | |
| 7-segment, rotary, LDR | 3.3V dari ESP32 | |

**Tidak perlu adaptor eksternal** karena tidak ada servo. Pastikan **Echo
HC-SR04 tetap lewat pembagi tegangan** (5V→3.3V).

Untuk pemakaian mandiri tanpa laptop: beri adaptor 5V/1A ke port USB ESP32
atau ke pin VIN.

---

## 7. Cara Build & Upload

```bash
# 1. Edit include/config.h → isi WIFI_SSID dan WIFI_PASSWORD

# 2. Compile + upload firmware
pio run -t upload

# 3. Upload dashboard ke LittleFS
pio run -t uploadfs

# 4. Buka Serial Monitor → lihat IP ESP32
pio device monitor
```

Buka IP di browser, misalnya `http://192.168.1.50` atau `http://studydesk.local`.

---

## 8. Menjalankan Bridge AI

```bash
cd bridge
pip install -r requirements.txt
cp .env.example .env          # isi ANTHROPIC_API_KEY & ESP32_HOST
python ai_bridge.py
```

---

## 9. Cara Memakai

**A. Trigger otomatis (rangkuman sesi):**
1. Duduk di meja (jarak < 70 cm) → sesi mulai, timer MM:SS di 7-segment.
2. Tinggalkan meja → sesi dicatat, **AI terpicu**. 7-segment berkedip "----".

**B. Trigger manual (insight interaktif):**
1. Putar rotary → 7-segment menampilkan nomor mode (1–4).
2. **Tekan SW** (atau diamkan 1,5 dtk) → pilihan dikunci → AI terpicu.

| Mode | Arti | AI menjawab |
|---|---|---|
| 1 | Status hari ini | total durasi & jumlah sesi hari ini |
| 2 | Ringkasan minggu | tren sesi terakhir + saran |
| 3 | Cek cahaya | kondisi cahaya meja (terang/gelap) |
| 4 | Pengingat besok | saran target & pengingat |

---

## 10. Alur Data & Integrasi AI

```
[Sensor] → main.cpp → /sessions.json (LittleFS)
                    → /api/status, /api/records, /api/trigger (HTTP)

[Hardware event] → setTrigger() → flag pending=true, mode=...

[ai_bridge.py]  GET /api/trigger   (polling 1,5 dtk)
   └─ pending? → GET /api/records + /api/status
              → Gemini API
              → JSON {"text","reminder"}
              → POST /api/insight → ESP32 tulis /insight.json + 7-seg kedip
              → append insights_log.md (file di PC)

[index.html]   GET /api/insight  → tampilkan kalimat + pengingat
               GET /api/records  → render grafik durasi
               GET /api/status   → kartu status real-time
```

**AI mengedit file:** balasan Gemini ditulis ke `insight.json` (ESP32) dan
`insights_log.md` (laptop). Keduanya dipicu hanya oleh kejadian hardware.

| Endpoint | Metode | Isi |
|---|---|---|
| `/api/status` | GET | `{time,light,distance,present,session_active,elapsed_sec,sessions_today}` |
| `/api/records` | GET | `{sessions:[{id,start,end,duration_min,avg_light}]}` |
| `/api/trigger` | GET | `{pending,mode,ts}` |
| `/api/insight` | GET | `{text,reminder}` |
| `/api/insight` | POST | body JSON → ditulis ke file, 7-seg kedip |

---

## 11. Troubleshooting

| Gejala | Solusi |
|---|---|
| 7-segment gelap / tidak muncul | Cek resistor 220Ω tiap segmen; pastikan COM pin = HIGH saat aktif (common anode). |
| Hanya 1 digit nyala terang | Multiplexing tidak jalan; cek apakah loop() terblokir. |
| LDR selalu baca 0 | GPIO47 bukan pin ADC di ESP32-S3; pindahkan ke GPIO10 dan ubah `config.h`. |
| Jarak ultrasonik selalu 0 | Echo tidak lewat divider / salah pin. |
| RTC tidak terbaca | Cek SDA=1/SCL=2, pastikan modul terpasang. |
| Dashboard kosong | `pio run -t uploadfs` belum dijalankan. |
| Board gagal boot / boot loop | GPIO45 (COM3) bermasalah saat boot; coba lepas kabel COM3 saat upload, lalu sambung kembali. |
| Bridge error API key | Belum membuat `.env` atau GEMINI_API_KEY kosong. |