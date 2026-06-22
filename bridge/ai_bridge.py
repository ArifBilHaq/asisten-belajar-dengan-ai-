#!/usr/bin/env python3
# =====================================================================
#  AI BRIDGE - Smart Study Desk Assistant
#  ---------------------------------------------------------------
#  Jembatan antara ESP32-S3 dan LLM (Gemini API / Ollama lokal).
#
#  Cara kerja:
#    1. Polling ke  GET {ESP32_HOST}/api/trigger  (1.5 dtk sekali).
#    2. Saat "pending"=true & ts baru  -> ambil data:
#         GET /api/records   (riwayat sesi belajar)
#         GET /api/status    (kondisi terkini meja)
#    3. Susun prompt sesuai "mode", panggil LLM.
#    4. LLM balas HANYA JSON: {"text": "...", "reminder": "..."}.
#    5. Hasilnya:
#         - POST ke /api/insight   -> ESP32 simpan ke /insight.json
#           (dashboard menampilkannya + 7-segment berkedip)
#         - ditambahkan ke insights_log.md  (bukti AI "mengedit file" di PC)
#
#  Backend:
#    AI_BACKEND=ollama   -> pakai Ollama lokal (tanpa API key, tanpa internet)
#    AI_BACKEND=gemini   -> pakai Google Gemini API (perlu API key)
#
#  Pemenuhan syarat: AI dipicu input HARDWARE (bukan ketik),
#  membaca record, lalu MENGEDIT FILE berisi insight/pengingat.
# =====================================================================

import os
import sys
import json
import time
import datetime as dt

import requests as http_requests
from dotenv import load_dotenv

# --------------------------------------------------------------- konfig
load_dotenv()

AI_BACKEND = os.getenv("AI_BACKEND", "ollama").strip().lower()
ESP32_HOST = os.getenv("ESP32_HOST", "http://192.168.1.50").rstrip("/")
POLL_SEC   = float(os.getenv("POLL_SEC", "1.5"))

LOG_FILE   = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "insights_log.md")

# --- Ollama config ---
OLLAMA_HOST  = os.getenv("OLLAMA_HOST", "http://localhost:11434").rstrip("/")
OLLAMA_MODEL = os.getenv("OLLAMA_MODEL", "llama3.2").strip()

# --- Gemini config ---
GEMINI_API_KEY = os.getenv("GEMINI_API_KEY", "").strip()
GEMINI_MODEL   = os.getenv("GEMINI_MODEL",
                           os.getenv("AI_MODEL", "gemini-2.0-flash")).strip()

# --------------------------------------------------------------- system prompt
SYSTEM_PROMPT = (
    "Kamu asisten meja belajar yang ramah, ringkas, dan memotivasi, "
    "berbahasa Indonesia santai. Kamu menerima data sesi belajar dan "
    "kondisi lingkungan meja, lalu memberi satu insight singkat dan satu "
    "pengingat yang relevan. "
    "WAJIB balas HANYA berupa JSON valid satu baris dengan dua kunci: "
    '"text" (insight 1-2 kalimat) dan "reminder" (pengingat singkat, '
    "boleh kosong bila tidak perlu). "
    "Jangan menambahkan markdown, code fence, atau penjelasan lain."
)

# --------------------------------------------------------------- init backend
if AI_BACKEND == "gemini":
    try:
        import google.generativeai as genai
    except ImportError:
        print("[FATAL] Paket 'google-generativeai' belum terpasang.")
        print("        pip install google-generativeai")
        sys.exit(1)

    if not GEMINI_API_KEY:
        print("[FATAL] GEMINI_API_KEY kosong.")
        print("  1. Buka https://aistudio.google.com/apikey")
        print("  2. Klik 'Create API Key'")
        print("  3. Salin key-nya ke file .env")
        sys.exit(1)

    genai.configure(api_key=GEMINI_API_KEY)
    gemini_model = genai.GenerativeModel(
        model_name=GEMINI_MODEL,
        system_instruction=SYSTEM_PROMPT,
        generation_config=genai.GenerationConfig(
            max_output_tokens=400,
            temperature=0.7,
        ),
    )

elif AI_BACKEND == "ollama":
    # Cek Ollama bisa dihubungi
    try:
        r = http_requests.get(f"{OLLAMA_HOST}/api/tags", timeout=5)
        r.raise_for_status()
        models = [m["name"] for m in r.json().get("models", [])]
        if not any(OLLAMA_MODEL in m for m in models):
            print(f"[WARN] Model '{OLLAMA_MODEL}' belum ada di Ollama.")
            print(f"       Model tersedia: {models}")
            print(f"       Jalankan:  ollama pull {OLLAMA_MODEL}")
            print(f"       Akan tetap dicoba...")
    except Exception as e:
        print(f"[FATAL] Tidak bisa terhubung ke Ollama di {OLLAMA_HOST}")
        print(f"        Error: {e}")
        print(f"        Pastikan Ollama sudah jalan:  ollama serve")
        sys.exit(1)

else:
    print(f"[FATAL] AI_BACKEND='{AI_BACKEND}' tidak dikenal.")
    print("        Pilih: ollama atau gemini")
    sys.exit(1)

# --------------------------------------------------------------- prompt
MODE_INSTRUCTION = {
    "session_summary":
        "Sesi belajar baru saja selesai. Rangkum sesi terakhir: berapa lama, "
        "kondisi cahaya saat itu, dan beri apresiasi + 1 saran kecil "
        "untuk sesi berikutnya.",
    "mode_1":
        "Mode 1 (Status Hari Ini). Lihat sesi-sesi hari ini: total durasi, "
        "jumlah sesi, dan kondisi terkini. Beri ringkasan status fokus "
        "hari ini.",
    "mode_2":
        "Mode 2 (Ringkasan Minggu Ini). Lihat tren beberapa sesi terakhir: "
        "apakah durasi membaik atau menurun, jam paling produktif. Beri "
        "ringkasan singkat plus 1 saran.",
    "mode_3":
        "Mode 3 (Cek Cahaya). Fokus pada tingkat cahaya (nilai ADC LDR) "
        "saat ini. Apakah nyaman untuk belajar? Beri saran konkret bila "
        "kurang ideal (mis. cahaya terlalu redup, perlu lampu tambahan).",
    "mode_4":
        "Mode 4 (Pengingat Besok). Berdasarkan pola sesi, sarankan jadwal "
        "atau target belajar untuk besok, dan beri 1 pengingat sederhana.",
}


# --------------------------------------------------------------- helpers
def stamp() -> str:
    return dt.datetime.now().strftime("%H:%M:%S")


def fetch_json(path: str, timeout: float = 6.0):
    """GET {ESP32_HOST}{path} -> dict (atau None bila gagal)."""
    try:
        r = http_requests.get(f"{ESP32_HOST}{path}", timeout=timeout)
        r.raise_for_status()
        return r.json()
    except Exception as e:
        print(f"[{stamp()}] (!) gagal GET {path}: {e}")
        return None


def build_user_prompt(mode: str, status: dict, records: dict) -> str:
    """Susun konteks data menjadi teks prompt untuk LLM."""
    instr = MODE_INSTRUCTION.get(mode, MODE_INSTRUCTION["session_summary"])
    sessions = (records or {}).get("sessions", [])
    recent = sessions[-15:]

    return (
        f"{instr}\n\n"
        f"=== KONDISI TERKINI MEJA ===\n"
        f"{json.dumps(status or {}, ensure_ascii=False)}\n\n"
        f"=== RIWAYAT SESI (maks 15 terakhir) ===\n"
        f"{json.dumps(recent, ensure_ascii=False)}\n\n"
        f'Ingat: balas HANYA JSON {{"text":..., "reminder":...}}.'
    )


# --------------------------------------------------------------- LLM calls
def call_ollama(user_prompt: str) -> str:
    """Panggil Ollama lokal, kembalikan teks mentah."""
    payload = {
        "model": OLLAMA_MODEL,
        "prompt": user_prompt,
        "system": SYSTEM_PROMPT,
        "stream": False,
        "options": {
            "temperature": 0.7,
            "num_predict": 400,
        },
    }
    r = http_requests.post(
        f"{OLLAMA_HOST}/api/generate",
        json=payload,
        timeout=120,  # model lokal bisa lambat di awal
    )
    r.raise_for_status()
    return r.json().get("response", "").strip()


def call_gemini_api(user_prompt: str) -> str:
    """Panggil Gemini, kembalikan teks mentah."""
    response = gemini_model.generate_content(user_prompt)
    return response.text.strip()


def call_llm(mode: str, status: dict, records: dict) -> dict:
    """Panggil LLM (Gemini atau Ollama), kembalikan dict insight."""
    user_prompt = build_user_prompt(mode, status, records)
    try:
        if AI_BACKEND == "ollama":
            raw = call_ollama(user_prompt)
        else:
            raw = call_gemini_api(user_prompt)
    except Exception as e:
        print(f"[{stamp()}] (!) panggilan {AI_BACKEND} gagal: {e}")
        return {"text": "AI sedang tidak bisa dihubungi. Coba lagi nanti.",
                "reminder": ""}

    return parse_ai_json(raw)


def parse_ai_json(raw: str) -> dict:
    """Bersihkan & parse JSON dari balasan model (toleran code fence)."""
    cleaned = raw.strip()
    if cleaned.startswith("```"):
        cleaned = cleaned.strip("`")
        if cleaned.lower().startswith("json"):
            cleaned = cleaned[4:]
        cleaned = cleaned.strip()
    i, j = cleaned.find("{"), cleaned.rfind("}")
    if i != -1 and j != -1 and j > i:
        cleaned = cleaned[i:j + 1]
    try:
        data = json.loads(cleaned)
        text = str(data.get("text", "")).strip()
        reminder = str(data.get("reminder", "")).strip()
        if not text:
            text = "Insight kosong dari AI."
        return {"text": text, "reminder": reminder}
    except Exception:
        return {"text": raw[:300] if raw else "Tidak ada insight.",
                "reminder": ""}


def post_insight(insight: dict) -> bool:
    """Kirim insight ke ESP32 -> ditulis ke /insight.json + 7-seg kedip."""
    try:
        body = json.dumps(insight, ensure_ascii=False)
        r = http_requests.post(
            f"{ESP32_HOST}/api/insight",
            data=body.encode("utf-8"),
            headers={"Content-Type": "application/json"},
            timeout=6.0,
        )
        r.raise_for_status()
        return True
    except Exception as e:
        print(f"[{stamp()}] (!) gagal POST insight ke ESP32: {e}")
        return False


def append_log(mode: str, insight: dict):
    """Tambahkan insight ke file Markdown lokal (AI mengedit file di PC)."""
    now = dt.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    line = (
        f"\n### {now}  ·  mode: `{mode}`\n"
        f"- **Insight:** {insight['text']}\n"
        f"- **Pengingat:** {insight['reminder'] or '-'}\n"
    )
    try:
        new_file = not os.path.exists(LOG_FILE)
        with open(LOG_FILE, "a", encoding="utf-8") as f:
            if new_file:
                f.write("# Catatan Insight AI — Smart Study Desk\n")
                f.write("_Berkas ini ditulis otomatis oleh ai_bridge.py "
                        "setiap kali AI dipicu hardware._\n")
            f.write(line)
        print(f"[{stamp()}]     -> dicatat ke {os.path.basename(LOG_FILE)}")
    except Exception as e:
        print(f"[{stamp()}] (!) gagal menulis log lokal: {e}")


# --------------------------------------------------------------- main loop
def main():
    backend_label = (
        f"Ollama lokal ({OLLAMA_MODEL}) @ {OLLAMA_HOST}"
        if AI_BACKEND == "ollama"
        else f"Google Gemini ({GEMINI_MODEL})"
    )

    print("=" * 60)
    print("  AI BRIDGE - Smart Study Desk Assistant")
    print(f"  Backend: {backend_label}")
    print("=" * 60)
    print(f"  ESP32 : {ESP32_HOST}")
    print(f"  Poll  : tiap {POLL_SEC} dtk")
    print(f"  Log   : {LOG_FILE}")
    print("-" * 60)
    print("  Menunggu trigger dari hardware (Ctrl+C untuk berhenti)...")
    print("-" * 60)

    last_ts = None
    online = None

    while True:
        trig = fetch_json("/api/trigger")

        if trig is None:
            if online is not False:
                print(f"[{stamp()}] menunggu ESP32 online di {ESP32_HOST} ...")
                online = False
            time.sleep(POLL_SEC)
            continue

        if online is not True:
            print(f"[{stamp()}] terhubung ke ESP32.")
            online = True

        pending = bool(trig.get("pending"))
        mode    = trig.get("mode", "session_summary") or "session_summary"
        ts      = trig.get("ts")

        if pending and ts != last_ts:
            last_ts = ts
            print(f"\n[{stamp()}] >>> TRIGGER diterima  (mode={mode}, ts={ts})")

            status  = fetch_json("/api/status")  or {}
            records = fetch_json("/api/records") or {}

            print(f"[{stamp()}]     memanggil {AI_BACKEND} ...")
            insight = call_llm(mode, status, records)
            print(f"[{stamp()}]     insight : {insight['text']}")
            if insight["reminder"]:
                print(f"[{stamp()}]     pengingat: {insight['reminder']}")

            ok = post_insight(insight)
            print(f"[{stamp()}]     -> kirim ke ESP32: "
                  f"{'OK (7-seg kedip)' if ok else 'GAGAL'}")
            append_log(mode, insight)
            print("-" * 60)

        time.sleep(POLL_SEC)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[stop] bridge dihentikan. Sampai jumpa!")