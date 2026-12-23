# Kiwi App Icons

## Active / Embedded Copies (DO NOT DELETE)
- `../src/web/assets/icon.h` (`18,471 B`) — Firmware-embedded `apple-touch-icon.png` served by `WebPortal.cpp` (`/apple-touch-icon.png`).
- `../react_ui/public/apple-touch-icon.png` (`2,948 B`) — Used by the Vite React UI build (`react_ui/index.html`).
- `../tools/web_dev/apple-touch-icon.png` (`2,948 B`) — Used by the local mock portal server (`tools/web_dev/server.py`).

## Design Sources & Variants in This Folder (`app_icons/`)
These files have zero build/code references and are kept here as design sources/variants:
- `icon_3d_glossy_1024.png` (`802,931 B`)
- `icon_tilted_1024.png` (`127,252 B`)
- `icon_straight_1024.png` (`113,927 B`)
- `icon_fullbleed_1024.png` (`85,687 B`)
- `icon_replacement.h` (`20,464 B`)
- `favicon.ico` (`8,337 B`), `apple-touch-icon-180.png` (`7,515 B`), `favicon-64.png` (`3,301 B`), `apple_touch_icon_opt.png` (`3,279 B`), `robot_icon_tilted.svg` (`2,451 B`), `robot_icon_straight.svg` (`2,363 B`), `favicon-32.png` (`1,397 B`)

To regenerate the UI bundle after editing icons or UI:
1. Run `npm run build` in `react_ui/` (creates `react_ui/dist/index.html`).
2. Run `python tools/web_dev/sync_react_to_cpp.py` to update `src/web/assets/dashboard_html_gz.h`.
