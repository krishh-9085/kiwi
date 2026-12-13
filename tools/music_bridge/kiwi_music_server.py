#!/usr/bin/env python3
"""Kiwi Laptop Music Relay Bridge.

Searches YouTube via yt-dlp and streams live 16 kHz 16-bit mono PCM audio
over local HTTP so Kiwi ESP32-S3 can play any song on its own speaker.
"""

from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

# When started via pythonw.exe (silent background autostart), stdout/stderr may be None
if sys.stdout is None or sys.stderr is None:
    _log_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "music_bridge.log")
    _log_file = open(_log_path, "a", encoding="utf-8", buffering=1)
    if sys.stdout is None:
        sys.stdout = _log_file
    if sys.stderr is None:
        sys.stderr = _log_file

PORT = int(os.environ.get("KIWI_MUSIC_PORT", "8765"))
SAMPLE_RATE = 16000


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
        print(f"[HTTP] {self.address_string()} - {format % args}", flush=True)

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
            "highpass=f=120,acompressor=threshold=-18dB:ratio=3:attack=5:release=60,volume=1.35",
            "pipe:1",
        ]

        proc = subprocess.Popen(
            ff_cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=8192,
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


def main() -> None:
    ffmpeg_exe = find_ffmpeg()
    ip = get_lan_ip()
    print("=" * 56, flush=True)
    print("  Kiwi Laptop Music Relay Bridge", flush=True)
    print(f"  Paste this URL in Kiwi Settings -> Music Bridge URL:", flush=True)
    print(f"    http://{ip}:{PORT}", flush=True)
    print(f"  ffmpeg: {ffmpeg_exe or 'MISSING (install imageio-ffmpeg)'}", flush=True)
    print("=" * 56, flush=True)
    server = ThreadingHTTPServer(("0.0.0.0", PORT), MusicBridgeHandler)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[MUSIC] Server stopped.", flush=True)
        server.server_close()


if __name__ == "__main__":
    main()
