@echo off
cd /d "%~dp0"
title Kiwi Robot - React UI Dev Server
echo =======================================================
echo    Starting Kiwi Robot Next-Gen React UI Portal...
echo =======================================================
echo.
if not exist "react_ui\node_modules" (
    echo Installing node dependencies for first time run...
    pushd react_ui
    call npm install
    if errorlevel 1 (
        popd
        echo [ERROR] npm install failed!
        pause
        exit /b 1
    )
    popd
)

echo Starting Vite dev server at http://localhost:5173 (pass --mock in Python server separately if needed)
pushd react_ui
call npm run dev -- --open
set DEV_ERR=%ERRORLEVEL%
popd
if not "%DEV_ERR%"=="0" (
    echo [ERROR] Vite dev server exited with code %DEV_ERR%.
)
pause
exit /b %DEV_ERR%
