<#
.SYNOPSIS
    Launch the ArkEPass-RTOS native PC Simulator (SDL2 + FFmpeg + LVGL 9) via WSLg.
.EXAMPLE
    .\tools\run_simulator.ps1 -Theme 0
    .\tools\run_simulator.ps1 -Theme 1 -FelFirstBoot
    .\tools\run_simulator.ps1 -Theme 2 -Headless -Duration 6 -Record /tmp/endfield.mp4
#>
param(
    [int]$Theme = -1,
    [int]$BootStyle = -1,
    [switch]$FelFirstBoot,
    [switch]$Headless,
    [string]$Record = "",
    [double]$Duration = 0,
    [string]$Script = "",
    [switch]$Rebuild
)

$ErrorActionPreference = "Stop"
$repoWsl = "/mnt/d/Project_Folder/ArkEpass-RTOS"

$argsList = @()
if ($Theme -ge 0 -and $Theme -le 5) { $argsList += "--theme"; $argsList += "$Theme" }
if ($BootStyle -ge 0 -and $BootStyle -le 1) { $argsList += "--boot-style"; $argsList += "$BootStyle" }
if ($FelFirstBoot) { $argsList += "--fel-first-boot" }
if ($Headless)     { $argsList += "--headless" }
if ($Record -ne "") { $argsList += "--record"; $argsList += "'$Record'" }
if ($Duration -gt 0) { $argsList += "--duration"; $argsList += "$Duration" }
if ($Script -ne "") { $argsList += "--script"; $argsList += "'$Script'" }

$simArgs = $argsList -join " "
$buildCmd = if ($Rebuild) {
    "cmake -B build-sim -DEPASS_BUILD_SIMULATOR=ON && cmake --build build-sim -j && "
} else {
    "if [ ! -x build-sim/arkepass-sim ]; then cmake -B build-sim -DEPASS_BUILD_SIMULATOR=ON && cmake --build build-sim -j; fi && "
}

wsl -e bash -lc "cd '$repoWsl' && ${buildCmd}./build-sim/arkepass-sim $simArgs"
exit $LASTEXITCODE
