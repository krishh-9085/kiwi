# MyRobot (Kiwi) — ESP32-S3 AI Desk Companion

**Kiwi** is a dual-core **ESP32-S3** AI desk companion robot featuring a 1.3" 128×64 SH1106 OLED vector face (with 0.96" SSD1306 compile-time option), INMP441 I2S microphone, MAX98357A I2S Class-D amplifier (8Ω 2W speaker with voice DSP), onboard WS2812 RGB LED (`GPIO48`), and capacitive touch input.

- **Firmware:** `v2.0` (`FIRMWARE_VERSION` in [CoreConfig.h](src/config/CoreConfig.h#L9))
- **MCU:** ESP32-S3 Dual-Core @ 240 MHz, 4 MB Flash ([partitions_usb_4mb.csv](partitions_usb_4mb.csv): single `3.87 MB` app slot for USB flashing; switch to [partitions_ota_4mb.csv](partitions_ota_4mb.csv) in [platformio.ini](platformio.ini) anytime for dual `1.93 MB` Web OTA slots), 2 MB Quad PSRAM
- **USB Mode:** Hardware USB Serial/JTAG (`ARDUINO_USB_MODE=1`, TinyUSB removed — saves ~31.4 KB internal static SRAM and ~55.7 KB Flash)
- **Web UI:** React 19 / Preact + Vite SPA embedded in PROGMEM Gzip ([dashboard_html_gz.h](src/web/assets/dashboard_html_gz.h))
- **Build System:** PlatformIO (`default_envs = esp32s3`, `-Os`) — Arduino IDE is not supported

---

## Hardware Pinout (ESP32-S3)

Defined in [HardwareConfig.h](src/config/HardwareConfig.h):

| Peripheral | Signal | Pin | Notes |
| :--- | :--- | :--- | :--- |
| **OLED (1.3" SH1106, `0x3C`)** | `SDA` / `SCL` | `GPIO2` / `GPIO3` | 400 kHz I2C (`-DOLED_DRIVER_SH1106=0` for SSD1306 @ 800 kHz) |
| **Left Touch Sensor** | `SIG` | `GPIO10` | Capacitive touch (configurable 1x/2x/3x/hold, Games UP) |
| **Right Touch Sensor** | `SIG` | `GPIO11` | Capacitive touch (configurable 1x/2x/3x/hold, Games DOWN) |
| **Centre/Top Touch Sensor** | `SIG` | `GPIO12` | RTC GPIO (wakes ESP32-S3 from deep sleep; always ON) |
| **INMP441 Microphone** | `SD` | `GPIO13` | 16 kHz I2S RX |
| **MAX98357A Amplifier** | `DIN` | `GPIO1` | 16 kHz I2S TX (`SPEAKER_COIN_8OHM_1W`) |
| **I2S Shared Bus** | `BCLK` / `WS` | `GPIO43` / `GPIO44` | Shared between mic & amp |
| **Onboard RGB LED** | `DATA` | `GPIO48` | WS2812 NeoPixel |

---

## Core Capabilities

- **Dual-Core FreeRTOS:**
  - **Core 0:** OLED face rendering (`FaceEngine`), mood/spring physics, RGB LED updates, and continuous TFLite Micro wake-word inference.
  - **Core 1:** Wi-Fi STA/SoftAP, Web Portal REST APIs & OTA, STT/LLM/TTS pipelines, timers/reminders, and touch gestures.
- **Offline Wake Word (MicroWakeWord v2):**
  - 4 zlib-compressed TFLite models (single active model decompressed at runtime):
    - `0` — **Alexa** (`55,856 B`, default cutoff `0.90`)
    - `1` — **Hey Kiwi** (`57,984 B`, default cutoff `0.94`)
    - `2` — **Kiwi** *(default)* (`57,600 B`, default cutoff `0.86`)
    - `3` — **Hey Kiwi 2.0** (`57,984 B`, default cutoff `0.94`)
  - Includes post-TTS echo guard, tiered low-energy gate, interpreter reset, per-model cutoff NVS storage (`ww_cut_0`..`ww_cut_3`), and live switching via Web UI or Serial CLI (`ww model <0|1|2|3>`, `ww cutoff <val>`).
- **Expressive OLED Vector Face:**
  - **36 Emotions & 10 Pet Moods** (including `whisper` with cupped-hand prop, `calm`, `tired`, `shy`, and `caring`) driven by a 2D `(valence, arousal)` mood vector (`MoodState`), spring-damper physics (`SpringValue`), and 1D Perlin drift (`Noise1D`), plus extended boot wake animation.
  - **2 Eye Skins:** `Kiwi` (default, flat-top rectangular eye + 3D parallax pupil & catchlight) and `EMO-style` (solid rounded eyes). All sustained emotions stay within the rectangular eye language.
  - **Idle Life:** Weighted idle mood rotation, realistic 4-phase day/night yawns, desk sighs, and **8 idle cameos** (`chai`, `cookie`, `sneeze`, `bubble`, `book`, `lofi`, `stretch`, `whistle`).
  - **Overlay Screens:** 12h Clock, Live Weather (Open-Meteo), Ringing Reminder/Timer, and Marquee Banner.
- **Cloud AI & Integrations:**
  - **STT:** **Gnani Prisma** (`prisma-v3.0`, keep-alive TLS shared with Gnani TTS), Sarvam `saaras:v4`, and Groq `whisper-large-v3-turbo` / `whisper-large-v3` with PSRAM capture, transcript deduplication, follow-up hallucination guard (`verbose_json`), and failover.
  - **LLM:** Google Gemini (`gemini-3.5-flash-lite` default, `gemini-3.8-flash`, `gemini-3.1-flash-lite`, `gemini-4-hydrogen`), **Gnani Evon** (`evon-v3.5`, optional Thinking ON/OFF, persistent TLS reuse), Groq, and OpenRouter. All request bodies build directly in PSRAM (`buildGeminiBodyPsram` / `buildOpenAiBodyPsram`). Includes dedicated **Story Mode** (`12–15` sentences / `550–750` Devanagari chars, `700`-token cap, max 1 continuation, `STORY_MAX_BYTES = 2600`, zero mid/end questions, negation & recitation guards), live time/weather/AQI/reminder context, shared `BASE_PROMPT` + 5 personality deltas + `custom`, and 16-turn PSRAM history + 16-fact NVS diary.
  - **TTS:** **Gnani Vachana** *(default)* (`timbre-v3.0`, `hi-en` / Devanagari `"tum"` script rule, raw 16 kHz PCM, 13 inline emotion tags, **34 official voices** defaulting to `Shivani`), Fish Audio (`s3-pro-free` / `s3-pro`), Gemini TTS (`gemini-3.8-flash-lite-tts` / `gemini-3.8-flash-tts`), OpenRouter, and Sarvam `bulbul:v3` / `bulbul:v4-flash`. Fallback order: `gnani → fish → gemini → openrouter → sarvam`. Features **shared Gnani STT+TTS socket** (`s_sttTls`), proactive Gnani idle refresh (`> 3000 ms`), 429 busy retry (`600 ms` / `1200 ms`, no 10-min cooldown on busy 429), single-chunk fallback (next chunk retries primary), `countSpeakableLetters()` tiny-chunk guard, lossless `160 B` chunk splitter with `< 40 B` tail merge, and smooth PSRAM async PCM ring cushions (`600 ms` short / `1200 ms` default / `2500 ms` story / `2000 ms` rebuffer / `8.2 s` prefetch threshold).
  - **Fresh/Reset Defaults:** STT `sarvam` (`saaras:v4`), LLM `gemini` (`gemini-3.5-flash-lite`), TTS `gnani` (`timbre-v3.0`, `Shivani`).
  - **Eco Sleep & Fast Reboot:** Manual light sleep and circadian/manual deep sleep require a 2 s touch hold (`TOUCH_SLEEP_WAKE_HOLD_MS`) with LED progress to wake (short taps re-sleep silently). Web Portal restart overlay detects fast reboots via `bootId` + `uptimeMs` in `/status`.
  - **Integrations:** Persistent NVS reminders (`MAX_REMINDERS = 6`), Tamagotchi meal/petting system (forced `CAMEO_COOKIE` animation on feed), voice brightness command (`5–100%`), PSRAM-backed Weather + **AQI service** (`BoundedPsramStream`, 2 h persistent NVS cache, `OLD` stale badge fallback), **Games menu & Dino runner** (`src/games/DinoGame.cpp`, `GamesMenu.cpp`, Left=UP / Right=DOWN / Centre=Select), Urdu/Devanagari/Roman emotion triggers (with negation guards), and Laptop Music Relay (`MusicStreamService`).
  - **Vitals Telemetry & Web Portal:** Independent memory meters in `ContextMeter` showing real ESP32-S3 usable **SRAM (`366 KB` / `374,528 B`)**, internal `heap` (`total/free/used/pct/maxBlock/minFree`), `psram`, `flash` (`partitionUsed/partitionTotal/chipTotal`), `chipTempC`, `wifi.pctApprox`, and `latency.measured`. No PIN login (direct LAN/AP access on trusted home networks); write endpoints keep same-origin checks, a per-boot random CSRF token, and per-IP rate limiting. Secrets are masked in `/config`. **Web OTA is currently disabled** (`KIWI_ENABLE_WEB_OTA=0` in [platformio.ini](platformio.ini)).
  - **NVS Partition Note:** Both partition layouts allocate `20 KiB` (`0x5000`) for `nvs` (`0x9000–0xE000`). Combined with `otadata` (`8 KiB`) and flash tail alignment, `~72 KiB` sits around the `0x10000` app boundary; any future layout change should consider growing NVS (e.g. `20 → 36 KiB`), which requires a full flash/re-provisioning decision by the user since changing offsets erases existing NVS/config.

---

## LLM Tool Actions (`[ACTION: ...]`)

| Command | Example | Description |
| :--- | :--- | :--- |
| `volume` | `[ACTION: volume 80]` | Speaker volume (`0–100%`) |
| `skin` | `[ACTION: skin emo]` | Eye skin (`kiwi`, `emo`) |
| `emotion` | `[ACTION: emotion cool]` | Emotion face (optional `:0..1` intensity) |
| `light` | `[ACTION: light cyan]` | RGB LED (`on/off/auto/color/0-100`) |
| `personality` | `[ACTION: personality savage]` | Active personality preset |
| `reminder` | `[ACTION: reminder *600 Paani]` | Alarm (`HH:MM`), countdown (`+SECS`), recurring (`*SECS`), or `cancel` |
| `timer` | `[ACTION: timer 300 Tea]` | Countdown timer (`1..86400 s`) |
| `marquee` | `[ACTION: marquee Hello!]` | Scrolling OLED banner (`<= 120` chars) |
| `weather` / `time` | `[ACTION: weather]` | Show weather or clock screen |
| `music` | `[ACTION: music lofi]` | Stream song via Laptop Music Relay |
| `sleep` / `wake` | `[ACTION: sleep]` | Sleep or wake animation |
| `sound` / `dance` | `[ACTION: sound fanfare]` | Soundboard FX or dance mode |
| `chai` / `cookie` / etc. | `[ACTION: chai]` | Trigger idle cameo (`chai`, `cookie`, `sneeze`, `bubble`, `book`, `lofi`, `stretch`, `whistle`) |
| `new_topic` | `[ACTION: new_topic]` | Clear conversation history |

---

## Touch Controls (Left `GPIO10`, Centre `GPIO12`, Right `GPIO11`)

All three sensors support configurable Single/Double/Triple/Hold actions from the Web Portal with per-sensor debounce, mutual exclusion, and neighbor guard.

| Gesture | Default Action |
| :--- | :--- |
| Left Tap / Right Tap | Look Left / Look Right (Games menu: UP / DOWN) |
| Left + Right Together | Toggle Mute (RAM-only, top-right indicator) |
| Left / Right Hold (800 ms) | Volume Down / Volume Up ramp with bottom capsule pill |
| Centre Single Tap | Pet bond reaction / dismiss active overlay or speech |
| Centre Double Tap | 12h Digital Clock screen |
| Centre Triple Tap | Weather screen |
| Centre Hold 1.5 s | Listen (or feed/apologize when hungry/angry) |
| 3-Sensor Multi-Pass Swipe | Tickle reaction (non-cancellable once active) |
| Tap + Hold 5 s (2 s asleep) | Toggle manual sleep |
| Tap during alarm/reminder | Dismiss alarm |

---

## Build, Flash & Web UI

### Firmware (PlatformIO)

```bash
pio run -e esp32s3                # Build firmware
pio run -e esp32s3 -t upload     # Build & flash via USB
pio run -t nobuild -t upload     # Flash existing firmware.bin without recompiling
pio device monitor -b 115200     # Serial monitor (when KIWI_DISABLE_SERIAL_LOGS=0)
```

### Web Portal (`react_ui/`)

Served at `http://kiwi.local` (STA) or `http://192.168.4.1` (SoftAP `Kiwi`, random per-device password shown on the OLED in AP mode; masked in `/config`). No portal PIN login is required — use only on trusted home Wi-Fi networks.

```bash
start_react_ui.bat               # Dev server with HMR (Linux/macOS: ./start_react_ui.sh)
sync_react_to_cpp.bat            # Build & sync PROGMEM header (Linux/macOS: ./sync_react_to_cpp.sh)
python tools/web_dev/server.py   # Mock backend on http://localhost:8080
```

### Host-Side C++ Tests (`test/`)

```bash
cmake -S test/emotion_mood_sim -B test/emotion_mood_sim/build_cmake
cmake --build test/emotion_mood_sim/build_cmake --config Release
```
Available simulators: `emotion_mood_sim`, `night_yawn_sim`, `stt_vad_sim`, `touch_gesture_sim`.

---

## Codebase Structure

```text
Kiwi.ino                         Main sketch: setup(), loop(), boot & OTA rollback
platformio.ini                   PlatformIO config (esp32s3, -Os, Quad PSRAM)
partitions_usb_4mb.csv           4 MB single-app USB flash layout (~3.87 MB App)
partitions_ota_4mb.csv           4 MB dual-slot OTA layout (1.93 MB x2) + NVS
assets/models/                   TFLite wake-word models & JSON manifests
Hey_kiwi.ipynb                   Colab training notebook for "Hey Kiwi" wake-word model (Hey Kiwi 2.0 is shelved; original Hey Kiwi is active)
react_ui/                        React/Preact + Vite dashboard source
tools/                           Build scripts, web mock/sync tools & music bridge
test/                            Host-side C++ unit test simulators
src/
  core/                          CoreTypes, NvsHelpers, PsramUtils, Timing
  config/                        Core/Hardware/Network/Ai/Behavior configs, ConfigManager, RootCaBundle
  net/                           WifiManager (STA/SoftAP, mDNS, NTP)
  power/                         PowerManager (CPU scaling, light/deep sleep)
  memory/                        MemoryService (NVS diary, family links, follow-ups)
  integrations/                  WeatherService, AqiService, MusicStreamService
  ai/
    llm/                         AiLlmService, AiLlmPromptBuilder, AiChatHistory
    stt/                         AiSttService, AiSttUpload
    tts/                         AiTtsService, AiTtsRingAndReplay
    shared/                      AiService, AiTransport, AiTextTools
  behavior/
    interaction/                 InteractionManager, InteractionSpeechFlow, OfflineBrain
    state/                       CircadianEngine, GreetingEngine, HungerEngine, BoredomBehavior
  commands/
    voice/                       CommandInfoHandlers, CommandControlHandlers, CommandEmotions, CommandLightsTimer
    actions/                     ActionExecutor, ReminderService
  hardware/
    audio/                       AudioI2sDriver, AudioTonePlayer, AudioSoundEffects, shinchan_dance_audio
    wakeword/                    WakeWordEngine, WakeWordPreRoll, SoundLevel, models/
    touch/                       TouchController, TouchGestureLogic
    peripherals/                 RgbLed
  face/
    FaceEngine.h/.cpp            Core 0 display/LED loop & transitions
    core/                        FaceDisplay, FaceMath.h/.cpp, Noise1D, SpringValue
    emotions/                    FaceExpressions, FaceEmotionTargets, MoodState
    idle/                        FaceIdle, FaceEyeBlinkGaze, FaceCameos, NightYawnLogic
    render/                      FaceRenderer, FaceMotion, FaceSpecialEyes, FaceMouth, FaceSkins, FaceSkinEmo
    screens/                     FaceClockWeatherScreens, FaceAlertScreens, BootWakeAnim, SleepyWakeAnim
  web/
    assets/                      dashboard_html_gz.h, icon.h
    server/                      WebPortal, WebPortalApi
    handlers/                    WebPortalActions, WebPortalSystemActions, WebPortalSave
    ota/                         WebPortalOtaEngine
```

---

## Troubleshooting

- **Windows long path error:** Enable `LongPathsEnabled = 1` in Windows Registry.
- **No Serial logs:** Ensure `-DKIWI_DISABLE_SERIAL_LOGS=0` in [platformio.ini](platformio.ini).
- **No audio:** Check MAX98357A `DIN` (`GPIO1`), `BCLK` (`GPIO43`), `WS` (`GPIO44`), 5V, and GND.
- **OTA failure:** Confirm `board_build.partitions = partitions_ota_4mb.csv` is active in [platformio.ini](platformio.ini) (`1.93 MB` max per slot; `partitions_usb_4mb.csv` disables Web OTA).
