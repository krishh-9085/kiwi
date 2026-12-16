import os
import shutil
import subprocess
import sys
import gzip
import tempfile

WORKSPACE = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
REACT_DIR = os.path.join(WORKSPACE, "react_ui")
DIST_HTML = os.path.join(REACT_DIR, "dist", "index.html")
SRC_WEB = os.path.join(WORKSPACE, "src", "web", "assets")


def format_progmem_header(var_name, data):
    lines = [
        "// Auto-generated pre-compressed gzip asset for Kiwi React Web Portal",
        "// Ultra-fast single-page React app bundled with vite-plugin-singlefile.",
        "#pragma once",
        "#include <Arduino.h>",
        f"const uint8_t {var_name}[] PROGMEM = {{",
    ]
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        hex_str = ", ".join(f"0x{b:02x}" for b in chunk)
        if i + 16 < len(data):
            lines.append(f"  {hex_str},")
        else:
            lines.append(f"  {hex_str}")
    lines.append("};")
    lines.append(f"const size_t {var_name}_LEN = sizeof({var_name});")
    lines.append("")
    return "\n".join(lines)


def build_react():
    print("Building React UI via 'npm run build'...")
    npm_cmd = shutil.which("npm.cmd" if os.name == "nt" else "npm") or shutil.which("npm")
    if not npm_cmd:
        print("Error: 'npm' executable not found on PATH.", file=sys.stderr)
        return False
    res = subprocess.run([npm_cmd, "run", "build"], cwd=REACT_DIR, shell=False)
    if res.returncode != 0:
        print(f"Error: React build failed with exit code {res.returncode}!", file=sys.stderr)
        return False
    return True


def sync_react_to_cpp():
    if not build_react():
        return False

    if not os.path.exists(DIST_HTML):
        print(f"Error: Expected built bundle not found at {DIST_HTML}", file=sys.stderr)
        return False

    with open(DIST_HTML, "rb") as f:
        raw_data = f.read()

    if not raw_data:
        print(f"Error: Built bundle {DIST_HTML} is empty!", file=sys.stderr)
        return False

    gz_data = gzip.compress(raw_data, compresslevel=9, mtime=0)
    header_content = format_progmem_header("DASHBOARD_HTML_GZ", gz_data)
    header_path = os.path.join(SRC_WEB, "dashboard_html_gz.h")

    # Safety backup of original html header if not already backed up
    bak_path = header_path + ".bak_classic"
    if not os.path.exists(bak_path) and os.path.exists(header_path):
        shutil.copy2(header_path, bak_path)
        print(f"Backed up original firmware UI to: {bak_path}")

    # Atomic write via temporary file in the same directory
    os.makedirs(SRC_WEB, exist_ok=True)
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w", encoding="utf-8", dir=SRC_WEB, prefix=".dashboard_html_gz_", suffix=".tmp", delete=False
        ) as tmp:
            tmp.write(header_content)
            tmp.flush()
            os.fsync(tmp.fileno())
            tmp_path = tmp.name
        os.replace(tmp_path, header_path)
    except Exception as exc:
        if tmp_path and os.path.exists(tmp_path):
            try:
                os.unlink(tmp_path)
            except OSError:
                pass
        print(f"Error writing {header_path}: {exc}", file=sys.stderr)
        return False

    print("React UI synced to C++ firmware successfully!")
    print(f"  Original single-file HTML bundle: {len(raw_data) / 1024:.1f} KB")
    print(f"  Gzipped PROGMEM payload size:     {len(gz_data) / 1024:.1f} KB")
    print(f"  Target Header: {header_path}")
    print("\nTip: Run 'sync_react_to_cpp.bat' anytime after UI edits to rebuild PROGMEM.")
    return True


if __name__ == "__main__":
    sys.exit(0 if sync_react_to_cpp() else 1)
