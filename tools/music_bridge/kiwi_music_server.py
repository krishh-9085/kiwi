#!/usr/bin/env python3
"""Kiwi Laptop Music Relay Bridge.

Searches YouTube via yt-dlp and streams live 16 kHz 16-bit mono PCM audio
over local HTTP so Kiwi ESP32-S3 can play any song on its own speaker.
"""

from __future__ import annotations

import json
import os
import queue
import shutil
import signal
import socket
import subprocess
import sys
import threading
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
_STREAM_LOCK = threading.Lock()


def log(msg: str) -> None:
    print(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] {msg}", flush=True)


def _subproc_kwargs(with_stdin: bool = True) -> dict:
    kw: dict = {"stdin": subprocess.DEVNULL} if with_stdin else {}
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


def resolve_youtube_track(query: str) -> tuple[str | None, str, bool]:
    """Return (watch_url, title, timed_out). Retries once on search timeout."""
    cmd = find_ytdlp() + [
        "--no-playlist",
        "--no-warnings",
        "--print",
        "%(id)s\t%(title)s",
        f"ytsearch1:{query}",
    ]
    for attempt in range(1, 3):
        try:
            res = subprocess.run(
                cmd,
                capture_output=True,
                text=True,
                timeout=6,
                encoding="utf-8",
                errors="replace",
                **_subproc_kwargs(),
            )
            if res.returncode != 0:
                err = (res.stderr or "").strip()
                log(f"[MUSIC] yt-dlp search error for '{query}': {err[-300:]}")
                return None, "", False

            for ln in res.stdout.splitlines():
                ln = ln.strip()
                if not ln:
                    continue
                if "\t" in ln:
                    vid, title = ln.split("\t", 1)
                    vid = vid.strip()
                    title = title.strip() or query
                    if vid:
                        return f"https://www.youtube.com/watch?v={vid}", title, False
                elif len(ln) >= 6 and " " not in ln:
                    return f"https://www.youtube.com/watch?v={ln}", query, False
            return None, "", False
        except subprocess.TimeoutExpired:
            log(f"[MUSIC] yt-dlp search timeout (attempt {attempt}/2) for '{query}'")
            if attempt == 2:
                return None, "", True
    return None, "", False


def _start_stderr_drain(proc: subprocess.Popen, label: str) -> list[str]:
    """Drain proc.stderr on a daemon thread so the pipe never fills and deadlocks."""
    tail: list[str] = []

    def _reader() -> None:
        if proc.stderr is None:
            return
        try:
            for raw_line in iter(proc.stderr.readline, b""):
                line = raw_line.decode("utf-8", "replace").rstrip()
                if line:
                    tail.append(line)
                    if len(tail) > 12:
                        del tail[:-12]
        except Exception:
            pass

    t = threading.Thread(target=_reader, daemon=True)
    t.start()
    return tail


def _stop_proc(proc: subprocess.Popen | None, label: str, err_lines: list[str] | None = None) -> None:
    """Terminate a child process cleanly without raising TimeoutExpired."""
    if proc is None:
        return
    if proc.poll() is None:
        try:
            proc.terminate()
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            try:
                proc.kill()
                proc.wait(timeout=2)
            except Exception:
                pass
        except Exception:
            pass
    if err_lines:
        log(f"[{label}] " + " | ".join(err_lines[-6:]))


class MusicBridgeHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args) -> None:
        # Use client IP directly; BaseHTTPRequestHandler.address_string() runs blocking reverse DNS
        log(f"[HTTP] {self.client_address[0]} - {format % args}")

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

        if not _STREAM_LOCK.acquire(blocking=False):
            log(f"[MUSIC] Rejecting concurrent stream for '{query}' (busy)")
            self._send_json(429, {"ok": False, "error": "stream_busy"})
            return

        req_start = time.monotonic()
        ytdlp_proc: subprocess.Popen | None = None
        ff_proc: subprocess.Popen | None = None
        ytdlp_err: list[str] = []
        ff_err: list[str] = []
        stop_ev: threading.Event | None = None
        try:
            log(f"[MUSIC] Searching: '{query}' ...")
            watch_url, title, timed_out = resolve_youtube_track(query)
            if timed_out:
                self._send_json(504, {"ok": False, "error": "search_timeout"})
                return
            if not watch_url:
                self._send_json(404, {"ok": False, "error": "Song not found"})
                return

            log(f"[MUSIC] Streaming (pipe): {title}")
            ytdlp_cmd = find_ytdlp() + [
                "--no-playlist",
                "--no-warnings",
                "--no-progress",
                "--quiet",
                "-f",
                "bestaudio/best",
                "-o",
                "-",
                watch_url,
            ]
            ff_cmd = [
                ffmpeg_exe,
                "-nostdin",
                "-loglevel",
                "error",
                "-i",
                "pipe:0",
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

            ytdlp_proc = subprocess.Popen(
                ytdlp_cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                **_subproc_kwargs(),
            )
            ytdlp_err = _start_stderr_drain(ytdlp_proc, "YTDLP")
            ff_proc = subprocess.Popen(
                ff_cmd,
                stdin=ytdlp_proc.stdout,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                bufsize=8192,
                **_subproc_kwargs(with_stdin=False),
            )
            ff_err = _start_stderr_drain(ff_proc, "FFMPEG")
            # Close parent's copy of ytdlp stdout so ytdlp receives broken-pipe if ffmpeg exits
            if ytdlp_proc.stdout is not None:
                ytdlp_proc.stdout.close()

            assert ff_proc.stdout is not None
            pcm_q: queue.Queue[bytes | None] = queue.Queue(maxsize=16)
            stop_ev = threading.Event()

            def _pump_stdout() -> None:
                try:
                    while not stop_ev.is_set():
                        data = ff_proc.stdout.read(4096)  # type: ignore[union-attr]
                        if not data:
                            break
                        while not stop_ev.is_set():
                            try:
                                pcm_q.put(data, timeout=0.5)
                                break
                            except queue.Full:
                                continue
                except Exception:
                    pass
                finally:
                    try:
                        pcm_q.put(None, timeout=0.5)
                    except queue.Full:
                        pass

            threading.Thread(target=_pump_stdout, daemon=True).start()

            # Shared deadline: search (<=12s) + first PCM (<=10s), headers always < 25s
            remaining = max(1.0, 24.0 - (time.monotonic() - req_start))
            first_wait = min(10.0, remaining)
            try:
                first_chunk = pcm_q.get(timeout=first_wait)
            except queue.Empty:
                log(f"[MUSIC] First PCM chunk timeout ({first_wait:.1f}s) for '{query}'")
                self._send_json(502, {"ok": False, "error": "stream_failed"})
                return

            if not first_chunk:
                log(f"[MUSIC] Stream failed before first PCM byte for '{query}'")
                self._send_json(502, {"ok": False, "error": "stream_failed"})
                return

            if len(first_chunk) == 1:
                try:
                    more = pcm_q.get(timeout=2.0)
                    if more:
                        first_chunk += more
                except queue.Empty:
                    pass

            if len(first_chunk) < 2:
                log(f"[MUSIC] Stream failed (insufficient PCM) for '{query}'")
                self._send_json(502, {"ok": False, "error": "stream_failed"})
                return

            self.send_response(200)
            self.send_header("Content-Type", "audio/L16; rate=16000; channels=1")
            self.send_header("X-Kiwi-Title", title[:80].encode("ascii", "ignore").decode("ascii"))
            self.send_header("Connection", "close")
            self.end_headers()

            carry = b""
            if len(first_chunk) & 1:
                carry = first_chunk[-1:]
                first_chunk = first_chunk[:-1]
            self.wfile.write(first_chunk)
            self.wfile.flush()

            # Stall watchdog: 10s (strictly below firmware 16s no-data timeout)
            while True:
                try:
                    chunk = pcm_q.get(timeout=10.0)
                except queue.Empty:
                    log(f"[MUSIC] Stream stall watchdog (10s no PCM) for '{query}'")
                    break
                if chunk is None:
                    break
                if carry:
                    chunk = carry + chunk
                    carry = b""
                if len(chunk) & 1:
                    carry = chunk[-1:]
                    chunk = chunk[:-1]
                if not chunk:
                    continue
                self.wfile.write(chunk)
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            log("[MUSIC] Client disconnected (stopped).")
        finally:
            if stop_ev is not None:
                stop_ev.set()
            _stop_proc(ff_proc, "FFMPEG", ff_err)
            _stop_proc(ytdlp_proc, "YTDLP", ytdlp_err)
            _STREAM_LOCK.release()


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
    log("=" * 56)
    log("  Kiwi Laptop Music Relay Bridge")
    log(f"  PID: {os.getpid()}")
    log(f"  Paste this URL in Kiwi Settings -> Music Bridge URL:")
    log(f"    http://{ip}:{PORT}")
    log(f"  ffmpeg: {ffmpeg_exe or 'MISSING (install imageio-ffmpeg)'}")
    log("=" * 56)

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
        log(f"[MUSIC] FATAL: Could not bind 0.0.0.0:{PORT}: {last_err}")
        sys.exit(1)

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        log("[MUSIC] Server stopped.")
        server.server_close()


if __name__ == "__main__":
    main()
