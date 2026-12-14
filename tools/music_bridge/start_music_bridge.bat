@echo off
cd /d "%~dp0"
echo Checking yt-dlp and imageio-ffmpeg...
python -m pip show yt-dlp >nul 2>&1 || python -m pip install --upgrade yt-dlp
python -m pip show imageio-ffmpeg >nul 2>&1 || python -m pip install --upgrade imageio-ffmpeg
echo Stopping any old Kiwi Music Bridge instance...
powershell -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"Name='pythonw.exe' OR Name='python.exe'\" | Where-Object { $_.CommandLine -like '*kiwi_music_server.py*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }"
echo.
python kiwi_music_server.py
pause
