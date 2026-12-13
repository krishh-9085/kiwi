@echo off
cd /d "%~dp0"
echo Checking yt-dlp and imageio-ffmpeg...
python -m pip show yt-dlp >nul 2>&1 || python -m pip install --upgrade yt-dlp
python -m pip show imageio-ffmpeg >nul 2>&1 || python -m pip install --upgrade imageio-ffmpeg
echo.
python kiwi_music_server.py
pause
