#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

echo "======================================================="
echo "   Building and Syncing React UI to C++ Firmware..."
echo "======================================================="

python3 tools/web_dev/sync_react_to_cpp.py

echo ""
echo "======================================================="
echo "   Sync Complete! You can now compile and flash."
echo "======================================================="
