@echo off
chcp 65001 >nul
setlocal EnableDelayedExpansion

cd /d "%~dp0"

echo ============================================================
echo   ArkEPass FreeRTOS Next - SPI-NAND First-Time Flasher
echo   (F1C100s / F1C200s A/B Universal Firmware Toolkit)
echo ============================================================
echo.

set "XFEL="
if exist "%~dp0xfel.exe" (
    set "XFEL=%~dp0xfel.exe"
) else (
    for %%I in (xfel.exe) do set "XFEL=%%~$PATH:I"
)

if not defined XFEL (
    echo [ERROR] xfel.exe not found in current folder or PATH.
    echo Please download official xfel from:
    echo   https://github.com/xboot/xfel/releases
    echo and place xfel.exe next to this script.
    pause
    exit /b 1
)

if not exist "%~dp0epass-universal.epu" (
    echo [ERROR] epass-universal.epu not found in current folder.
    pause
    exit /b 1
)

echo Using xfel: %XFEL%
echo.
echo Please put your ArkEPass into FEL mode first:
echo   1. Remove TF/SD card and power off the board.
echo   2. Hold the FEL button next to the power switch, then power on.
echo   3. Connect USB to PC (if first time on Windows, bind WinUSB via Zadig).
echo.
echo Select flash mode:
echo   [1] First-time Clean Flash (Recommended: wipe old config/FAT, enter First-Boot Wizard)
echo   [2] Upgrade Flash (Keep existing NAND data volume, update SPL A/B + Slot A)
echo   [3] Probe FEL SoC & SPI-NAND only (Read-only check)
echo   [0] Exit
echo.
set /p "CHOICE=Enter choice [1/2/3/0]: "

if "%CHOICE%"=="0" exit /b 0

if "%CHOICE%"=="3" (
    echo.
    "%XFEL%" version
    "%XFEL%" spinand
    pause
    exit /b %ERRORLEVEL%
)

set "CLEAN_FLAG="
if "%CHOICE%"=="1" set "CLEAN_FLAG=--factory-clean"
if not "%CHOICE%"=="1" if not "%CHOICE%"=="2" (
    echo Invalid choice.
    pause
    exit /b 1
)

rem Prefer Python multi-SoC flasher if available; fallback to direct xfel + certutil SHA-256
set "PYCMD="
where python >nul 2>&1 && set "PYCMD=python"
if not defined PYCMD (
    where py >nul 2>&1 && set "PYCMD=py -3"
)

if defined PYCMD (
    if exist "%~dp0flash_universal.py" (
        echo.
        echo [INFO] Running multi-SoC flash_universal.py ...
        %PYCMD% "%~dp0flash_universal.py" --xfel "%XFEL%" --epu "%~dp0epass-universal.epu" %CLEAN_FLAG%
        set "RC=!ERRORLEVEL!"
        echo.
        if "!RC!"=="0" (
            echo [SUCCESS] Flash complete and SHA-256 verified!
        ) else (
            echo [FAILED] Flash aborted with exit code !RC!.
        )
        pause
        exit /b !RC!
    )
)

rem Zero-Python fallback for F1C100s / F1C200s
echo.
echo [INFO] Python not found, using direct xfel.exe mode (F1C100s/F1C200s)...
if not exist "%~dp0epass-spl-nand.bin" (
    echo [ERROR] epass-spl-nand.bin missing.
    pause
    exit /b 1
)
if not exist "%~dp0epass-fw.epfw" (
    echo [ERROR] epass-fw.epfw missing.
    pause
    exit /b 1
)

"%XFEL%" version | findstr /I "0x00166300" >nul
if errorlevel 1 (
    echo [ERROR] No Allwinner F1C100s/F1C200s FEL device (0x00166300) detected!
    "%XFEL%" version
    pause
    exit /b 1
)

"%XFEL%" spinand || (pause & exit /b 1)
echo [flash] Writing SPL A (0x000000) and SPL B (0x020000)...
"%XFEL%" spinand write 0x0 "%~dp0epass-spl-nand.bin" || (pause & exit /b 1)
"%XFEL%" spinand write 0x20000 "%~dp0epass-spl-nand.bin" || (pause & exit /b 1)

if "%CHOICE%"=="1" (
    echo [flash] Erasing bootctrl A/B and full NAND data area...
    "%XFEL%" spinand erase 0x40000 0x40000 || (pause & exit /b 1)
    "%XFEL%" spinand erase 0x1100000 0x6f00000 || (pause & exit /b 1)
)

if exist "%~dp0epass-bootloader.epfw" (
    echo [flash] Writing Standalone Bootloader (0x80000)...
    "%XFEL%" spinand write 0x80000 "%~dp0epass-bootloader.epfw" || (pause & exit /b 1)
)

for %%A in ("%~dp0epass-fw.epfw") do set "FW_SIZE=%%~zA"
echo [flash] Writing FW Slot A (0x100000), !FW_SIZE! bytes...
"%XFEL%" spinand write 0x100000 "%~dp0epass-fw.epfw" || (pause & exit /b 1)

echo [flash] Reading back FW Slot A for SHA-256 verification...
set "RB_FILE=%TEMP%\epass_fw_readback.bin"
"%XFEL%" spinand read 0x100000 !FW_SIZE! "!RB_FILE!" || (pause & exit /b 1)

for /f "skip=1 delims=" %%H in ('certutil -hashfile "%~dp0epass-fw.epfw" SHA256') do if not defined H_SRC set "H_SRC=%%H"
for /f "skip=1 delims=" %%H in ('certutil -hashfile "!RB_FILE!" SHA256') do if not defined H_RB set "H_RB=%%H"
del /q "!RB_FILE!" >nul 2>&1

echo   SRC=!H_SRC!
echo   RB =!H_RB!
if /I not "!H_SRC!"=="!H_RB!" (
    echo [FATAL] SHA-256 readback mismatch!
    pause
    exit /b 1
)

echo [flash] SHA-256 VERIFIED OK! Rebooting board...
"%XFEL%" reset
echo.
echo [SUCCESS] Done! Device is booting into ArkEPass FreeRTOS Next.
pause
exit /b 0
