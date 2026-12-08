@echo off
rem Launch the Chain Captain OTP serial tool (auto-connects to COM4 by default).
rem Pass another port as the first argument, e.g.:  run.cmd COM3
setlocal
cd /d "%~dp0"

set "PORT=%~1"
if "%PORT%"=="" set "PORT=COM4"

python otp_tool.py --port %PORT%
if errorlevel 1 (
    echo.
    echo Failed to start. Is python on PATH and PySide6/pyserial installed?
    echo   python -m pip install pyserial PySide6
    pause
)
