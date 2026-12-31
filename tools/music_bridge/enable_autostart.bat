@echo off
cd /d "%~dp0"
echo Installing/checking required Python packages (yt-dlp, imageio-ffmpeg)...
python -m pip show yt-dlp >nul 2>&1 || python -m pip install --upgrade yt-dlp
python -m pip show imageio-ffmpeg >nul 2>&1 || python -m pip install --upgrade imageio-ffmpeg

set "STARTUP_DIR=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup"
set "LNK_PATH=%STARTUP_DIR%\KiwiMusicBridge.lnk"
set "VBS_PATH=%~dp0launch_silent.vbs"

powershell -NoProfile -Command "$ws = New-Object -ComObject WScript.Shell; $s = $ws.CreateShortcut('%LNK_PATH%'); $s.TargetPath = 'wscript.exe'; $s.Arguments = '\"%VBS_PATH%\"'; $s.WorkingDirectory = '%~dp0'; $s.WindowStyle = 7; $s.Save()"
powershell -NoProfile -Command "$p='HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\StartupFolder'; if(-not (Test-Path $p)){New-Item -Path $p -Force|Out-Null}; Set-ItemProperty -Path $p -Name 'KiwiMusicBridge.lnk' -Type Binary -Value ([byte[]](2,0,0,0,0,0,0,0,0,0,0,0))"

echo.
echo [OK] Auto-start enabled in Windows Startup:
echo      %LNK_PATH%
echo.
echo Stopping any old Kiwi Music Bridge instance before starting fresh...
powershell -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"Name='pythonw.exe' OR Name='python.exe'\" | Where-Object { $_.CommandLine -like '*kiwi_music_server.py*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }"
echo Starting Kiwi Music Bridge in the background now...
wscript.exe "%VBS_PATH%"
timeout /t 2 /nobreak >nul
powershell -NoProfile -Command "try { $r = Invoke-RestMethod -Uri 'http://127.0.0.1:8765/ping' -TimeoutSec 3; if ($r.ok) { Write-Host '[OK] Bridge health check passed: http://127.0.0.1:8765/ping' -ForegroundColor Green } } catch { Write-Host '[WARN] Bridge did not answer /ping yet; check music_bridge.log' -ForegroundColor Yellow }"

for /f "delims=" %%i in ('python -c "import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.connect(('8.8.8.8',80)); print(s.getsockname()[0]); s.close()" 2^>nul') do set "LAN_IP=%%i"
if "%LAN_IP%"=="" set "LAN_IP=127.0.0.1"
echo.
echo ========================================================
echo   Kiwi Music Bridge is now running in the background!
echo   URL for Kiwi Settings: http://%LAN_IP%:8765
echo ========================================================
pause
