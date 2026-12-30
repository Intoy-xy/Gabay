@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "LAKBAY_SIMULATE=0"
set "LAKBAY_POWERSHELL=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
set "CHECK_ONLY="
set "SELECTED_PORT="
set "PAUSE_ON_ERROR="
if "%~1"=="" set "PAUSE_ON_ERROR=1"

:arguments
if "%~1"=="" goto :start
if /i "%~1"=="--demo" (
    set "LAKBAY_SIMULATE=1"
    shift
    goto :arguments
)
if /i "%~1"=="--check" (
    set "CHECK_ONLY=1"
    shift
    goto :arguments
)
if /i "%~1"=="--port" (
    if "%~2"=="" goto :port_required
    set "SELECTED_PORT=%~2"
    shift
    shift
    goto :arguments
)
if /i "%~1"=="--help" goto :usage
echo Unknown option. Run Start-Gabay.cmd --help for usage. >&2
exit /b 2

:start
if defined SELECTED_PORT set "LAKBAY_PORT=%SELECTED_PORT%"
if defined LAKBAY_PORT (
    "%LAKBAY_POWERSHELL%" -NoProfile -Command "if ($env:LAKBAY_PORT -notmatch '^COM[1-9][0-9]*$') { exit 1 }"
    if errorlevel 1 goto :port_required
)
pushd "%~dp0" || exit /b 1
if not exist "processor\server.py" goto :missing_files
if not exist "processor\requirements.txt" goto :missing_files
if not exist "webapp\index.html" goto :missing_files

if not defined CHECK_ONLY (
    "%LAKBAY_POWERSHELL%" -NoProfile -Command "if (Get-NetTCPConnection -State Listen -LocalPort 8000 -ErrorAction SilentlyContinue) { exit 1 }"
    if errorlevel 1 (
        echo Port 8000 is already in use. Close the previous server before launching again. >&2
        goto :failed
    )
)

set "LAKBAY_PYTHON=.venv\Scripts\python.exe"
if exist "%LAKBAY_PYTHON%" goto :dependencies
echo Creating the Gabay Python environment...
py -3 -c "import sys; raise SystemExit(not sys.version_info >= (3, 10))" >nul 2>&1
if not errorlevel 1 (
    py -3 -m venv .venv || goto :failed
    goto :dependencies
)
python -c "import sys; raise SystemExit(not sys.version_info >= (3, 10))" >nul 2>&1
if errorlevel 1 (
    echo Install Python 3.10 or newer for Windows and launch this file again. >&2
    goto :failed
)
python -m venv .venv || goto :failed

:dependencies
fc /b "processor\requirements.txt" ".venv\lakbay-requirements.txt" >nul 2>&1
if errorlevel 1 goto :install
"%LAKBAY_PYTHON%" -c "import fastapi, uvicorn, serial, numpy" >nul 2>&1
if not errorlevel 1 goto :network

:install
echo Installing Python dependencies. First setup requires internet access.
"%LAKBAY_PYTHON%" -m pip install --quiet --disable-pip-version-check --retries 2 --timeout 10 -r "processor\requirements.txt"
if errorlevel 1 goto :failed
copy /y "processor\requirements.txt" ".venv\lakbay-requirements.txt" >nul

:network
if "%LAKBAY_SIMULATE%"=="1" goto :demo
echo.
echo Gabay web and data server
echo Connect the main ESP32 with its USB data cable. Close PlatformIO Serial Monitor.
echo The ESP32 handles the display, buttons, buzzer and UWB ranging.
if defined LAKBAY_PORT echo Main ESP32 port: %LAKBAY_PORT%
echo Laptop dashboard: http://127.0.0.1:8000
echo Phone: Turn Bluetooth on, open Gabay and allow access nearby.
echo Keep the ESP32 on USB during the ride. Gabay connects automatically.
echo.
goto :launch

:demo
echo Gabay demo with simulated beacon readings
echo Open http://127.0.0.1:8000 in your browser.

:launch
if defined CHECK_ONLY (
    echo Setup check passed. The server was not started.
    popd
    exit /b 0
)

echo Keep this window open while using Gabay. Press Ctrl+C to stop the server.
set "PYTHONUNBUFFERED=1"
"%LAKBAY_PYTHON%" "processor\server.py"
if "%ERRORLEVEL%"=="-1073741510" goto :stopped
if errorlevel 1 goto :failed
:stopped
popd
exit /b 0

:usage
echo Usage: Start-Gabay.cmd [--demo] [--check] [--port COMx]
echo   --demo      Run locally with simulated stop beacons.
echo   Default     Start the dashboard and detect the onboard ESP32.
echo   --check     Prepare dependencies and check the installation without starting the server.
echo   --port COMx Use the specified main ESP32 port.
exit /b 0

:port_required
echo Supply the main ESP32 port from Device Manager, for example --port COM10. >&2
exit /b 2

:missing_files
echo Keep this file in the project folder beside processor and webapp. >&2

:failed
echo Gabay could not start. See the message above. >&2
popd
if defined PAUSE_ON_ERROR pause
exit /b 1
