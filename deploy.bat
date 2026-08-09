@echo off
setlocal EnableExtensions

for /F %%A in ('echo prompt $E ^| cmd') do set "ESC=%%A"

:: ── Admin check ─────────────────────────────────────────────
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo %ESC%[31m[ERROR] Administrator privileges required. Right-click deploy.bat and "Run as administrator".%ESC%[0m
    pause
    exit /b 1
)

set "ROOT=%~dp0"
set "BUILD_CONFIG=Debug"
set "SERVICE_NAME=Aegis0"
set "DRIVER_PATH=%ROOT%driver\x64\%BUILD_CONFIG%\AegisDriver.sys"
set "CLIENT_EXE=%ROOT%client\target\release\aegis_client.exe"
set "TARGET_PID=1234"

:: ── [1/5] Build client ──────────────────────────────────────
echo [1/5] Building Rust client (release)...
pushd "%ROOT%client"
cargo build --release
if %errorlevel% neq 0 (
    echo %ESC%[31m[ERROR] cargo build failed.%ESC%[0m
    popd
    pause
    exit /b 1
)
popd

:: ── [2/5] Clean any previously loaded service ───────────────
echo [2/5] Removing previous %SERVICE_NAME% service, if any...
sc stop %SERVICE_NAME% >nul 2>&1
sc delete %SERVICE_NAME% >nul 2>&1

:: ── [3/5] Register driver service ───────────────────────────
echo [3/5] Registering %SERVICE_NAME% (%DRIVER_PATH%)...
if not exist "%DRIVER_PATH%" (
    echo %ESC%[31m[ERROR] Driver binary not found: %DRIVER_PATH%%ESC%[0m
    echo         Build the AegisDriver Visual Studio project first ^(see README_BUILD.md^).
    pause
    exit /b 1
)
sc create %SERVICE_NAME% type= kernel binPath= "%DRIVER_PATH%"
if %errorlevel% neq 0 (
    echo %ESC%[31m[ERROR] sc create failed.%ESC%[0m
    pause
    exit /b 1
)

:: ── [4/5] Start driver ───────────────────────────────────────
echo [4/5] Starting %SERVICE_NAME%...
sc start %SERVICE_NAME%
if %errorlevel% neq 0 (
    echo %ESC%[31m[ERROR] sc start failed. Check test-signing mode ^(bcdedit /set testsigning on^) and the driver signature.%ESC%[0m
    pause
    exit /b 1
)

:: ── [5/5] Run client ─────────────────────────────────────────
echo [5/5] Running client against PID %TARGET_PID%...
if not exist "%CLIENT_EXE%" (
    echo %ESC%[31m[ERROR] Client binary not found: %CLIENT_EXE%%ESC%[0m
    pause
    exit /b 1
)
"%CLIENT_EXE%" %TARGET_PID%

pause
