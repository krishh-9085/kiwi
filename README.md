# MyRobot (Kiwi) — ESP32-S3 Modular AI Desk Companion

**Kiwi** is an expressive, autonomous AI desk companion robot built on the **ESP32-S3** dual-core processor. It features a 1.3" 128x64 SH1106 OLED vector face (with 0.96" SSD1306 compile-time support), an I2S digital microphone (INMP441), an I2S Class-D amplifier (MAX98357A) driving an **8-ohm 2W** speaker with crisp-voice DSP, an onboard WS2812 RGB LED (GPIO48), USB HID host PC control, and capacitive touch control.

Kiwi combines local offline neural wake word detection (`Hey Kiwi` + `Alexa`), dual-core FreeRTOS rendering, a **continuous 2D mood vector + spring-damper animation engine**, NVS-persistent alarms and recurring reminders, an interactive Tamagotchi-style pet hunger system, cloud speech-to-text, multi-provider LLM reasoning (Groq, Google Gemini), gapless multi-chunk streaming text-to-speech (Sarvam, Gemini TTS, Fish Audio), and live integrations for **Weather**, **Gmail alerts**, and **Laptop Music Relay**.

- **Firmware Version:** `v2.0` (`FIRMWARE_VERSION` in [CoreConfig.h](src/config/CoreConfig.h#L9))
- **Hardware Platform:** ESP32-S3 (Dual-Core Xtensa LX7 @ 240 MHz, 4 MB Flash configured / 2 MB Quad PSRAM)
- **Web UI Platform:** Modern Single-Page App (React 19 / Preact compat + Vite + Lucide Icons) embedded in PROGMEM Gzip ([dashboard_html_gz.h](src/web/dashboard_html_gz.h))
- **Build System:** PlatformIO (`default_envs = esp32s3`, `-Os` size optimization)

---

## Status and Known Limitations

Please review these items before configuring or flashing:

1. **Microcontroller Platform:** The active firmware targets **ESP32-S3** (`esp32-s3-devkitc-1` / ESP32-S3 Super Mini), **not** ESP32-C3. Pin assignments, PSRAM allocation, I2S clock routing, USB HID, and dual-core tasks reflect the ESP32-S3 hardware.
2. **Flash & Partition Layout:** 4 MB Flash partition scheme ([partitions.csv](partitions.csv)) with two `1.93 MB` OTA app partitions (`app0` / `app1` at `0x1F0000` each).
3. **OLED Display Driver:** Configured for a **1.3" SH1106** I2C OLED by default (`OLED_DRIVER_SH1106 = 1`, column offset `2`, `400 kHz` I2C clock). Set `-DOLED_DRIVER_SH1106=0` in `platformio.ini` for `0.96"` SSD1306 panels (`800 kHz`).
4. **Build Path:** PlatformIO is required. The Arduino IDE is **not supported** because the codebase is structured into modular domain folders under `src/`.
5. **Wi-Fi Modem Sleep:** Wi-Fi modem sleep stays disabled while connected (`WiFi.setSleep(false)`) to keep the Web Portal snappy and TLS latency low. Power saving is handled via optional idle dimming (`idle_dim`), Circadian Sleep, CPU frequency scaling (`80 MHz` idle), Light Sleep, and Deep Sleep.

---

## Hardware Pinout & Wiring (ESP32-S3)

Configured in [HardwareConfig.h](src/config/HardwareConfig.h#L4-L14):

| Peripheral | Signal | ESP32-S3 Pin | Notes |
| :--- | :--- | :--- | :--- |
| **OLED Display** (1.3" SH1106, `0x3C`) | `SDA` | `GPIO2` | 400 kHz I2C clock (`800 kHz` for SSD1306) |
| **OLED Display** (1.3" SH1106, `0x3C`) | `SCL` | `GPIO3` | 400 kHz I2C clock (`800 kHz` for SSD1306) |
| **Touch Sensor (Top Primary)** | `SIG` | `GPIO12` | RTC GPIO (single-sensor mode; wakes ESP32-S3 from deep sleep) |
| **INMP441 Microphone** | `SD` | `GPIO13` | I2S Serial Data input |
| **MAX98357A Amplifier** | `DIN` | `GPIO1` | I2S Serial Data output |
| **I2S Shared Bus** | `BCLK` | `GPIO43` | I2S Bit Clock (shared between mic & amp) |
| **I2S Shared Bus** | `WS` | `GPIO44` | I2S Word Select / LRCLK (shared) |
| **Onboard RGB LED** | `DATA` | `GPIO48` | Built-in WS2812 addressable NeoPixel |

### Audio & PSRAM Specifications
- **Sample Rate:** `16,000 Hz` (16 kHz mono WAV / 32-bit Philips I2S stereo frames) — matches MicroWakeWord model training.
- **Recording Buffer:** 15-second maximum capture window (`RECORD_SECONDS 15`) stored in PSRAM with adaptive energy/SNR endpointer (`sttTrailingMs = 1400`, `sttMaxSilenceMs = 2600`).
- **Microphone Digital Gain:** `6.5x` (`MIC_GAIN 6.5f`) with auto left/right channel detection and NVS flash caching.
- **Speaker Crisp-Voice DSP (`SPEAKER_COIN_8OHM_1W 1`):** `420 Hz` high-pass filter, `+2.5 dB @ 1.2 kHz` vocal loudness peak, `+4.5 dB @ 3.0 kHz` clarity presence, and `6.5 kHz` low-pass filter calibrated for **8-ohm 2W** (`20x30x5.5mm`) speakers (`SPEAKER_MAX_GAIN = 3.60f` with soft-knee limiter), or `2.6x` (+8.3 dB) flat mode for 4-ohm 3W drivers.
- **PSRAM Offload (`PsramUtils.h`):** mbedTLS dynamic allocations (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=1`), 16-turn chat memory, async 448 KB PCM turn ring buffer, 0 ms last-reply replay buffer, and multi-provider AI failover buffers run in PSRAM to preserve internal SRAM.
- **Default Volume:** `70%` (0–100% scale).

---

## Key Features

### 1. Dual-Core FreeRTOS Multithreading
- **Core 0 — Display & Lighting Engine:** Dedicated task ([FaceEngine.cpp](src/face/FaceEngine.cpp)) drives OLED frame updates (active 40 FPS / idle 20 FPS on 800 kHz I2C, or 30/15 FPS on 400 kHz SH1106), 180 ms curtain wipe screen transitions, continuous mood stepping, and WS2812 RGB LED mood blending without stalling Core 1.
- **Core 0 — Wake Word Background Worker:** Runs TFLite Micro audio feature extraction and streaming inference continuously in parallel.
- **Core 1 — Robot Logic, Reminders & Networking:** Handles main loop execution, Wi-Fi STA/SoftAP, Web Portal REST APIs, Keep-Alive TLS connections, STT/LLM/TTS cloud pipelines, background TTS chunk prefetching, weather/Gmail polling, music relay, USB HID, persistent alarms, and touch state machines.

### 2. Local Neural Wake Word Engine (MicroWakeWord v2)
- **Offline Dual-Model Detection:** Runs on-device via TensorFlow Lite Micro and `ESPMicroSpeechFeatures`.
  - **`Hey Kiwi` *(index `1`, default)*:** Custom trained TFLite model (`57,984` bytes, default `probability_cutoff: 0.86`). Training notebook ([Hey_kiwi.ipynb](Hey_kiwi.ipynb)) and exported assets (`assets/models/hey_kiwi.*`) are included.
  - **`Alexa` *(index `0`)*:** Standard MixedNet model (`55,856` bytes).
- **Live Controls:** Switch models or tune cutoff/gain/spike trigger anytime without rebooting from the Web Portal or Serial CLI (`ww model 1`, `ww cutoff 0.86`).
- **Phantom Trigger Guard:** Full interpreter state reset after TTS playback, PCAN frontend prime, post-TTS wake suppress window, and RX DMA drain eliminate false self-triggers after Kiwi stops speaking.

### 3. Onboard WS2812 RGB LED (GPIO 48)
- **Mood-Blended State Syncing:** Syncs LED tints dynamically to Kiwi's active emotion even during speech, alongside state pulses for *Listening* (Cyan), *Thinking* (Purple), *Happy* (Gold), *Sad* (Blue), *Angry* (Crimson), and *Sleeping* (Dim Indigo).
- **Live Web Color Override:** Pick any static hex color via the Web Console (`/do?rgb_color=#RRGGBB`) or return to autonomous emotion syncing (`/do?rgb_clear=1`).

### 4. OLED Vector Face, Continuous Mood & Spring-Damper Animation
- **31 Emotion States & 10 Pet Moods:** Expressive faces including dedicated corner badges/overlays (bouncing `?`, anime anger cross-vein, star sparkles, Wayfarer sunglasses on `Cool`, alternating microphone on `Singing`, `Dizzy`/`Dead`, and **6 rotating `Thinking` sub-styles**). All public `setEmotion(Emotion)` / `triggerEmotionByName()` APIs remain 100% backward-compatible.
- **Continuous Mood Vector (`MoodState`):** Tracks a thread-safe 2D `(valence, arousal)` mood vector (`[-1..1]`, `[0..1]`) with spring convergence, inactivity decay toward neutral `(0.0, 0.3)`, 5-bucket hysteresis (`calm`, `happy`, `excited`, `sad`, `angry` with `0.60/0.45` enter/exit thresholds) to prevent mood flipping, and fused inputs from touch, petting, circadian time-of-day, and weather.
- **Spring-Damper Physics & Anticipation (`SpringValue`):** Replaces fixed-step smoothing (`USE_SPRING_FACE_ANIM 1`) with per-parameter spring-damper physics (fast springs for eyelids/gaze, slower springs for cheeks/blush/mouth/tilt) with post-step bounds clamping, plus 95 ms opposite-direction anticipation and ~5–10% elastic follow-through on major expressions.
- **Organic Micro-Movement (`Noise1D`):** Uses lightweight Flash-LUT 1D Perlin-style gradient noise (`0.2–0.5 Hz`) for natural gaze drift, head tilt, and eyelid breathing, along with `0.70–1.00` per-expression intensity variation and coordinated blink/gaze/mood-blended `LipSyncFrame` mouth amplitudes.
- **Curated Procedural Eye Skins (`SKIN_COUNT = 2`):**
  1. `Kiwi` *(Default Flagship, `SKIN_KIWI`)*: Cute rectangular desk-buddy proportions, rounded lower corners, 3D foreshortened parallax pupil, dynamic pupil dilation, and specular catchlight.
  2. `EMO-style` (`SKIN_EMO`): Large rounded-rectangular eyes with expressive procedural eyelids and no pupils.
- **Living-Pet Idle Cameos (`8` Scenes):** Autonomous and voice-triggered mini-scenes (`Chai Sip`, `Cookie Munch`, `Sneeze`, `Bubblegum Pop`, `Reading Book`, `Lo-Fi Vibe`, `Cozy Stretch`, `Whistle`) with custom sprites and synthesized audio.
- **Organic Idle Scheduler & Reduced Motion:** Log-normal blink timing modulated by speaking/thinking/listening state and arousal, weighted idle mood rotation with 3-slot cooldown, desk sighs/yawns, active-user night droop ramp, and an optional **Reduced Motion** toggle (`red_mot`).
- **Auxiliary Screens & Smooth Curtain Transitions:** 180 ms top-to-bottom curtain wipe switching between Face, large centered 12-hour **Clock**, live **Weather** card, **Email Alert** card, ringing **Reminder Alert** card, and **Marquee** banner.

### 5. Persistent Voice & Water Reminders (`ReminderService`)
- **NVS-Backed Persistence:** Stores up to **`MAX_REMINDERS = 6`** reminders across reboots in NVS flash (`kiwi_rem`).
- **3 Reminder Types:**
  - **Wall-Clock Alarm:** *"Kiwi, 8 baje gym yaad dilana"* (`[ACTION: reminder 20:00 Gym]`)
  - **One-Shot Countdown:** *"20 minute baad call yaad dilana"* (`[ACTION: reminder +1200 Call]`)
  - **Recurring Interval (e.g., Water Reminder):** *"Har 10 minute me paani peena yaad dilana"* (`[ACTION: reminder *600 Paani peena]`), auto-reschedules after each ring.
- **LLM Awareness & Web UI Control:** Active reminders are injected live into the AI context (`[ACTIVE REMINDERS: ...]`) and can be managed directly from the Web Portal.

### 6. Interactive Tamagotchi Pet Hunger & Progressive Bonding
- **Meal Schedule:** Breakfast (`8:30–9:30 AM`), Lunch (`1:00–2:00 PM`), Dinner (`8:00–9:00 PM`), with silent Night Quiet Hours (`10:00 PM–7:00 AM`).
- **Progressive Petting Bond:** Repeated taps within 10 seconds escalate reactions (*Sparkle/Happy → Giggle + Blush → Cuddle + Hearts*), while 4 rapid taps trigger playful *"pet me gudgudi"* laughter.
- **Hunger Deadline & Reconciliation:** If ignored past the hunger deadline, Kiwi enters `HUNGER_ANGRY` until fed/apologized via top hold, voice (*"feed kiwi"*, *"sorry kiwi"*), or Web Portal.

### 7. Cloud AI, Gapless Streaming & Integrations
- **Speech-to-Text (STT):**
  - Sarvam AI `saaras:v4` (default, `hi`, `en`, or `auto`) and Groq Whisper `whisper-large-v3` with HTTP Keep-Alive and PSRAM cross-provider failover.
- **Large Language Model (LLM):**
  - Groq Cloud (`openai/gpt-oss-120b` default) & Google Gemini (`gemini-3.5-flash-lite`, `gemini-2.5-flash`) with automatic failover, `3072` max output tokens (`LLM_MAX_TOKENS`), and 4-second soft follow-up listening (`followUpOnQuestion`) when Kiwi's reply ends with `?`.
  - Injects live NTP time (`[CLOCK: ...]`), synced local weather (`[WEATHER: ...]`), and saved reminders (`[ACTIVE REMINDERS: ...]`).
  - **5 Polished Personalities + Custom Mode:** `Friendly`, `Funny`, `Serious`, `Savage`, `Cute`, and `Custom`.
- **Text-to-Speech (TTS):**
  - **Sarvam AI** `bulbul:v3` / `v4` (default `priya`, adjustable `0.75x–1.35x` pace modulated by mood prosody `0.90–1.15x`), **Google Gemini TTS** (`gemini-3.8-flash-lite-tts`, default voice `Puck`), and **Fish Audio** `s2.1-pro-free` (inline emotion cues synced to OLED expressions).
  - **Gapless Multi-Chunk Playback + 0 ms Replay:** Persistent TLS Keep-Alive plus background **PSRAM async PCM ring** (`ttsTurnStreamBegin`) and **0 ms last-reply replay** (`playLastTtsReplay`), with automatic cross-provider failover.
- **Gmail Bridge (`EmailService`):** Polls a Google Apps Script Web App (`emailBridgeUrl`) for unread/latest emails, displays an OLED Email Card, and optionally reads alerts aloud.
- **Laptop Music Relay (`MusicStreamService`):** Streams audio tracks from a configured laptop relay bridge (`musicBridgeUrl`) via voice or `[ACTION: music <song>]`.
- **Host PC USB HID Control (`KiwiUsbHid`):** Controls a USB-connected laptop/PC (sleep, wake, lock, play/pause, next, prev, mute, volume up/down) via TinyUSB HID.
- **Persistent Memory & History:** Up to **16 diary facts** in NVS flash + up to **16 conversation turns** in PSRAM (`4` without PSRAM).

### 8. LLM Tool Actions (`[ACTION: ...]`)
The LLM can trigger validated local actions per turn (stripped from speech output):

| Action Command | Example Tag | Description |
| :--- | :--- | :--- |
| `volume` | `[ACTION: volume 80]` | Adjusts speaker volume (0–100%) |
| `skin` | `[ACTION: skin emo]` | Switches eye skin (`kiwi`, `emo`) |
| `emotion` | `[ACTION: emotion cool]` or `[ACTION: emotion happy:0.4]` | Displays any expressive emotion face with optional `0..1` intensity |
| `light` | `[ACTION: light cyan]` | Controls onboard RGB LED (`on/off/auto/color/0-100`) |
| `personality` | `[ACTION: personality savage]` | Switches active personality (`friendly`, `funny`, `serious`, `savage`, `cute`) |
| `reminder` | `[ACTION: reminder *600 Paani]` | Sets wall-clock (`HH:MM`), countdown (`+SECS`), recurring (`*SECS`), or `cancel` |
| `timer` | `[ACTION: timer 300 Tea]` | Sets countdown timer (`1..86400 s`) with optional label |
| `marquee` | `[ACTION: marquee Hello!]` | Scrolls custom text banner across OLED screen (`<= 120` chars) |
| `weather` / `time` | `[ACTION: weather]` | Shows live weather or clock screen on OLED |
| `pc` | `[ACTION: pc play]` | Host PC USB HID control (`sleep/wake/lock/play/next/prev/mute/vol_up/vol_dn`) |
| `music` | `[ACTION: music lofi]` | Streams song via Laptop Music Relay Bridge |
| `sleep` / `wake` | `[ACTION: sleep]` | Triggers smooth fall-asleep or wake-up animation |
| `sound` / `dance` | `[ACTION: sound fanfare]` / `[ACTION: dance]` | Plays soundboard FX or Shinchan Balle Balle dance + RGB party |
| `chai` / `cookie` / etc. | `[ACTION: chai]` | Triggers living-pet idle cameo (`chai`, `cookie`, `sneeze`, `bubble`, `book`, `lofi`, `stretch`, `whistle`) |
| `new_topic` | `[ACTION: new_topic]` | Clears active conversation history |

### 9. Touch Gestures & Default Actions

Single top touch sensor mode (`PIN_TOUCH_TOP = GPIO12`):

| Sensor | Gesture | Default Action | Behavior |
| :--- | :--- | :--- | :--- |
| **Top Sensor (GPIO12)** | Single Tap | `TOUCH_ACT_PET` | Escalating pet bond; dismisses clock/weather/email/banner or stops active speech/listening |
| **Top Sensor** | Double Tap | `TOUCH_ACT_CLOCK` | Displays centered 12-hour digital clock screen |
| **Top Sensor** | Triple Tap | `TOUCH_ACT_CYCLE_SKIN` | Cycles eye skin theme (`Kiwi` ↔ `EMO-style`) |
| **Top Sensor** | Quadruple Tap | `TOUCH_ACT_TICKLE` | Triggers Gudgudi tickle laugh reaction |
| **Top Sensor** | Hold 1.0 s | `TOUCH_ACT_LISTEN` | Hold-to-listen trigger with animated hold progress bar (or feed/reconcile when hungry/angry) |
| **Top Sensor** | Tap, then Hold 5 s (2 s if asleep) | Sleep Toggle | Toggles manual sleep mode |
| **Top Sensor** | Tap during alarm/reminder | Dismiss Alarm | Stops active timer/reminder alert & closes card immediately |

*All tap/hold gestures can be remapped in the Web Portal.*

### 10. Sleep, Power & Offline Fallback
- **Circadian Sleep (`23:00` to `07:00` default):** Desk Mode (`eco_slp = false`) keeps Web UI live with Zzz face, or Hardware Eco Sleep enters deep sleep with RTC clock retention.
- **Idle Display Dimming (`idle_dim`):** Disabled by default (`false`) for USB/desk power; enable in Web Portal to dim OLED after inactivity.
- **Offline Desk Buddy Brain:** When Wi-Fi is unavailable, touch taps play responsive offline animations and sounds instead of network error messages.

---

## Modern Web Portal (React 19 SPA)

Kiwi serves an embedded zero-latency Web Portal built with **React 19 (Preact compat production bundle), Vite, and Lucide Icons**, pre-built and gzipped into ESP32 flash ([dashboard_html_gz.h](src/web/dashboard_html_gz.h)).

Access Kiwi via:
- `http://kiwi.local` (Local network mDNS)
- `http://192.168.4.1` (SoftAP setup mode)

### Highlights
- **Live Console View:** Real-time CPU Temperature, SRAM & PSRAM telemetry, segmented sliders (Volume, OLED Brightness, NeoPixel RGB), Wake Word model/toggle controls, Soundboard, Pet Mood & Cameo controls, and **Active Reminders / Quick Water Reminder** card.
- **Faces & Studio View:** Live SVG previews for eye skins, interactive emotion/pet mood gallery, Clock/Weather/Marquee triggers, **Idle Dimming** & **Reduced Motion** toggles.
- **Settings & AI Configuration:** Independent API keys and provider switches (Sarvam/Groq STT, Groq/Gemini LLM, Sarvam/Gemini/Fish TTS), Gmail & Music Bridge settings, live personality preset editor + Custom prompt box, Wake Word (`Hey Kiwi` / `Alexa`) & VAD tuning, and 16-fact Personal Life Diary.
- **Wireless OTA Update View:** Local `.bin` drag-and-drop flasher (`0xE9` header validation + live progress + cancel) and 1-click Cloud GitHub HTTPS OTA with Root CA verification.
- **Security:** Same-Origin + per-boot `X-CSRF-Token` validation on state-changing endpoints and per-IP rate limiting.

### Local Frontend Development & Sync

```bash
# 1. Start the React development server with Hot Reload:
start_react_ui.bat          # Linux/macOS: ./start_react_ui.sh
# (Or: cd react_ui && npm run dev)

# 2. Build and sync React bundle to C++ PROGMEM header:
sync_react_to_cpp.bat       # Linux/macOS: ./sync_react_to_cpp.sh
# (Or: python tools/web_dev/sync_react_to_cpp.py)
```

- **Mock Python Backend:** `python tools/web_dev/server.py` simulates REST telemetry and endpoints on `http://localhost:8080`.

---

## Build, Flash & Host Tests

The project uses **PlatformIO** for ESP32-S3 firmware and **CMake** for host-side C++14 unit tests.

### Requirements
- VS Code with **PlatformIO IDE** extension, or **PlatformIO Core (CLI)**.
- USB-C cable connected to the ESP32-S3 USB port.
- On Windows, verify long paths are enabled (`LongPathsEnabled = 1`).

### Firmware Build Commands

```bash
# Build firmware binary
pio run -e esp32s3

# Upload firmware to ESP32-S3 via USB
pio run -e esp32s3 -t upload

# Open Serial Monitor (115200 baud, when KIWI_DISABLE_SERIAL_LOGS=0)
pio device monitor -b 115200
```

### Host-Side Unit Tests (No Hardware Required)

```bash
# Mood vector, hysteresis, spring-damper, noise & LLM parser tests
cmake -S test/emotion_mood_sim -B test/emotion_mood_sim/build_cmake
cmake --build test/emotion_mood_sim/build_cmake --config Release
./test/emotion_mood_sim/build_cmake/Release/emotion_mood_sim.exe

# STT adaptive endpointer simulator tests
cmake -S test/stt_vad_sim -B test/stt_vad_sim/build_cmake
cmake --build test/stt_vad_sim/build_cmake --config Release
```

---

## First-Time Setup & Provisioning

1. Flash the firmware and power Kiwi via USB-C (5V).
2. If Wi-Fi is not yet configured, Kiwi broadcasts an access point:
   - **SSID:** `MyRobot-XXXX` (last 4 hex digits of MAC address)
   - **Default AP Password:** `25691128` (configurable)
   - **IP:** `192.168.4.1`
3. Connect to `MyRobot-XXXX` and open `http://192.168.4.1`.
4. Enter your Wi-Fi credentials and STT/LLM/TTS API keys, then save. Kiwi connects to your network and registers on mDNS at `http://kiwi.local`.

---

## Configuration Reference (Defaults in `AppConfig.cpp` / `HardwareConfig.h`)

Saved NVS flash settings take precedence over code defaults.

| Setting | NVS Key | Default Value | Range / Options |
| :--- | :--- | :--- | :--- |
| Speaker Volume | `volume` | `70` | 0 – 100% |
| Daytime Brightness | `disp_bright` | `40` | 0 – 100% |
| Night Brightness | `night_bright` | `10` | 0 – 100% |
| Night Mode Style | `night_mode` | `1` (Dim) | `0` = Same as day, `1` = Dim, `2` = Screen off |
| Idle Display Dimming | `idle_dim` | `false` | `false` = Stay bright on USB power, `true` = Auto-dim |
| Reduced Motion | `red_mot` | `false` | `true` / `false` (disables sigh/yawn/anticipation/noise & curtain transitions) |
| Face Tween / Spring Scale | `face_tween` | `220` | `0` = Instant snap, `1..1000` ms stiffness/speed scale |
| Circadian Sleep | `circ_en`, `eco_slp` | `true`, `false` | Desk Mode vs Deep Sleep (`23:00` – `07:00`) |
| Tamagotchi Hunger | `hunger_en` | `true` | `true` / `false` |
| Wake Word Enabled | `ww_en` | `true` | `true` / `false` |
| Wake Word Model | `ww_model` | `1` (`Hey Kiwi`) | `0` = Alexa, `1` = Hey Kiwi |
| Wake Word Cutoff | `ww_cutoff` | `0.86` (`Hey Kiwi`) | 0.10 to 0.99 |
| Wake Word Gain | `ww_gain` | `8.0f` | 0.5 to 20.0 |
| Wake Word Spike Clause | `ww_spike` | `false` | `true` / `false` |
| WS2812 RGB LED | `rgb_en`, `rgb_bright` | `true`, `160` | 0 – 255 |
| Idle Banter (Boredom) | `boredom`, `boredom_mins` | `false`, `2` | 1 – 60 minutes |
| Default Eye Skin | `eyeskin` | `0` (`SKIN_KIWI`) | `0` = Kiwi, `1` = EMO-style |
| Personality Mode | `persona` | `friendly` | `friendly`, `funny`, `serious`, `savage`, `cute`, `custom` |
| Chat History Turns | `chat_hist` | `16` (PSRAM) / `4` | 1 – 16 turns |
| STT Provider / Lang | `sttprov`, `sttlang` | `sarvam`, `hi` | `sarvam` / `groq`; `hi`, `en`, `auto` |
| LLM Provider | `llmprov` | `groq` | `groq`, `gemini` |
| TTS Provider | `ttsprov` | `sarvam` | `sarvam`, `gemini`, `fish` |
| Weather Location | `wthr_city`, `wthr_lat/lon` | `New Delhi` (`28.6139`, `77.2090`) | City name & coordinates |
| mDNS Hostname | `hostname` | `kiwi` | Resolves to `kiwi.local` |

---

## Architecture & Codebase Map

```
Kiwi.ino                     Main sketch: setup(), loop(), boot watchdog, follow-up & interaction loop
platformio.ini               PlatformIO configuration (ESP32-S3, -Os, Quad PSRAM, partitions, libs)
partitions.csv               4MB Dual OTA layout (app0 1.93MB, app1 1.93MB, NVS, otadata)
assets/models/               Source WakeWord TFLite models & configs (hey_kiwi.tflite/.json, alexa.tflite/.json)
Hey_kiwi.ipynb               Colab training notebook for the "Hey Kiwi" MicroWakeWord v2 model
docs/                        Architecture & rework plans (EMOTION_REWORK_PLAN.md, stt_endpointing.md)
react_ui/                    React 19 (Preact) + Vite single-page web dashboard application
  src/components/            HomeView, FacesStudioView, SettingsView, OtaUpdateView, RgbControlCard, etc.
  src/data/                  faceData.js (SVG skins & emotion matrices), personalities.js
start_react_ui.bat/.sh       1-click React UI dev server launcher (HMR)
sync_react_to_cpp.bat/.sh    1-click React bundle builder & C++ Gzip PROGMEM sync script
src/
  core/
    CoreTypes.h              Emotion (31), EyeSkin (2), PetMood (10), ThinkMood (6), TouchAction, Tone enums
    NvsHelpers.h             Safe NVS read/write wrappers
    PsramUtils.h             PSRAM allocation helpers & PsramString for AI, audio prefetch & chat buffers
    Timing.h / .cpp          serviceUi() and waitMs() non-blocking pump helpers
  config/
    CoreConfig.h             Firmware version, NTP, core state flags, Serial log macro
    HardwareConfig.h         Pinout, SH1106/SSD1306 driver flags, speaker DSP, touch & frame timings
    NetworkConfig.h          Wi-Fi, weather, Gmail & music bridge config
    AiConfig.h               STT/LLM/TTS endpoints, models, personalities & latency telemetry
    BehaviorConfig.h         Mood vector constants, spring-damper tuning, hysteresis & circadian flags
    AppConfig.h / .cpp       Umbrella config & variable instantiations
    ConfigManager.h / .cpp   Changed-key NVS flash manager with CRC32 & write debounce
    RootCaBundle.h / .cpp    Bundled PEM Root CA certificates for cloud APIs & GitHub OTA
  hardware/
    AudioEngine.h / .cpp     I2S driver, 8-ohm 2W speaker crisp-voice DSP, LipSyncFrame & tone synthesizer
    KiwiUsbHid.h / .cpp      TinyUSB HID host PC/laptop media & power control
    RgbLed.h / .cpp          WS2812 NeoPixel (GPIO 48) mood-blended state & custom color sync
    SoundLevel.h / .cpp      Microphone amplitude & speech-lock detector
    TouchController.h / .cpp Capacitive touch debounce, single-sensor hold & multi-tap gestures
    WakeWordEngine.h / .cpp  Dual-model MicroWakeWord v2 (Hey Kiwi / Alexa) on Core 0
    shinchan_dance_audio.h   Offline IMA-ADPCM dance music clip
  face/
    FaceEngine.h / .cpp      OLED refresh loop, curtain wipe transitions & Core 0 uiDisplayTask
    FaceRenderer.h / .cpp    Eye, foreshortened gaze, spring-damper animation, anticipation & lip-sync
    FaceExpressions.h / .cpp 31 emotion targets, intensity blending, thread-safe snapshot & mood sync
    FaceIdle.h / .cpp        Arousal-aware blinks, noise gaze drift, weighted idle moods & 8 cameos
    MoodState.h / .cpp       Continuous (valence, arousal) mood vector, decay, hysteresis & sensor fusion
    SpringValue.h            Lightweight sub-stepped spring-damper physics scalar (zero heap)
    Noise1D.h                64-entry Flash-LUT 1D Perlin-style gradient noise for organic micro-motion
    FaceSkins.h / .cpp       Procedural Kiwi eye skin & shared eye/cheek/heart masking
    FaceSkinEmo.h / .cpp     Procedural EMO-style rounded-rectangular eye skin
    FaceScreens.h / .cpp     Centered 12h Clock, Weather, Email Alert, Reminder Alert, and Marquee banner
    FaceDisplay.h / .cpp     SH1106 / SSD1306 hardware driver, contrast calibration & I2C recovery
    BootWakeAnim.h / .cpp    Power-on wake animation routine
    SleepyWakeAnim.h / .cpp  Bedtime fall-asleep and morning wake-up animations
  behavior/
    InteractionManager.h/.cpp Voice pipeline, progressive petting bond, vocal tag timeline & gapless TTS
    HungerEngine.h / .cpp    Tamagotchi meal scheduling, NVS recovery, feeding & apology flow
    CircadianEngine.h / .cpp Circadian night sleep schedule, manual sleep & mood bias sync
    GreetingEngine.h / .cpp  Time-of-day greetings with quiet-hour gating
    BoredomBehavior.h / .cpp Autonomous idle remarks matching active personality
    OfflineBrain.h / .cpp    Desk Buddy offline fallback reactions when Wi-Fi is disconnected
  commands/
    ActionExecutor.h / .cpp  Validated [ACTION: ...] executor, USB PC control, Shinchan dance & timer loop
    CommandHandler.h / .cpp  Fast-path local voice commands (time, weather, email, music, skins, reminders)
    CommandEmotions.cpp      Voice emotion, cameos & affection commands
    CommandLightsTimer.cpp   Voice timers, RGB lights & NVS reminder parser commands
    ReminderService.h / .cpp NVS-persistent alarms, countdowns & repeating interval reminders (max 6)
  power/
    PowerManager.h / .cpp    Light & Deep sleep, touch wake, RTC epoch sync, 80/160/240 MHz scaling
  ai/
    AiService.h              Umbrella header uniting AI modules
    AiTransport.h / .cpp     HTTP/TLS keep-alive stream transport, DNS cache & netif fallback
    AiTextTools.h / .cpp     JSON parsers, sanitizers, Fish tag filter & Devanagari helpers
    AiChatHistory.h / .cpp   PSRAM-backed multi-turn conversation history buffer
    AiLlmService.h / .cpp    Groq & Gemini client with live weather + reminder context & failover
    AiSttService.h / .cpp    I2S recorder, fast endpointer, PSRAM replay & STT (Sarvam <-> Groq)
    AiTtsService.h / .cpp    Sarvam, Gemini TTS & Fish Audio PCM decoder, prosody hook & PSRAM replay
  memory/
    MemoryService.h / .cpp   16-fact persistent diary, CRC32 check, family links & follow-ups
  integrations/
    WeatherService.h / .cpp  HTTPS Open-Meteo REST API live weather client
    EmailService.h / .cpp    Google Apps Script Gmail bridge & OLED email alerts
    MusicStreamService.h/.cpp Laptop music relay audio streaming client
  net/
    WifiManager.h / .cpp     STA/SoftAP Wi-Fi lifecycle, backoff reconnect, mDNS & NTP sync
  web/
    WebPortal.h / .cpp       HTTP router, Same-Origin/CSRF auth, OTA upload & PROGMEM SPA delivery
    WebPortalApi.cpp         REST telemetry, reminder & config API (/status, /api/status, /config, /scan)
    WebPortalActions.cpp     Validated action endpoint (/do) for UI, reminders & hardware controls
    WebPortalSave.cpp        Validated JSON/form configuration save endpoint (/save)
    WebPortalOtaEngine.cpp   Background HTTPS GitHub OTA downloader with CA & 0xE9 verification
    dashboard_html_gz.h      Compiled Gzip PROGMEM byte array of the React/Preact SPA
    icon.h                   Embedded Web Portal apple-touch icon
test/
  emotion_mood_sim/          Host-side C++14 unit tests for MoodState, SpringValue, hysteresis & parsers
  stt_vad_sim/               Host-side C++14 unit tests for STT adaptive endpointer
tools/pio_fix_gcc14_ice.py   PlatformIO pre-script workaround for GCC 14 build stability
tools/web_dev/               Local Python web dev server, mock simulator & sync scripts
```

---

## Troubleshooting

- **Compilation error on Windows ("file name too long"):** Enable long paths (`New-ItemProperty -Path "HKLM:\SYSTEM\CurrentControlSet\Control\FileSystem" -Name "LongPathsEnabled" -Value 1 -PropertyType DWORD -Force`).
- **Serial Monitor shows no logs:** Release builds set `-DKIWI_DISABLE_SERIAL_LOGS=1` in [platformio.ini](platformio.ini#L47) to save flash; set it to `0` and rebuild if you need USB debug logs / `ww status` CLI / `MOOD_DEBUG`.
- **Kiwi triggers listening unexpectedly:** Verify `ww cutoff` is set appropriately (`0.86` for `Hey Kiwi`, `0.90` for `Alexa`). Firmware resets TFLite streaming state and applies a post-TTS echo guard automatically.
- **No audio from speaker:** Check MAX98357A `DIN` (GPIO 1), `BCLK` (GPIO 43), `WS` (GPIO 44), 5V power, and GND. Test audio output from the Web Portal Soundboard.
- **OTA update failure:** Ensure Kiwi has stable Wi-Fi. If uploading a local `.bin`, confirm it was built for `esp32s3` with `partitions.csv` (`1.93 MB` partition limit).

---

## License

All rights reserved by the repository owner. Contact the author before redistributing or reusing this code for commercial applications.
