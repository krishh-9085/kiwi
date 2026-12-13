@echo off
set "LNK_PATH=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\KiwiMusicBridge.lnk"
if exist "%LNK_PATH%" (
    del /f /q "%LNK_PATH%"
    echo [OK] Removed KiwiMusicBridge.lnk from Windows Startup.
) else (
    echo [INFO] Auto-start shortcut was not installed.
)

powershell -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"Name='pythonw.exe' OR Name='python.exe'\" | Where-Object { $_.CommandLine -like '*kiwi_music_server.py*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }"
echo [OK] Stopped background Kiwi Music Bridge server (if running).
pause
