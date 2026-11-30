#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

echo "======================================================="
echo "   Starting Kiwi Robot Next-Gen React UI Portal..."
echo "======================================================="

if [ ! -d "react_ui/node_modules" ]; then
  echo "Installing node dependencies for first time run..."
  (cd react_ui && npm install)
fi

echo "Starting Vite dev server at http://localhost:5173"
cd react_ui
npm run dev
