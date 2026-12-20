@echo off
chcp 65001 >nul
setlocal EnableDelayedExpansion

cd /d "%~dp0"

echo ============================================================
echo   ArkEPass FreeRTOS Next - SPI-NAND 命令行备用烧录脚本
echo   (全志 F1C100s / F1C200s A/B 通用固件工具包)
echo ============================================================
echo.
if exist "%~dp0ArkEPass-Flasher.exe" (
    echo [提示] 推荐直接双击同目录下的图形化烧录软件：ArkEPass-Flasher.exe
    echo        本脚本仅作为命令行备用方式。
    echo.
)

set "XFEL="
if exist "%~dp0xfel.exe" (
    set "XFEL=%~dp0xfel.exe"
) else (
    for %%I in (xfel.exe) do set "XFEL=%%~$PATH:I"
)

if not defined XFEL (
    echo [错误] 当前目录或系统 PATH 中未找到 xfel.exe。
    echo 请确保已完整解压发行版压缩包，或前往下载官方 xfel：
    echo   https://github.com/xboot/xfel/releases
    pause
    exit /b 1
)

if exist "%~dp0xfel.exe" (
    if not exist "%~dp0libusb-1.0.dll" (
        echo [错误] 同目录缺少 libusb-1.0.dll，xfel.exe 无法运行！
        echo 请确保已完整解压整个工具包，不要只单独复制 exe 文件。
        pause
        exit /b 1
    )
)

if not exist "%~dp0epass-universal.epu" (
    echo [错误] 当前目录未找到固件包 epass-universal.epu。
    pause
    exit /b 1
)

echo 使用烧录工具：%XFEL%
echo.
echo 请先让通行证进入全志 FEL 刷机模式：
echo   1. 拔出 TF 卡并关闭电源开关；
echo   2. 按住电源开关旁的 FEL 按键不放，拨通电源后松开；
echo   3. 连接电脑 USB（首次使用请运行 Drivers\zadig-2.9.exe 安装 WinUSB 驱动）。
echo.
echo 请选择操作模式：
echo   [1] 首次全新烧录（推荐：清空旧配置与数据区，写入 SPL + 中文 Bootloader + 系统，开机进校准向导）
echo   [2] 保留数据升级（仅更新 SPL A/B + Bootloader + Slot A，保留现有干员素材与设置）
echo   [3] 仅探测 FEL 主控芯片与 SPI-NAND 型号（只读检测）
echo   [0] 退出
echo.
set /p "CHOICE=请输入序号 [1/2/3/0]: "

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
    echo [错误] 无效的选项。
    pause
    exit /b 1
)

rem 优先使用 Python 通用多芯片烧录器；无 Python 环境时自动回退至 xfel + certutil
set "PYCMD="
where python >nul 2>&1 && set "PYCMD=python"
if not defined PYCMD (
    where py >nul 2>&1 && set "PYCMD=py -3"
)

if defined PYCMD (
    if exist "%~dp0flash_universal.py" (
        echo.
        echo [信息] 正在调用多芯片通用烧录器 flash_universal.py ...
        %PYCMD% "%~dp0flash_universal.py" --xfel "%XFEL%" --epu "%~dp0epass-universal.epu" %CLEAN_FLAG%
        set "RC=!ERRORLEVEL!"
        echo.
        if "!RC!"=="0" (
            echo [成功] 烧录完成且 SHA-256 逐字节回读校验通过！
        ) else (
            echo [失败] 烧录中止，错误码 !RC!。
        )
        pause
        exit /b !RC!
    )
)

rem 免 Python 直接烧录模式（F1C100s / F1C200s）
echo.
echo [信息] 未检测到 Python，使用免依赖 xfel.exe 直接烧录模式（F1C100s / F1C200s）...
if not exist "%~dp0epass-spl-nand.bin" (
    echo [错误] 缺少 epass-spl-nand.bin。
    pause
    exit /b 1
)
if not exist "%~dp0epass-fw.epfw" (
    echo [错误] 缺少 epass-fw.epfw。
    pause
    exit /b 1
)

"%XFEL%" version | findstr /I "0x00166300" >nul
if errorlevel 1 (
    echo [错误] 未检测到全志 F1C100s/F1C200s FEL 设备（0x00166300）！
    echo 请检查数据线连接，或先使用 Drivers\zadig-2.9.exe 为 1F3A:EFE8 安装 WinUSB 驱动。
    "%XFEL%" version
    pause
    exit /b 1
)

"%XFEL%" spinand || (pause & exit /b 1)
echo [1/5] 正在写入 SPL A (0x000000) 与 SPL B (0x020000)...
"%XFEL%" spinand write 0x0 "%~dp0epass-spl-nand.bin" || (pause & exit /b 1)
"%XFEL%" spinand write 0x20000 "%~dp0epass-spl-nand.bin" || (pause & exit /b 1)

if "%CHOICE%"=="1" (
    echo [2/5] 正在清空旧配置区与 NAND 数据区（首次全新烧录）...
    "%XFEL%" spinand erase 0x40000 0x40000 || (pause & exit /b 1)
    "%XFEL%" spinand erase 0x1100000 0x6f00000 || (pause & exit /b 1)
) else (
    echo [2/5] 保留数据升级模式，跳过数据区擦除。
)

if exist "%~dp0epass-bootloader.epfw" (
    echo [3/5] 正在写入独立中文 Bootloader (0x080000)...
    "%XFEL%" spinand write 0x80000 "%~dp0epass-bootloader.epfw" || (pause & exit /b 1)
)

for %%A in ("%~dp0epass-fw.epfw") do set "FW_SIZE=%%~zA"
echo [4/5] 正在写入主系统 Slot A (0x100000)，大小 !FW_SIZE! 字节...
"%XFEL%" spinand write 0x100000 "%~dp0epass-fw.epfw" || (pause & exit /b 1)

echo [5/5] 正在全量回读 Slot A 并进行 SHA-256 校验...
set "RB_FILE=%TEMP%\epass_fw_readback.bin"
"%XFEL%" spinand read 0x100000 !FW_SIZE! "!RB_FILE!" || (pause & exit /b 1)

for /f "skip=1 delims=" %%H in ('certutil -hashfile "%~dp0epass-fw.epfw" SHA256') do if not defined H_SRC set "H_SRC=%%H"
for /f "skip=1 delims=" %%H in ('certutil -hashfile "!RB_FILE!" SHA256') do if not defined H_RB set "H_RB=%%H"
del /q "!RB_FILE!" >nul 2>&1

echo   原始校验: !H_SRC!
echo   回读校验: !H_RB!
if /I not "!H_SRC!"=="!H_RB!" (
    echo [严重错误] SHA-256 回读校验不一致，请重新烧录！
    pause
    exit /b 1
)

echo [完成] SHA-256 校验 100%% 一致！正在重启设备...
"%XFEL%" reset
echo.
echo [成功] 烧录已完成，设备正在启动进入 ArkEPass FreeRTOS Next。
pause
exit /b 0
