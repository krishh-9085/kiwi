#!/usr/bin/env python3
"""Kiwi Laptop Music Relay Bridge.

Searches YouTube via yt-dlp and streams live 16 kHz 16-bit mono PCM audio
over local HTTP so Kiwi ESP32-S3 can play any song on its own speaker.
"""

from __future__ import annotations

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

_BASE_DIR = os.path.dirname(os.path.abspath(__file__))
_LOG_PATH = os.path.join(_BASE_DIR, "music_bridge.log")
_PID_PATH = os.path.join(_BASE_DIR, "music_bridge.pid")

# Rotate oversized log when running persistently via pythonw.exe autostart
try:
    if os.path.exists(_LOG_PATH) and os.path.getsize(_LOG_PATH) > 262144:
        _rot_path = _LOG_PATH + ".1"
        if os.path.exists(_rot_path):
            os.remove(_rot_path)
        os.replace(_LOG_PATH, _rot_path)
except OSError:
    pass

# When started via pythonw.exe (silent background autostart), stdout/stderr may be None
if sys.stdout is None or sys.stderr is None:
    _log_file = open(_LOG_PATH, "a", encoding="utf-8", buffering=1)
    if sys.stdout is None:
        sys.stdout = _log_file
    if sys.stderr is None:
        sys.stderr = _log_file

PORT = int(os.environ.get("KIWI_MUSIC_PORT", "8765"))
SAMPLE_RATE = 16000
_WIN_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0


def _subproc_kwargs() -> dict:
    kw: dict = {"stdin": subprocess.DEVNULL}
    if _WIN_NO_WINDOW:
        kw["creationflags"] = _WIN_NO_WINDOW
    return kw


def stop_existing_instances() -> None:
    """Terminate stale kiwi_music_server.py processes so port binding never collides."""
    my_pid = os.getpid()
    killed_any = False

    # 1. Clean up prior PID recorded in pidfile
    try:
        if os.path.exists(_PID_PATH):
            with open(_PID_PATH, "r", encoding="utf-8") as f:
                old_pid = int((f.read() or "0").strip() or "0")
            if old_pid > 0 and old_pid != my_pid:
                if os.name == "nt":
                    subprocess.run(
                        ["taskkill", "/F", "/PID", str(old_pid)],
                        capture_output=True,
                        timeout=4,
                        **_subproc_kwargs(),
                    )
                else:
                    os.kill(old_pid, signal.SIGTERM)
                killed_any = True
    except Exception:
        pass

    # 2. On Windows, also clear any stray python/pythonw running this script without a pidfile
    if os.name == "nt":
        ps_cmd = (
            f"Get-CimInstance Win32_Process -Filter \"Name='python.exe' OR Name='pythonw.exe'\" "
            f"| Where-Object {{ $_.ProcessId -ne {my_pid} -and $_.CommandLine -like '*kiwi_music_server.py*' }} "
            f"| ForEach-Object {{ Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }}"
        )
        try:
            subprocess.run(
                ["powershell", "-NoProfile", "-Command", ps_cmd],
                capture_output=True,
                timeout=5,
                **_subproc_kwargs(),
            )
            killed_any = True
        except Exception:
            pass

    if killed_any:
        time.sleep(0.35)

    try:
        with open(_PID_PATH, "w", encoding="utf-8") as f:
            f.write(str(my_pid))
    except OSError:
        pass


def get_lan_ip() -> str:
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return "127.0.0.1"


def find_ffmpeg() -> str | None:
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        import imageio_ffmpeg  # type: ignore

        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None


def find_ytdlp() -> list[str]:
    exe = shutil.which("yt-dlp")
    if exe:
        return [exe]
    return [sys.executable, "-m", "yt_dlp"]


def resolve_youtube_audio(query: str) -> tuple[str | None, str]:
    cmd = find_ytdlp() + [
        "--no-playlist",
        "--no-warnings",
        "-f",
        "bestaudio/best",
        "--get-title",
        "--get-url",
        f"ytsearch1:{query}",
    ]
    res = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        timeout=25,
        encoding="utf-8",
        errors="replace",
        **_subproc_kwargs(),
    )
    if res.returncode != 0:
        err = (res.stderr or "").strip()
        print(f"[MUSIC] yt-dlp error for '{query}': {err}", flush=True)
        return None, ""

    lines = [ln.strip() for ln in res.stdout.splitlines() if ln.strip()]
    if len(lines) >= 2:
        return lines[-1], lines[0]
    if len(lines) == 1 and lines[0].startswith("http"):
        return lines[0], query
    return None, ""


class MusicBridgeHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args) -> None:
        # Use client IP directly; BaseHTTPRequestHandler.address_string() runs blocking reverse DNS
        print(f"[HTTP] {self.client_address[0]} - {format % args}", flush=True)

    def _send_json(self, code: int, payload: dict) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        if parsed.path == "/ping":
            self._send_json(200, {"ok": True, "service": "kiwi-music-bridge"})
            return

        if parsed.path != "/stream":
            self._send_json(404, {"ok": False, "error": "Not found"})
            return

        params = parse_qs(parsed.query)
        query = (params.get("q") or [""])[0].strip()
        if not query:
            self._send_json(400, {"ok": False, "error": "Missing ?q=song"})
            return

        ffmpeg_exe = find_ffmpeg()
        if not ffmpeg_exe:
            self._send_json(500, {"ok": False, "error": "ffmpeg not found"})
            return

        print(f"[MUSIC] Searching: '{query}' ...", flush=True)
        audio_url, title = resolve_youtube_audio(query)
        if not audio_url:
            self._send_json(404, {"ok": False, "error": "Song not found"})
            return

        print(f"[MUSIC] Streaming: {title}", flush=True)
        ff_cmd = [
            ffmpeg_exe,
            "-nostdin",
            "-loglevel",
            "error",
            "-reconnect",
            "1",
            "-reconnect_streamed",
            "1",
            "-reconnect_delay_max",
            "5",
            "-i",
            audio_url,
            "-vn",
            "-acodec",
            "pcm_s16le",
            "-f",
            "s16le",
            "-ac",
            "1",
            "-ar",
            str(SAMPLE_RATE),
            "-af",
            (
                "highpass=f=180,"
                "equalizer=f=300:t=q:w=1.0:g=3.5,"
                "equalizer=f=1500:t=q:w=0.9:g=2.0,"
                "equalizer=f=5200:t=q:w=1.0:g=4.5,"
                "lowpass=f=7600,"
                "acompressor=threshold=-16dB:ratio=3.5:attack=4:release=50:makeup=3dB,"
                "alimiter=limit=0.92:attack=2:release=25"
            ),
            "pipe:1",
        ]

        proc = subprocess.Popen(
            ff_cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=8192,
            **_subproc_kwargs(),
        )

        try:
            self.send_response(200)
            self.send_header("Content-Type", "audio/L16; rate=16000; channels=1")
            self.send_header("X-Kiwi-Title", title[:80].encode("ascii", "ignore").decode("ascii"))
            self.send_header("Connection", "close")
            self.end_headers()

            assert proc.stdout is not None
            while True:
                chunk = proc.stdout.read(4096)
                if not chunk:
                    break
                # Ensure 2-byte sample alignment
                if len(chunk) & 1:
                    chunk = chunk[:-1]
                if not chunk:
                    continue
                self.wfile.write(chunk)
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            print("[MUSIC] Client disconnected (stopped).", flush=True)
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill()
            if proc.stderr:
                err_out = proc.stderr.read().decode("utf-8", "replace").strip()
                if err_out:
                    print(f"[FFMPEG] {err_out}", flush=True)


class ExclusiveThreadingHTTPServer(ThreadingHTTPServer):
    # Prevent Windows SO_REUSEADDR from letting multiple processes double-bind the same port
    allow_reuse_address = False

    def server_bind(self) -> None:
        if os.name == "nt" and hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


def main() -> None:
    stop_existing_instances()
    ffmpeg_exe = find_ffmpeg()
    ip = get_lan_ip()
    print("=" * 56, flush=True)
    print("  Kiwi Laptop Music Relay Bridge", flush=True)
    print(f"  PID: {os.getpid()}", flush=True)
    print(f"  Paste this URL in Kiwi Settings -> Music Bridge URL:", flush=True)
    print(f"    http://{ip}:{PORT}", flush=True)
    print(f"  ffmpeg: {ffmpeg_exe or 'MISSING (install imageio-ffmpeg)'}", flush=True)
    print("=" * 56, flush=True)

    server = None
    last_err: Exception | None = None
    for _ in range(5):
        try:
            server = ExclusiveThreadingHTTPServer(("0.0.0.0", PORT), MusicBridgeHandler)
            break
        except OSError as exc:
            last_err = exc
            time.sleep(0.5)
    if server is None:
        print(f"[MUSIC] FATAL: Could not bind 0.0.0.0:{PORT}: {last_err}", flush=True)
        sys.exit(1)

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[MUSIC] Server stopped.", flush=True)
        server.server_close()


if __name__ == "__main__":
    main()
