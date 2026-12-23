# NOTE: Local UI development mock server only (NO portal PIN auth; uses mock per-boot CSRF token).
# The ESP32-S3 firmware (src/web/server/WebPortal.cpp) is the source of truth;
# whenever adding or changing firmware endpoints, mirror them here as well.
import os
import sys

# Ensure UTF-8 output on Windows consoles
if sys.platform == "win32":
    try:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    except Exception:
        pass

import json
import time
import urllib.request
import urllib.parse
import urllib.error
import webbrowser
from http.server import HTTPServer, BaseHTTPRequestHandler
import argparse

FIRMWARE_VERSION = "v2.0"

DEV_DIR = os.path.dirname(os.path.abspath(__file__))
if DEV_DIR not in sys.path:
    sys.path.insert(0, DEV_DIR)

WORKSPACE = os.path.abspath(os.path.join(DEV_DIR, "..", ".."))
REACT_DIR = os.path.join(WORKSPACE, "react_ui")
DIST_HTML = os.path.join(REACT_DIR, "dist", "index.html")
CONFIG_PATH = os.path.join(DEV_DIR, "mock_config.json")

GET_PROXY_ROUTES = frozenset({
    "/status",
    "/logs",
    "/config",
    "/csrf",
    "/scan",
    "/animations",
    "/do",
    "/ota/status",
    "/apple-touch-icon.png",
    "/apple-touch-icon-precomposed.png",
    "/favicon.ico",
    "/manifest.json",
})
POST_PROXY_ROUTES = frozenset({
    "/save",
    "/update",
    "/ota/install",
    "/ota/rollback",
    "/do",
    "/animation-upload",
})

# State for local simulation
MOCK_CSRF_TOKEN = "kiwi-dev-csrf-token-0123456789abcdef"
proxy_robot_ip = None
simulated_logs = [
    "[BOOT] Kiwi System Booting (ESP32-S3 DevKit)",
    "[OLED] SSD1306 128x64 display initialized OK",
    "[I2S] Audio engine ready (MAX98357A + INMP441)",
    "[NET] Connected to Wi-Fi. IP: 192.168.1.100 (RSSI: -52dBm)",
    "[NTP] Clock synced: 16:55:00",
    "[SYS] System ready. Eye skin: Kiwi · Boredom interval: 5m",
    "[CMD] Web portal listening on port 80",
]
log_counter = 0
mock_timer = {"active": False, "ringing": False, "end_at": 0.0}
mock_hunger = {"status": "satisfied", "sec": 0, "meal": "generic"}
mock_ota = {"state": "idle", "started_at": 0.0, "bytes_total": 1824512, "error": ""}
mock_skip_tonight = False
mock_temp_wake_until = 0.0

DEV_BAR_HTML = """
<!-- KIWI UI DEV TOOLBAR -->
<div id="kiwiDevToolbar" style="
  position:fixed;bottom:14px;right:14px;z-index:999999;
  background:rgba(28,28,30,0.95);backdrop-filter:blur(16px);
  border:1px solid rgba(255,255,255,0.18);border-radius:12px;
  padding:10px 14px;box-shadow:0 8px 32px rgba(0,0,0,0.45);
  font-family:-apple-system,BlinkMacSystemFont,'SF Pro Text','Segoe UI',sans-serif;
  color:#f2f2f7;font-size:12px;display:flex;align-items:center;gap:10px;
  transition:all 200ms ease;
">
  <div style="display:flex;align-items:center;gap:6px">
    <span id="devModeDot" style="width:8px;height:8px;border-radius:50%;background:#34c759;display:inline-block"></span>
    <span id="devModeLabel" style="font-weight:600">Dev Server</span>
  </div>
  <div style="height:16px;width:1px;background:rgba(255,255,255,0.15)"></div>
  <div style="display:flex;align-items:center;gap:6px">
    <input type="text" id="devRobotIpIn" placeholder="Robot IP (e.g. 192.168.1.50)" style="
      background:#2c2c2e;border:1px solid rgba(255,255,255,0.2);color:#fff;
      border-radius:6px;padding:4px 8px;font-size:11px;width:140px;outline:none;
    ">
    <button type="button" id="devBtnConnect" style="
      background:#0071e3;border:0;color:#fff;border-radius:6px;padding:4px 10px;
      font-size:11px;font-weight:600;cursor:pointer;
    ">Proxy</button>
  </div>
  <div style="height:16px;width:1px;background:rgba(255,255,255,0.15)"></div>
  <button type="button" id="devBtnSyncCpp" title="Export React bundle to C++ firmware header" style="
    background:rgba(255,255,255,0.1);border:1px solid rgba(255,255,255,0.2);color:#38bdf8;
    border-radius:6px;padding:4px 10px;font-size:11px;font-weight:600;cursor:pointer;
  ">💾 Sync to C++</button>
  <button type="button" onclick="location.reload()" title="Refresh Page" style="
    background:transparent;border:0;color:#aeaeb2;cursor:pointer;font-size:14px;padding:0 4px;
  ">🔄</button>
</div>
<script>
(function(){
  function updateDevStatus(){
    fetch('/api/dev/status').then(r=>r.json()).then(data=>{
      var dot = document.getElementById('devModeDot');
      var lbl = document.getElementById('devModeLabel');
      var inIp = document.getElementById('devRobotIpIn');
      var btn = document.getElementById('devBtnConnect');
      if(data.proxy_robot_ip){
        dot.style.background = '#0071e3';
        lbl.innerText = 'Proxy: ' + data.proxy_robot_ip;
        inIp.value = data.proxy_robot_ip;
        btn.innerText = 'Disconnect';
        btn.style.background = '#ff3b30';
      } else {
        dot.style.background = '#34c759';
        lbl.innerText = 'Local Mock Mode';
        btn.innerText = 'Connect';
        btn.style.background = '#0071e3';
      }
    }).catch(function(){});
  }
  document.getElementById('devBtnConnect').onclick = function(){
    var inIp = document.getElementById('devRobotIpIn').value.trim();
    var curBtn = document.getElementById('devBtnConnect').innerText;
    var target = (curBtn === 'Disconnect') ? '' : inIp;
    fetch('/api/dev/set_robot', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({ip: target})
    }).then(r=>r.json()).then(function(){
      updateDevStatus();
      location.reload();
    });
  };
  document.getElementById('devBtnSyncCpp').onclick = function(){
    var btn = this;
    btn.innerText = '⏳ Syncing...';
    fetch('/api/dev/sync', {method: 'POST'}).then(r=>r.json()).then(res=>{
      if(res.ok){
        btn.innerText = '✅ Synced to C++!';
        setTimeout(function(){ btn.innerText = '💾 Sync to C++'; }, 2200);
      } else {
        alert('Sync error: ' + (res.error || 'Unknown'));
        btn.innerText = '💾 Sync to C++';
      }
    }).catch(function(e){
      alert('Sync failed: ' + e);
      btn.innerText = '💾 Sync to C++';
    });
  };
  updateDevStatus();
})();
</script>
"""


def parse_bool(val):
    return str(val).strip().lower() in ("1", "true", "on", "yes")


def parse_int(val, default):
    try:
        return int(val)
    except (TypeError, ValueError):
        return default


def parse_float(val, default):
    try:
        return float(val)
    except (TypeError, ValueError):
        return default


def mask_secret(s):
    s = str(s or "")
    if not s:
        return ""
    if len(s) <= 4:
        return "****"
    return "****" + s[-4:]


def is_masked_secret(s):
    s = str(s or "")
    return s.startswith("****") or s.startswith("••••")


def format_hm(h, m):
    return f"{int(h) % 24:02d}:{int(m) % 60:02d}"


def load_config():
    if os.path.exists(CONFIG_PATH):
        try:
            with open(CONFIG_PATH, "r", encoding="utf-8") as f:
                return json.load(f)
        except Exception:
            pass
    return {}


def save_config(cfg):
    with open(CONFIG_PATH, "w", encoding="utf-8") as f:
        json.dump(cfg, f, indent=2)


def get_react_dashboard_html():
    if os.path.exists(DIST_HTML):
        try:
            with open(DIST_HTML, "r", encoding="utf-8") as f:
                content = f.read()
                if content.strip():
                    return 200, content
        except Exception as e:
            return 503, f"<h1>503 Error reading React bundle: {e}</h1>"

    return 503, """<!doctype html>
<html>
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Kiwi Robot Dev Server - UI Bundle Missing</title>
  <style>
    body { background: #0b0f19; color: #f8fafc; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; display: flex; align-items: center; justify-content: center; height: 100vh; margin: 0; padding: 20px; box-sizing: border-box; text-align: center; }
    .card { background: rgba(255,255,255,0.05); border: 1px solid rgba(255,255,255,0.1); border-radius: 20px; padding: 36px; max-width: 480px; box-shadow: 0 20px 40px rgba(0,0,0,0.5); }
    h1 { color: #38bdf8; font-size: 22px; margin: 0 0 12px; }
    p { color: #94a3b8; font-size: 14px; margin: 0 0 20px; line-height: 1.6; }
    code { background: rgba(255,255,255,0.1); padding: 2px 6px; border-radius: 4px; color: #f1f5f9; font-size: 13px; }
    .actions { display: flex; flex-direction: column; gap: 10px; }
    a.btn { display: block; background: #0284c7; color: white; padding: 12px 20px; border-radius: 10px; text-decoration: none; font-weight: 600; font-size: 14px; transition: background 0.2s; }
    a.btn:hover { background: #0369a1; }
  </style>
</head>
<body>
  <div class="card">
    <h1>Kiwi React UI Not Built Yet (HTTP 503)</h1>
    <p>The single-file React bundle at <code>react_ui/dist/index.html</code> was not found.<br>Run <code>npm run build</code> inside <code>react_ui</code>, or start the Vite live dev server:</p>
    <div class="actions">
      <a class="btn" href="http://localhost:5173" target="_blank">Open Vite Dev Server (Port 5173)</a>
    </div>
  </div>
</body>
</html>"""


def compute_ota_status():
    global mock_ota
    state = mock_ota["state"]
    if state == "idle" or mock_ota["started_at"] <= 0:
        return {
            "state": "idle",
            "progress": 0,
            "bytes_read": 0,
            "bytes_total": 0,
            "running": False,
            "error": mock_ota.get("error", ""),
        }
    dt = time.time() - mock_ota["started_at"]
    total = mock_ota["bytes_total"]
    if dt < 0.8:
        return {"state": "starting", "progress": 0, "bytes_read": 0, "bytes_total": total, "running": True, "error": ""}
    if dt < 3.4:
        pct = min(85, int((dt - 0.8) / 2.6 * 85))
        return {
            "state": "downloading",
            "progress": pct,
            "bytes_read": int(total * pct / 100),
            "bytes_total": total,
            "running": True,
            "error": "",
        }
    if dt < 5.0:
        pct = 85 + min(15, int((dt - 3.4) / 1.6 * 15))
        return {
            "state": "flashing",
            "progress": pct,
            "bytes_read": total,
            "bytes_total": total,
            "running": True,
            "error": "",
        }
    if dt < 7.5:
        return {
            "state": "success",
            "progress": 100,
            "bytes_read": total,
            "bytes_total": total,
            "running": False,
            "error": "",
        }
    mock_ota["state"] = "idle"
    mock_ota["started_at"] = 0.0
    return {"state": "idle", "progress": 0, "bytes_read": 0, "bytes_total": 0, "running": False, "error": ""}


def build_status_payload(cfg, include_logs=False):
    global simulated_logs
    c_start = parse_int(cfg.get("circadianSleepStart", 23), 23)
    c_smin = parse_int(cfg.get("circadianSleepStartMin", 0), 0)
    c_end = parse_int(cfg.get("circadianSleepEnd", 7), 7)
    c_emin = parse_int(cfg.get("circadianSleepEndMin", 30), 30)
    eco = bool(cfg.get("ecoSleepEnabled", False))

    now = time.time()
    t_active = mock_timer["active"]
    t_ringing = mock_timer["ringing"]
    t_rem = 0
    if t_active and not t_ringing:
        rem = int(round(mock_timer["end_at"] - now))
        if rem <= 0:
            t_rem = 0
            mock_timer["ringing"] = True
            t_ringing = True
        else:
            t_rem = rem

    temp_wake_sec = max(0, int(round(mock_temp_wake_until - now)))
    m_idx = 0
    sleeping = bool(cfg.get("sleeping", False))
    hostname = cfg.get("hostname", "kiwi") or "kiwi"

    data = {
        "csrfToken": MOCK_CSRF_TOKEN,
        "host": f"{hostname}.local",
        "emotion": "sleeping" if sleeping else cfg.get("emotion", "idle"),
        "busy": bool(cfg.get("busy", False)),
        "sleeping": sleeping,
        "history": parse_int(cfg.get("history", 0), 0),
        "boredom": bool(cfg.get("boredomEnabled", True)),
        "boredom_mins": parse_int(cfg.get("boredomMinutes", 5), 5),
        "skin": cfg.get("currentEyeSkin", cfg.get("skin", "kiwi")),
        "mouth": bool(cfg.get("showMouth", True)),
        "greetings": {"enabled": bool(cfg.get("greetingsEnabled", False))},
        "soundReactive": {"enabled": bool(cfg.get("soundReactiveEnabled", False))},
        "wakeWord": {
            "enabled": bool(cfg.get("wakeWordEnabled", True)),
            "model": m_idx,
            "name": "Alexa",
            "cutoff": parse_float(cfg.get("wakeWordCutoff", 0.90), 0.90),
            "gain": parse_float(cfg.get("wakeWordGain", 8.0), 8.0),
            "spike": bool(cfg.get("wakeWordSpike", False)),
            "listening": bool(cfg.get("wakeWordEnabled", True)) and not sleeping,
        },
        "mic": {
            "slot": parse_int(cfg.get("micSlot", 0), 0),
            "locked": bool(cfg.get("micSlotLocked", False)),
        },
        "faceTweenMs": parse_int(cfg.get("faceTweenMs", 220), 220),
        "replyLang": cfg.get("replyLang", "auto"),
        "personality": cfg.get("personality", "friendly"),
        "rgbLed": {
            "enabled": bool(cfg.get("rgbLedEnabled", True)),
            "brightness": parse_int(cfg.get("rgbLedBrightness", 65), 65),
            "override": bool(cfg.get("rgbLedOverride", False)),
            "color": cfg.get("rgbLedColor", "#38BDF8"),
        },
        "volume": parse_int(cfg.get("speakerVolume", 80), 80),
        "ttsPace": parse_float(cfg.get("ttsPace", 1.0), 1.0),
        "brightness": parse_int(cfg.get("displayBrightness", 75), 75),
        "nightMode": parse_int(cfg.get("nightMode", 1), 1),
        "nightBrightness": parse_int(cfg.get("nightBrightness", 20), 20),
        "circadian": {
            "enabled": bool(cfg.get("circadianSleepEnabled", True)),
            "start": c_start,
            "startMin": c_smin,
            "end": c_end,
            "endMin": c_emin,
            "startStr": format_hm(c_start, c_smin),
            "endStr": format_hm(c_end, c_emin),
            "ecoSleep": eco,
            "active": False,
            "manual": sleeping,
            "skipTonight": mock_skip_tonight,
            "tempWakeSec": temp_wake_sec,
        },
        "time": {
            "synced": True,
            "localTime": time.strftime("%H:%M:%S"),
            "tzMin": parse_int(cfg.get("tzMin", 330), 330),
        },
        "power": {
            "cpuMhz": 160,
            "ecoSleep": eco,
        },
        "timer_active": t_active,
        "timer_ringing": t_ringing,
        "timer_remaining": t_rem,
        "hunger": mock_hunger["status"],
        "hunger_en": bool(cfg.get("hungerEnabled", True)),
        "hunger_sec": mock_hunger["sec"],
        "meal": mock_hunger["meal"],
        "state": "Sleeping" if sleeping else cfg.get("state", "Ready"),
        "question": cfg.get("question", ""),
        "answer": cfg.get("answer", ""),
        "version": FIRMWARE_VERSION,
        "wifi": {
            "connected": True,
            "rssi": -51,
            "pct": 86,
        },
        "heap": {"free": 178420, "total": 327680, "used": 149260, "pct": 45},
        "temp": 48.5,
        "psram": {"free": 1951744, "total": 2097152, "used": 145408, "pct": 7},
        "flash": {
            "used": 1648200,
            "free": 383416,
            "total": 2031616,
            "chip": 4194304,
            "pct": 81,
            "slot": "app0",
            "canRollback": False,
            "pendingVerify": False,
        },
        "system": {
            "resetReason": "PowerOn",
            "coredump": False,
            "coredumpTask": "",
            "coredumpReason": "",
        },
        "owner": cfg.get("ownerName", "Rohil"),
    }
    if include_logs:
        data["logs"] = simulated_logs
    return data


def build_config_payload(cfg):
    c_start = parse_int(cfg.get("circadianSleepStart", 23), 23)
    c_smin = parse_int(cfg.get("circadianSleepStartMin", 0), 0)
    c_end = parse_int(cfg.get("circadianSleepEnd", 7), 7)
    c_emin = parse_int(cfg.get("circadianSleepEndMin", 30), 30)
    hostname = cfg.get("hostname", "kiwi") or "kiwi"
    touch_cfg = cfg.get("touch") if isinstance(cfg.get("touch"), dict) else {}
    raw_prompt = cfg.get("customPrompt", cfg.get("prompt", cfg.get("systemPrompt", "")))
    ssid = cfg.get("wifiSSID") or cfg.get("ssid") or ""
    wifi_pass = cfg.get("wifiPassword") if cfg.get("wifiPassword") is not None else cfg.get("pass", "")

    return {
        "csrfToken": MOCK_CSRF_TOKEN,
        "wifi": {
            "ssid": ssid,
            "password": mask_secret(wifi_pass),
        },
        "stt": {
            "provider": cfg.get("sttProvider", "sarvam"),
            "lang": cfg.get("sttLang", "auto"),
            "url": cfg.get("sttEndpoint", "https://api.sarvam.ai/speech-to-text"),
            "key": mask_secret(cfg.get("sttKey", "")),
            "model": cfg.get("sttModel", "saaras:v4"),
            "groqUrl": cfg.get("groqSttEndpoint", "https://api.groq.com/openai/v1/audio/transcriptions"),
            "groqKey": mask_secret(cfg.get("groqSttKey", "")),
            "groqModel": cfg.get("groqSttModel", "whisper-large-v3-turbo"),
        },
        "llm": {
            "provider": cfg.get("llmProvider", "gemini"),
            "url": cfg.get("llmEndpoint", ""),
            "key": mask_secret(cfg.get("llmKey", "")),
            "model": cfg.get("llmModel", "gemini-3.5-flash-lite"),
            "groqUrl": cfg.get("groqEndpoint", "https://api.groq.com/openai/v1/chat/completions"),
            "groqKey": mask_secret(cfg.get("groqKey", "")),
            "groqModel": cfg.get("groqModel", "llama-3.3-70b-versatile"),
        },
        "tts": {
            "provider": cfg.get("ttsProvider", "sarvam"),
            "url": cfg.get("ttsEndpoint", "https://api.sarvam.ai/text-to-speech"),
            "key": mask_secret(cfg.get("ttsKey", "")),
            "model": cfg.get("ttsModel", "bulbul:v3"),
            "voice": cfg.get("ttsVoice", "priya"),
            "pace": parse_float(cfg.get("ttsPace", 1.0), 1.0),
            "fishUrl": cfg.get("fishEndpoint", "https://api.fish.audio/v1/tts"),
            "fishKey": mask_secret(cfg.get("fishKey", "")),
            "fishModel": cfg.get("fishModel", "s3-pro-free"),
            "fishVoice": cfg.get("fishVoice", "default"),
        },
        "volume": parse_int(cfg.get("speakerVolume", 80), 80),
        "replyLang": cfg.get("replyLang", "auto"),
        "personality": cfg.get("personality", "friendly"),
        "prompt": raw_prompt,
        "customPrompt": raw_prompt,
        "brightness": parse_int(cfg.get("displayBrightness", 75), 75),
        "nightMode": parse_int(cfg.get("nightMode", 1), 1),
        "nightBrightness": parse_int(cfg.get("nightBrightness", 20), 20),
        "circadian": {
            "enabled": bool(cfg.get("circadianSleepEnabled", True)),
            "start": c_start,
            "startMin": c_smin,
            "end": c_end,
            "endMin": c_emin,
            "startStr": format_hm(c_start, c_smin),
            "endStr": format_hm(c_end, c_emin),
            "ecoSleep": bool(cfg.get("ecoSleepEnabled", False)),
        },
        "tzMin": parse_int(cfg.get("tzMin", 330), 330),
        "greetings": {"enabled": bool(cfg.get("greetingsEnabled", False))},
        "hunger": {"enabled": bool(cfg.get("hungerEnabled", True))},
        "soundReactive": {"enabled": bool(cfg.get("soundReactiveEnabled", False))},
        "wakeWord": {
            "enabled": bool(cfg.get("wakeWordEnabled", True)),
            "model": 0,
            "name": "Alexa",
            "cutoff": parse_float(cfg.get("wakeWordCutoff", 0.90), 0.90),
            "gain": parse_float(cfg.get("wakeWordGain", 8.0), 8.0),
            "spike": bool(cfg.get("wakeWordSpike", False)),
        },
        "mic": {
            "slot": parse_int(cfg.get("micSlot", 0), 0),
            "locked": bool(cfg.get("micSlotLocked", False)),
        },
        "rgbLed": {
            "enabled": bool(cfg.get("rgbLedEnabled", True)),
            "brightness": parse_int(cfg.get("rgbLedBrightness", 65), 65),
            "pin": parse_int(cfg.get("rgbLedPin", 48), 48),
        },
        "boredom": {
            "enabled": bool(cfg.get("boredomEnabled", True)),
            "minutes": parse_int(cfg.get("boredomMinutes", 5), 5),
        },
        "weather": {
            "city": cfg.get("weatherCity", "Mumbai"),
            "lat": cfg.get("weatherLat", "19.0760"),
            "lon": cfg.get("weatherLon", "72.8777"),
        },
        "hostname": hostname,
        "host": f"{hostname}.local",
        "faceTweenMs": parse_int(cfg.get("faceTweenMs", 220), 220),
        "maxChatHistory": parse_int(cfg.get("maxChatHistory", 6), 6),
        "sttVad": {
            "trailingMs": parse_int(cfg.get("sttTrailMs", 450), 450),
            "noiseK": parse_float(cfg.get("sttNoiseK", 2.2), 2.2),
            "relK": parse_float(cfg.get("sttRelK", 0.2), 0.2),
            "maxSilenceMs": parse_int(cfg.get("sttMaxSilenceMs", 1200), 1200),
        },
        "apSSID": cfg.get("apSSID", "Kiwi-4A8F"),
        "touch": {
            "topTap": touch_cfg.get("topTap", "pet"),
            "topDbl": touch_cfg.get("topDbl", "clock"),
            "topTpl": touch_cfg.get("topTpl", "skin"),
            "topHld": touch_cfg.get("topHld", "listen"),
            "ltTap": touch_cfg.get("ltTap", "dismiss"),
            "ltDbl": touch_cfg.get("ltDbl", "clock"),
            "ltHld": touch_cfg.get("ltHld", "pet"),
            "rtTap": touch_cfg.get("rtTap", "dismiss"),
            "rtDbl": touch_cfg.get("rtDbl", "weather"),
            "rtHld": touch_cfg.get("rtHld", "pet"),
            "sound": bool(touch_cfg.get("sound", True)),
            "deb": parse_int(touch_cfg.get("deb", 30), 30),
        },
        "skin": cfg.get("currentEyeSkin", cfg.get("skin", "kiwi")),
        "showMouth": bool(cfg.get("showMouth", True)),
        "memory": {
            "name": cfg.get("ownerName", "Rohil"),
            "friends": cfg.get("friends", ""),
            "facts": list(cfg.get("memories", [])),
            "followUp": cfg.get("followUp", ""),
        },
    }


def apply_do_params(params):
    global simulated_logs, mock_timer, mock_hunger, mock_skip_tonight, mock_temp_wake_until
    cfg = load_config()
    cfg_changed = False
    action_desc = "action"
    resp = {"ok": True}

    for k, vals in params.items():
        val = vals[0] if vals else ""
        action_desc = f"{k}={val}"

        if k == "clearlog":
            simulated_logs.clear()
            action_desc = "Logs cleared"
        elif k == "clearcoredump":
            action_desc = "Coredump cleared"
        elif k == "animation":
            cfg["state"] = f"Playing animation #{parse_int(val, 0)}"
            resp["animation"] = parse_int(val, 0)
        elif k == "stopanimation":
            cfg["state"] = "Ready"
            resp["stopped"] = True
        elif k == "dance":
            cfg["emotion"] = "party"
            cfg["state"] = "Dancing! Balle Balle~"
            resp["dancing"] = True
        elif k == "record":
            if val in ("0", "stop", "cancel"):
                cfg["busy"] = False
                cfg["emotion"] = "idle"
                cfg["state"] = "Ready"
                action_desc = "Mic stopped/cancelled"
            else:
                cfg["busy"] = True
                cfg["emotion"] = "listening"
                cfg["state"] = "Listening..."
                action_desc = "Mic listening started"
            cfg_changed = True
        elif k == "ask":
            q = val.strip()
            cfg["question"] = q
            cfg["answer"] = f"Mock Kiwi reply: I heard \"{q}\"!"
            cfg["history"] = parse_int(cfg.get("history", 0), 0) + 1
            cfg["emotion"] = "happy"
            cfg["state"] = "Ready"
            cfg_changed = True
            resp["question"] = cfg["question"]
            resp["answer"] = cfg["answer"]
            resp["history"] = cfg["history"]
        elif k == "e":
            e = val.strip().lower()
            if e in ("clear", "forget"):
                cfg["question"] = ""
                cfg["answer"] = ""
                cfg["history"] = 0
                resp["historyCleared"] = True
            elif e == "wake":
                cfg["sleeping"] = False
                cfg["emotion"] = "idle"
                cfg["state"] = "Ready"
                resp["sleeping"] = False
            elif e in ("clock", "weather"):
                cfg["state"] = f"Showing {e}"
            else:
                cfg["emotion"] = e or "idle"
            cfg_changed = True
        elif k == "banner":
            cfg["state"] = f"Banner: {val}"
            cfg_changed = True
        elif k == "stopbanner":
            cfg["state"] = "Ready"
            cfg_changed = True
        elif k == "pat":
            cfg["emotion"] = "love"
            cfg["state"] = "Petted & Happy!"
            cfg_changed = True
        elif k == "feed":
            mock_hunger = {"status": "satisfied", "sec": 0, "meal": "generic"}
            cfg["emotion"] = "hearts"
            resp["fed"] = True
            cfg_changed = True
        elif k in ("apologize", "reconcile"):
            was_angry = cfg.get("emotion") == "angry" or mock_hunger["status"] == "angry"
            mock_hunger = {"status": "satisfied", "sec": 0, "meal": "generic"}
            cfg["emotion"] = "laughing" if was_angry else cfg.get("emotion", "idle")
            resp["reconciled"] = bool(was_angry)
            cfg_changed = True
        elif k == "hunger":
            meal = val if val in ("breakfast", "lunch", "dinner") else "generic"
            mock_hunger = {"status": "hungry", "sec": 120, "meal": meal}
            cfg["emotion"] = "cute"
            resp["hunger"] = True
            cfg_changed = True
        elif k == "hunger_en":
            en = parse_bool(val)
            cfg["hungerEnabled"] = en
            if not en:
                mock_hunger = {"status": "satisfied", "sec": 0, "meal": "generic"}
            resp["hunger_en"] = en
            cfg_changed = True
        elif k == "timer":
            if val in ("stop", "cancel"):
                mock_timer = {"active": False, "ringing": False, "end_at": 0.0}
                resp["timer"] = False
                resp["sec"] = 0
            else:
                sec = max(1, parse_int(val, 60))
                mock_timer = {"active": True, "ringing": False, "end_at": time.time() + sec}
                resp["timer"] = True
                resp["sec"] = sec
        elif k in ("vol", "volume"):
            v = max(0, min(100, parse_int(val, 80)))
            cfg["speakerVolume"] = v
            resp["volume"] = v
            cfg_changed = True
        elif k == "brightness":
            b = max(5, min(100, parse_int(val, 75)))
            cfg["displayBrightness"] = b
            resp["brightness"] = b
            cfg_changed = True
        elif k == "night_bright":
            nb = max(5, min(100, parse_int(val, 20)))
            cfg["nightBrightness"] = nb
            resp["night_bright"] = nb
            cfg_changed = True
        elif k == "night_mode":
            nm = max(0, min(2, parse_int(val, 1)))
            cfg["nightMode"] = nm
            resp["night_mode"] = nm
            cfg_changed = True
        elif k == "boredom":
            en = parse_bool(val)
            cfg["boredomEnabled"] = en
            resp["boredom"] = en
            cfg_changed = True
        elif k == "boredom_mins":
            bm = max(1, min(120, parse_int(val, 5)))
            cfg["boredomMinutes"] = bm
            resp["boredom_mins"] = bm
            cfg_changed = True
        elif k == "mouth":
            en = parse_bool(val)
            cfg["showMouth"] = en
            resp["mouth"] = en
            cfg_changed = True
        elif k == "skin":
            cfg["currentEyeSkin"] = val
            cfg["skin"] = val
            resp["skin"] = val
            cfg_changed = True
        elif k == "face_tween":
            ft = max(0, min(1000, parse_int(val, 220)))
            cfg["faceTweenMs"] = ft
            resp["face_tween"] = ft
            cfg_changed = True
        elif k == "replang":
            cfg["replyLang"] = val
            resp["replang"] = val
            cfg_changed = True
        elif k == "tts_pace":
            tp = max(0.5, min(2.0, parse_float(val, 1.0)))
            cfg["ttsPace"] = tp
            resp["tts_pace"] = tp
            cfg_changed = True
        elif k == "personality":
            p = val.strip().lower()
            if p not in ("friendly", "funny", "serious", "bakchod", "cute", "custom"):
                p = "friendly"
            cfg["personality"] = p
            resp["personality"] = p
            resp["customPrompt"] = cfg.get("customPrompt", cfg.get("prompt", ""))
            cfg_changed = True
        elif k == "circ_en":
            en = parse_bool(val)
            cfg["circadianSleepEnabled"] = en
            resp["circ_en"] = en
            cfg_changed = True
        elif k == "circ_start":
            if ":" in val:
                hh, mm = val.split(":", 1)
                cfg["circadianSleepStart"] = parse_int(hh, 23) % 24
                cfg["circadianSleepStartMin"] = parse_int(mm, 0) % 60
            else:
                cfg["circadianSleepStart"] = parse_int(val, 23) % 24
            resp["circ_start"] = cfg["circadianSleepStart"]
            resp["circ_smin"] = cfg.get("circadianSleepStartMin", 0)
            resp["startStr"] = format_hm(resp["circ_start"], resp["circ_smin"])
            cfg_changed = True
        elif k == "circ_smin":
            cfg["circadianSleepStartMin"] = parse_int(val, 0) % 60
            resp["circ_smin"] = cfg["circadianSleepStartMin"]
            resp["startStr"] = format_hm(cfg.get("circadianSleepStart", 23), resp["circ_smin"])
            cfg_changed = True
        elif k == "circ_end":
            if ":" in val:
                hh, mm = val.split(":", 1)
                cfg["circadianSleepEnd"] = parse_int(hh, 7) % 24
                cfg["circadianSleepEndMin"] = parse_int(mm, 30) % 60
            else:
                cfg["circadianSleepEnd"] = parse_int(val, 7) % 24
            resp["circ_end"] = cfg["circadianSleepEnd"]
            resp["circ_emin"] = cfg.get("circadianSleepEndMin", 30)
            resp["endStr"] = format_hm(resp["circ_end"], resp["circ_emin"])
            cfg_changed = True
        elif k == "circ_emin":
            cfg["circadianSleepEndMin"] = parse_int(val, 30) % 60
            resp["circ_emin"] = cfg["circadianSleepEndMin"]
            resp["endStr"] = format_hm(cfg.get("circadianSleepEnd", 7), resp["circ_emin"])
            cfg_changed = True
        elif k == "circ_skip":
            mock_skip_tonight = parse_bool(val)
            resp["skip_tonight"] = mock_skip_tonight
        elif k == "temp_wake":
            sec = max(0, parse_int(val, 900))
            mock_temp_wake_until = time.time() + sec if sec > 0 else 0.0
            resp["tempWakeSec"] = sec
        elif k == "eco_sleep":
            en = parse_bool(val)
            cfg["ecoSleepEnabled"] = en
            resp["eco_sleep"] = en
            cfg_changed = True
        elif k == "tz_min":
            tz = parse_int(val, 330)
            cfg["tzMin"] = tz
            resp["tz_min"] = tz
            cfg_changed = True
        elif k == "snooze":
            mins = max(1, parse_int(val, 15))
            cfg["sleeping"] = False
            cfg["emotion"] = "idle"
            cfg["state"] = "Ready"
            mock_temp_wake_until = time.time() + mins * 60
            resp["sleeping"] = False
            resp["tempWakeSec"] = mins * 60
            cfg_changed = True
        elif k == "greet_en":
            en = parse_bool(val)
            cfg["greetingsEnabled"] = en
            resp["greet_en"] = en
            cfg_changed = True
        elif k == "snd_react":
            en = parse_bool(val)
            cfg["soundReactiveEnabled"] = en
            resp["snd_react"] = en
            cfg_changed = True
        elif k == "rgb_en":
            en = parse_bool(val)
            cfg["rgbLedEnabled"] = en
            resp["rgb_en"] = en
            cfg_changed = True
        elif k == "rgb_bright":
            rb = max(0, min(100, parse_int(val, 65)))
            cfg["rgbLedBrightness"] = rb
            resp["rgb_bright"] = rb
            cfg_changed = True
        elif k == "rgb_color":
            clean_hex = val.replace("%23", "").replace("#", "").strip()
            cfg["rgbLedColor"] = "#" + clean_hex
            cfg["rgbLedOverride"] = True
            resp["rgb_color"] = cfg["rgbLedColor"]
            cfg_changed = True
        elif k == "rgb_clear":
            cfg["rgbLedOverride"] = False
            resp["rgb_clear"] = True
            cfg_changed = True
        elif k == "sound":
            s_name = val.strip().lower()
            if s_name == "dance":
                cfg["emotion"] = "party"
                cfg["state"] = "Dancing! Balle Balle~"
            cfg_changed = True
        elif k == "dance":
            cfg["emotion"] = "party"
            cfg["state"] = "Dancing! Balle Balle~"
            cfg_changed = True
        elif k == "ww_en":
            en = parse_bool(val)
            cfg["wakeWordEnabled"] = en
            resp["ww_en"] = en
            cfg_changed = True
        elif k == "ww_model":
            cfg["wakeWordModel"] = 0
            cfg["wakeWordCutoff"] = 0.90
            resp["ww_model"] = 0
            resp["name"] = "Alexa"
            cfg_changed = True
        elif k == "ww_cutoff":
            c = parse_float(val, 0.90)
            cfg["wakeWordCutoff"] = c
            resp["ww_cutoff"] = c
            cfg_changed = True
        elif k == "ww_gain":
            g = parse_float(val, 8.0)
            cfg["wakeWordGain"] = g
            resp["ww_gain"] = g
            cfg_changed = True
        elif k == "ww_spike":
            sp = parse_bool(val)
            cfg["wakeWordSpike"] = sp
            resp["ww_spike"] = sp
            cfg_changed = True
        elif k == "micslot":
            slot = parse_int(val, 0)
            cfg["micSlot"] = slot
            resp["micslot"] = slot
            cfg_changed = True
        elif k == "micslot_lock":
            lk = parse_bool(val)
            cfg["micSlotLocked"] = lk
            resp["micslot_lock"] = lk
            cfg_changed = True
        elif k == "sleep":
            sleeping = (not cfg.get("sleeping", False)) if val == "toggle" else parse_bool(val)
            cfg["sleeping"] = sleeping
            resp["sleeping"] = sleeping
            cfg_changed = True
        elif k == "addmem":
            mems = list(cfg.get("memories", []))
            if val.strip() and len(mems) < 16:
                mems.append(val.strip())
                cfg["memories"] = mems
                cfg_changed = True
        elif k == "delmem":
            mems = list(cfg.get("memories", []))
            idx = parse_int(val, -1)
            if 0 <= idx < len(mems):
                mems.pop(idx)
                cfg["memories"] = mems
                cfg_changed = True
        elif k == "setname":
            cfg["ownerName"] = val
            cfg_changed = True
        elif k == "setfriends":
            cfg["friends"] = val
            cfg_changed = True
        elif k == "clearfollowup":
            cfg["followUp"] = ""
            cfg_changed = True
        elif k == "clearmem":
            cfg["ownerName"] = ""
            cfg["friends"] = ""
            cfg["memories"] = []
            cfg["followUp"] = ""
            cfg_changed = True

    if cfg_changed:
        save_config(cfg)
    simulated_logs.append(f"[ACTION] Live parameter update: {action_desc}")
    resp["action"] = action_desc
    return resp


class DevPortalHandler(BaseHTTPRequestHandler):
    def send_json(self, status, payload):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(json.dumps(payload).encode("utf-8"))

    def do_OPTIONS(self):
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "*")
        self.end_headers()

    def proxy_to_robot(self, path, method="GET", body=None, headers=None):
        global proxy_robot_ip
        if not proxy_robot_ip:
            return None
        url = f"http://{proxy_robot_ip}{path}"
        try:
            req = urllib.request.Request(url, data=body, method=method)
            if headers:
                for k, v in headers.items():
                    if k.lower() not in ("host", "content-length", "origin", "referer"):
                        req.add_header(k, v)
            req.add_header("Origin", f"http://{proxy_robot_ip}")
            with urllib.request.urlopen(req, timeout=8.0) as resp:
                resp_data = resp.read()
                return resp.status, resp.headers.get("Content-Type", "application/json"), resp_data
        except urllib.error.HTTPError as e:
            return e.code, e.headers.get("Content-Type", "application/json"), e.read()
        except Exception as e:
            err = json.dumps({"error": f"Proxy request to {url} failed: {e}", "proxy_ip": proxy_robot_ip})
            return 502, "application/json", err.encode("utf-8")

    def do_GET(self):
        global proxy_robot_ip, simulated_logs, log_counter
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)

        # Dev endpoint
        if path == "/api/dev/status":
            self.send_json(200, {
                "mode": "proxy" if proxy_robot_ip else "mock",
                "proxy_robot_ip": proxy_robot_ip,
            })
            return

        # Proxy GET routes when hardware target is configured
        if proxy_robot_ip and path in GET_PROXY_ROUTES:
            res = self.proxy_to_robot(self.path, method="GET", headers=dict(self.headers))
            if res:
                status, ctype, data = res
                self.send_response(status)
                self.send_header("Content-Type", ctype)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.end_headers()
                self.wfile.write(data)
                return

        # Apple Touch Icon & Favicon
        if path in ("/apple-touch-icon.png", "/apple-touch-icon-precomposed.png", "/favicon.ico"):
            icon_path = os.path.join(DEV_DIR, "apple-touch-icon.png")
            if not os.path.exists(icon_path):
                icon_path = os.path.join(WORKSPACE, "apple-touch-icon.png")
            if os.path.exists(icon_path):
                with open(icon_path, "rb") as f:
                    icon_data = f.read()
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Cache-Control", "public, max-age=86400")
                self.end_headers()
                self.wfile.write(icon_data)
                return

        if path == "/manifest.json":
            self.send_response(200)
            self.send_header("Content-Type", "application/manifest+json")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            manifest = {
                "name": "Kiwi Robot",
                "short_name": "Kiwi",
                "start_url": "/",
                "display": "standalone",
                "background_color": "#0e1015",
                "theme_color": "#0e1015",
                "icons": [{
                    "src": "/apple-touch-icon.png?v=white",
                    "sizes": "180x180",
                    "type": "image/png",
                    "purpose": "any maskable",
                }],
            }
            self.wfile.write(json.dumps(manifest).encode("utf-8"))
            return

        # Web pages (Unified React SPA)
        if path in ("/", "/index.html", "/faces", "/wiring", "/update"):
            status_code, html = get_react_dashboard_html()
            if status_code == 200 and "</body>" in html:
                html = html.replace("</body>", DEV_BAR_HTML + "</body>")
            self.send_response(status_code)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(html.encode("utf-8"))
            return

        # Mock API: /status (Fast Telemetry)
        if path == "/status":
            cfg_curr = load_config()
            include_logs = ("logs" in query or query.get("logs") == ["1"])
            self.send_json(200, build_status_payload(cfg_curr, include_logs=include_logs))
            return

        # Mock API: /logs
        if path == "/logs":
            self.send_json(200, simulated_logs)
            return

        # Mock API: /ota/status
        if path == "/ota/status":
            self.send_json(200, compute_ota_status())
            return

        # Mock API: /csrf
        if path == "/csrf":
            self.send_json(200, {"csrf": MOCK_CSRF_TOKEN})
            return

        # Mock API: /config (masked secrets + nested firmware parity)
        if path == "/config":
            cfg = load_config()
            self.send_json(200, build_config_payload(cfg))
            return

        # Mock API: /scan
        if path == "/scan":
            nets = [
                {"ssid": "MyHome_WiFi_5G", "rssi": -48, "secure": True},
                {"ssid": "LivingRoom_2.4G", "rssi": -62, "secure": True},
                {"ssid": "Neighbor_IoT", "rssi": -81, "secure": True},
                {"ssid": "Open_Guest_WiFi", "rssi": -88, "secure": False},
            ]
            self.send_json(200, nets)
            return

        # Mock API: /do (GET)
        if path == "/do":
            self.send_json(200, apply_do_params(query))
            return

        # Mock API: /animations
        if path == "/animations":
            anims = [
                {"id": "blink", "name": "Blink", "frames": 12},
                {"id": "wink", "name": "Wink", "frames": 16},
                {"id": "happy", "name": "Happy", "frames": 24},
                {"id": "hearts", "name": "Love Hearts", "frames": 20},
            ]
            self.send_json(200, anims)
            return

        self.send_response(404)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(b"404 Not Found")

    def do_POST(self):
        global proxy_robot_ip, mock_ota
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        length = parse_int(self.headers.get("Content-Length", 0), 0)
        body = self.rfile.read(length) if length > 0 else b""

        # Dev set robot IP
        if path == "/api/dev/set_robot":
            try:
                data = json.loads(body.decode("utf-8"))
                ip = data.get("ip", "").strip()
                proxy_robot_ip = ip if ip else None
                print(f"[DEV] Proxy target set to: {proxy_robot_ip or 'None (Mock Mode)'}")
                self.send_json(200, {"ok": True, "proxy_robot_ip": proxy_robot_ip})
            except Exception as e:
                self.send_json(400, {"ok": False, "error": str(e)})
            return

        # Dev sync to C++
        if path == "/api/dev/sync":
            try:
                import sync_react_to_cpp
                ok = sync_react_to_cpp.sync_react_to_cpp()
                if not ok:
                    self.send_json(500, {"ok": False, "error": "React build/sync returned non-zero status"})
                    return
                self.send_json(200, {"ok": True})
            except Exception as e:
                self.send_json(500, {"ok": False, "error": str(e)})
            return

        # Forward POST to robot if in proxy mode
        if proxy_robot_ip and path in POST_PROXY_ROUTES:
            res = self.proxy_to_robot(self.path, method="POST", body=body, headers=dict(self.headers))
            if res:
                status, ctype, data = res
                self.send_response(status)
                self.send_header("Content-Type", ctype)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.end_headers()
                self.wfile.write(data)
                return

        # Mock /do POST handler (combines URL query and form-urlencoded body)
        if path == "/do":
            combined = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
            ctype = self.headers.get("Content-Type", "")
            if "application/x-www-form-urlencoded" in ctype or (body and b"=" in body):
                form_params = urllib.parse.parse_qs(body.decode("utf-8", errors="ignore"), keep_blank_values=True)
                combined.update(form_params)
            self.send_json(200, apply_do_params(combined))
            return

        # Mock /ota/install handler
        if path == "/ota/install":
            raw_text = body.decode("utf-8", errors="ignore").strip()
            ctype = self.headers.get("Content-Type", "")
            url = "https://github.com/krishh-9085/kiwi/releases/latest/download/KIWI_V1.2.bin"
            if "application/json" in ctype or raw_text.startswith("{"):
                if raw_text:
                    try:
                        payload = json.loads(raw_text)
                        if not isinstance(payload, dict):
                            raise ValueError("Expected JSON object")
                        if "url" in payload:
                            if not isinstance(payload["url"], str) or not payload["url"].strip():
                                raise ValueError("Invalid URL")
                            url = payload["url"].strip()
                    except Exception as e:
                        self.send_json(400, {"ok": False, "error": f"Invalid JSON body: {e}"})
                        return
            else:
                form_params = urllib.parse.parse_qs(raw_text, keep_blank_values=True)
                if "url" in form_params:
                    url = (form_params.get("url") or [""])[0].strip()
            if not url.startswith("https://"):
                self.send_json(400, {"ok": False, "error": "OTA URL must start with https://"})
                return
            mock_ota = {
                "state": "starting",
                "started_at": time.time(),
                "bytes_total": 1824512,
                "error": "",
            }
            self.send_json(200, {"ok": True, "message": "OTA update initiated (mock mode)"})
            return

        # Mock /ota/rollback handler
        if path == "/ota/rollback":
            self.send_json(400, {"ok": False, "error": "Rollback requires dual ESP32 OTA hardware partitions."})
            return

        # Mock /update manual binary upload handler
        if path == "/update":
            if len(body) < 4096:
                self.send_response(400)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.end_headers()
                self.wfile.write(b"Firmware binary too small (<4KB)")
                return
            simulated_logs.append(f"[OTA] Mock manual firmware upload received ({len(body)} bytes)")
            self.send_response(200)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(b"OK")
            return

        # Mock /animation-upload handler
        if path == "/animation-upload":
            simulated_logs.append(f"[ANIM] Mock custom animation upload ({len(body)} bytes)")
            self.send_json(200, {"ok": True})
            return

        # Mock /save form/JSON handler
        if path == "/save":
            wifi_changed = False
            try:
                cfg = load_config()
                old_ssid = cfg.get("wifiSSID") or cfg.get("ssid") or ""
                old_pass = cfg.get("wifiPassword") if cfg.get("wifiPassword") is not None else cfg.get("pass", "")
                content_type = self.headers.get("Content-Type", "")
                if "application/json" in content_type:
                    params = json.loads(body.decode("utf-8"))
                    for k, v in params.items():
                        cfg[k] = v
                else:
                    form_params = urllib.parse.parse_qs(body.decode("utf-8", errors="ignore"), keep_blank_values=True)
                    if form_params.get("facts_present", ["0"])[0] == "1":
                        cfg["memories"] = form_params.get("facts[]", [])

                    touch_cfg = cfg.get("touch") if isinstance(cfg.get("touch"), dict) else {}

                    for k, vals in form_params.items():
                        val = vals[0] if vals else ""
                        if k == "vol":
                            cfg["speakerVolume"] = parse_int(val, cfg.get("speakerVolume", 80))
                        elif k in ("disp_bright", "bright"):
                            cfg["displayBrightness"] = parse_int(val, cfg.get("displayBrightness", 75))
                        elif k == "night_bright":
                            cfg["nightBrightness"] = parse_int(val, cfg.get("nightBrightness", 20))
                        elif k == "night_mode":
                            cfg["nightMode"] = parse_int(val, cfg.get("nightMode", 1))
                        elif k == "personality":
                            cfg["personality"] = val
                        elif k == "prompt":
                            if cfg.get("personality", "friendly") == "custom":
                                cfg["systemPrompt"] = val
                                cfg["prompt"] = val
                                cfg["customPrompt"] = val
                        elif k in ("owner", "mem_name"):
                            cfg["ownerName"] = val
                        elif k == "mem_friends":
                            cfg["friends"] = val
                        elif k == "ssid":
                            clean_ssid = val.strip()
                            if clean_ssid != old_ssid:
                                wifi_changed = True
                            cfg["wifiSSID"] = clean_ssid
                            cfg["ssid"] = clean_ssid
                        elif k == "pass":
                            if val and not is_masked_secret(val):
                                if val != old_pass:
                                    wifi_changed = True
                                cfg["wifiPassword"] = val
                                cfg["pass"] = val
                        elif k == "pass_clear" and val == "1":
                            if old_pass:
                                wifi_changed = True
                            cfg["wifiPassword"] = ""
                            cfg["pass"] = ""
                        elif k == "ap_pass" and val and not is_masked_secret(val):
                            cfg["apPass"] = val
                        elif k in ("stt_prov", "sttprovider"):
                            cfg["sttProvider"] = val
                        elif k in ("stt_lang", "sttlang"):
                            cfg["sttLang"] = val
                        elif k == "stturl":
                            cfg["sttEndpoint"] = val
                        elif k == "sttmodel":
                            cfg["sttModel"] = val
                        elif k == "groqstturl":
                            cfg["groqSttEndpoint"] = val
                        elif k == "groqsttmodel":
                            cfg["groqSttModel"] = val
                        elif k == "sttkey" and val and not is_masked_secret(val):
                            cfg["sttKey"] = val
                        elif k == "groqsttkey" and val and not is_masked_secret(val):
                            cfg["groqSttKey"] = val
                        elif k in ("llm_prov", "llmprovider"):
                            cfg["llmProvider"] = val
                        elif k == "llmurl":
                            cfg["llmEndpoint"] = val
                        elif k == "llmmodel":
                            cfg["llmModel"] = val
                        elif k == "groqurl":
                            cfg["groqEndpoint"] = val
                        elif k == "groqmodel":
                            cfg["groqModel"] = val
                        elif k == "replang":
                            cfg["replyLang"] = val
                        elif k in ("tts_prov", "ttsprovider"):
                            cfg["ttsProvider"] = val
                        elif k == "ttsurl":
                            cfg["ttsEndpoint"] = val
                        elif k == "ttsmodel":
                            cfg["ttsModel"] = val
                        elif k == "ttsvoice":
                            cfg["ttsVoice"] = val
                        elif k == "tts_pace":
                            cfg["ttsPace"] = parse_float(val, 1.0)
                        elif k == "fishurl":
                            cfg["fishEndpoint"] = val
                        elif k == "fishmodel":
                            cfg["fishModel"] = val
                        elif k == "fishvoice":
                            cfg["fishVoice"] = val
                        elif k == "llmkey" and val and not is_masked_secret(val):
                            cfg["llmKey"] = val
                        elif k == "groqkey" and val and not is_masked_secret(val):
                            cfg["groqKey"] = val
                        elif k == "ttskey" and val and not is_masked_secret(val):
                            cfg["ttsKey"] = val
                        elif k == "fishkey" and val and not is_masked_secret(val):
                            cfg["fishKey"] = val
                        elif k == "stt_trail_ms":
                            cfg["sttTrailMs"] = parse_int(val, 450)
                        elif k == "stt_noise_k":
                            cfg["sttNoiseK"] = parse_float(val, 2.2)
                        elif k == "stt_rel_k":
                            cfg["sttRelK"] = parse_float(val, 0.2)
                        elif k == "stt_max_sil":
                            cfg["sttMaxSilenceMs"] = parse_int(val, 1200)
                        elif k == "ww_en":
                            cfg["wakeWordEnabled"] = parse_bool(val)
                        elif k == "ww_model":
                            cfg["wakeWordModel"] = 0
                        elif k == "ww_cutoff":
                            cfg["wakeWordCutoff"] = parse_float(val, 0.90)
                        elif k == "ww_gain":
                            cfg["wakeWordGain"] = parse_float(val, 8.0)
                        elif k == "ww_spike":
                            cfg["wakeWordSpike"] = parse_bool(val)
                        elif k == "micslot":
                            cfg["micSlot"] = parse_int(val, 0)
                        elif k == "micslot_lock":
                            cfg["micSlotLocked"] = parse_bool(val)
                        elif k == "face_tween":
                            cfg["faceTweenMs"] = parse_int(val, 220)
                        elif k == "chat_hist":
                            cfg["maxChatHistory"] = max(1, min(8, parse_int(val, 4)))
                        elif k == "skin":
                            cfg["currentEyeSkin"] = val
                            cfg["skin"] = val
                        elif k == "wthr_city":
                            cfg["weatherCity"] = val
                        elif k == "wthr_lat":
                            cfg["weatherLat"] = val
                        elif k == "wthr_lon":
                            cfg["weatherLon"] = val
                        elif k == "eco_sleep":
                            cfg["ecoSleepEnabled"] = parse_bool(val)
                        elif k == "tz_min":
                            cfg["tzMin"] = parse_int(val, 330)
                        elif k == "hunger_en":
                            cfg["hungerEnabled"] = parse_bool(val)
                        elif k == "boredom":
                            cfg["boredomEnabled"] = parse_bool(val)
                        elif k == "boredom_mins":
                            cfg["boredomMinutes"] = max(1, min(60, parse_int(val, 5)))
                        elif k == "rgb_en":
                            cfg["rgbLedEnabled"] = parse_bool(val)
                        elif k == "rgb_bright":
                            cfg["rgbLedBrightness"] = max(0, min(100, parse_int(val, 65)))
                        elif k == "circ_start":
                            cfg["circStart"] = parse_int(val, 23)
                        elif k == "circ_smin":
                            cfg["circStartMin"] = parse_int(val, 0)
                        elif k == "circ_end":
                            cfg["circEnd"] = parse_int(val, 7)
                        elif k == "circ_emin":
                            cfg["circEndMin"] = parse_int(val, 0)
                        elif k == "tch_snd":
                            touch_cfg["sound"] = parse_bool(val)
                        elif k == "tch_deb":
                            touch_cfg["deb"] = parse_int(val, 30)
                        elif k == "act_top_tap":
                            touch_cfg["topTap"] = val
                        elif k == "act_top_dbl":
                            touch_cfg["topDbl"] = val
                        elif k == "act_top_tpl":
                            touch_cfg["topTpl"] = val
                        elif k == "act_top_hld":
                            touch_cfg["topHld"] = val
                        elif k == "act_lt_tap":
                            touch_cfg["ltTap"] = val
                        elif k == "act_lt_dbl":
                            touch_cfg["ltDbl"] = val
                        elif k == "act_lt_hld":
                            touch_cfg["ltHld"] = val
                        elif k == "act_rt_tap":
                            touch_cfg["rtTap"] = val
                        elif k == "act_rt_dbl":
                            touch_cfg["rtDbl"] = val
                        elif k == "act_rt_hld":
                            touch_cfg["rtHld"] = val
                        elif k == "snd_react":
                            cfg["soundReactiveEnabled"] = parse_bool(val)
                        elif k == "greet_en":
                            cfg["greetingsEnabled"] = parse_bool(val)
                        elif k == "circ_en":
                            cfg["circadianSleepEnabled"] = parse_bool(val)
                        elif k == "hostname":
                            cfg["hostname"] = val or "kiwi"
                    cfg["touch"] = touch_cfg
                save_config(cfg)
                simulated_logs.append("[CONFIG] Settings updated and saved to mock_config.json")
            except Exception as e:
                print(f"[SAVE] Error parsing config form: {e}")
                self.send_json(400, {"ok": False, "error": str(e)})
                return

            self.send_json(200, {
                "ok": True,
                "reboot": wifi_changed,
                "message": "Wi-Fi changed; simulating reboot..." if wifi_changed else "Settings saved and applied live (mock mode)!",
            })
            return

        self.send_response(404)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()


def main():
    global proxy_robot_ip
    parser = argparse.ArgumentParser(description="Kiwi Robot UI Local Dev Server")
    parser.add_argument("--port", type=int, default=8080, help="Port to serve UI & Mock API (default: 8080)")
    parser.add_argument("--robot", type=str, default="", help="Robot IP to proxy API requests to live ESP32")
    parser.add_argument("--no-open", action="store_true", help="Do not open browser automatically")
    args = parser.parse_args()

    if args.robot:
        proxy_robot_ip = args.robot.strip()
        print(f"🤖 Proxying API calls to live ESP32 at: http://{proxy_robot_ip}")
    else:
        print("🟢 Running in Local Mock Mode (no hardware needed)")

    server_address = ("127.0.0.1", args.port)
    httpd = HTTPServer(server_address, DevPortalHandler)
    url = f"http://localhost:{args.port}"
    print("\n=======================================================")
    print("   KIWI ROBOT REACT UI MOCK DEV SERVER RUNNING!")
    print(f"   URL: {url}")
    print(f"   - Mock API & Proxy:   http://localhost:{args.port}")
    print("   - React HMR Dev:      http://localhost:5173 (npm run dev)")
    print("   - React Singlefile:   react_ui/dist/index.html")
    print("   - Click '💾 Sync to C++' to export bundle to firmware")
    print("=======================================================\n")

    if not args.no_open:
        try:
            webbrowser.open(url)
        except Exception:
            pass

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping dev server...")
        httpd.server_close()


if __name__ == "__main__":
    main()
