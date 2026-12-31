<#
.SYNOPSIS
    Lightweight self-updater for ArkEPass Server B (arkepass-asset-node on Windows + NSSM).
.DESCRIPTION
    Compatible with Windows PowerShell 5.1 and PowerShell 7+.
    Checks origin/<Branch> for changes under deploy/mirror/, runs Go unit tests and builds
    a candidate binary before stopping the service, backs up the previous binary, swaps
    atomically, verifies /healthz, and automatically rolls back on startup/health failure.
#>
[CmdletBinding()]
param(
    [string]$RepoDir     = "F:\ArkEPass-AssetNode\src\ArkEpass-RTOS",
    [string]$BinPath     = "F:\ArkEPass-AssetNode\bin\arkepass-asset-node.exe",
    [string]$ServiceName = "ArkEPassAssetNode",
    [string]$HealthUrl   = "http://127.0.0.1:18081/healthz",
    [string]$Branch      = "main",
    [string]$LogFile     = "F:\ArkEPass-AssetNode\logs\auto-update.log",
    [switch]$Force,
    [switch]$DryRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$MaxLogBytes = 2 * 1024 * 1024
$MutexName   = "Global\ArkEPassAssetNodeAutoUpdate"
$script:ExitCode = 0

function Get-RotatedLogPath {
    param([string]$Path)
    if ($Path.EndsWith(".log", [System.StringComparison]::OrdinalIgnoreCase)) {
        return $Path.Substring(0, $Path.Length - 4) + ".1.log"
    }
    return $Path + ".1.log"
}

function Rotate-LogIfNeeded {
    if ([string]::IsNullOrWhiteSpace($LogFile)) {
        return
    }
    try {
        if (Test-Path -LiteralPath $LogFile) {
            $info = Get-Item -LiteralPath $LogFile -ErrorAction Stop
            if ($info.Length -gt $MaxLogBytes) {
                $rotated = Get-RotatedLogPath -Path $LogFile
                if (Test-Path -LiteralPath $rotated) {
                    Remove-Item -LiteralPath $rotated -Force -ErrorAction SilentlyContinue
                }
                Move-Item -LiteralPath $LogFile -Destination $rotated -Force -ErrorAction Stop
            }
        }
    } catch {
        # Best-effort rotation; never block updates on log rotation error.
    }
}

function Write-Log {
    param(
        [string]$Message,
        [string]$Level = "INFO"
    )
    $ts = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
    $line = "[$ts] [$Level] $Message"
    Write-Host $line
    if ([string]::IsNullOrWhiteSpace($LogFile)) {
        return
    }
    try {
        $logDir = Split-Path -Parent $LogFile
        if (-not [string]::IsNullOrWhiteSpace($logDir) -and -not (Test-Path -LiteralPath $logDir)) {
            New-Item -ItemType Directory -Path $logDir -Force | Out-Null
        }
        Rotate-LogIfNeeded
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::AppendAllText($LogFile, $line + [Environment]::NewLine, $utf8NoBom)
    } catch {
        # Avoid crashing if log file cannot be written.
    }
}

function Ensure-ToolEnvironment {
    $extraPaths = @(
        "C:\Program Files\Go\bin",
        "C:\Program Files\Git\cmd",
        "C:\Program Files\Git\bin",
        "C:\Program Files (x86)\Git\cmd"
    )
    $currentParts = @()
    if (-not [string]::IsNullOrWhiteSpace($env:PATH)) {
        $currentParts = $env:PATH -split ";"
    }
    foreach ($dir in $extraPaths) {
        if (Test-Path -LiteralPath $dir) {
            $exists = $false
            foreach ($part in $currentParts) {
                if ($part.Trim().TrimEnd("\").Equals($dir.TrimEnd("\"), [System.StringComparison]::OrdinalIgnoreCase)) {
                    $exists = $true
                    break
                }
            }
            if (-not $exists) {
                if ([string]::IsNullOrWhiteSpace($env:PATH)) {
                    $env:PATH = $dir
                } else {
                    $env:PATH = "$dir;$env:PATH"
                }
                $currentParts = @($dir) + $currentParts
            }
        }
    }
    if ([string]::IsNullOrWhiteSpace($env:GOPROXY)) {
        $env:GOPROXY = "https://goproxy.cn,direct"
    }
}

function Invoke-NativeCommand {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$WorkingDirectory = ""
    )
    $pushed = $false
    if (-not [string]::IsNullOrWhiteSpace($WorkingDirectory)) {
        Push-Location -LiteralPath $WorkingDirectory
        $pushed = $true
    }
    $prevEap = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"
        $output = & $FilePath @Arguments 2>&1
        $code = $LASTEXITCODE
        $lines = @()
        if ($null -ne $output) {
            foreach ($item in $output) {
                $lines += [string]$item
            }
        }
        return [PSCustomObject]@{
            ExitCode = $code
            Output   = ($lines -join [Environment]::NewLine).Trim()
            Lines    = $lines
        }
    } finally {
        $ErrorActionPreference = $prevEap
        if ($pushed) {
            Pop-Location
        }
    }
}

function Wait-ServiceStoppedAndUnlocked {
    param(
        [string]$Name,
        [string]$ExecutablePath,
        [int]$TimeoutSeconds = 20
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        $svc = Get-Service -Name $Name -ErrorAction SilentlyContinue
        $svcStopped = ($null -eq $svc) -or ($svc.Status -eq [System.ServiceProcess.ServiceControllerStatus]::Stopped)
        if ($svcStopped) {
            if (-not (Test-Path -LiteralPath $ExecutablePath)) {
                return $true
            }
            try {
                $fs = [System.IO.File]::Open(
                    $ExecutablePath,
                    [System.IO.FileMode]::Open,
                    [System.IO.FileAccess]::ReadWrite,
                    [System.IO.FileShare]::None
                )
                $fs.Close()
                $fs.Dispose()
                return $true
            } catch {
                # Executable handle is still held by exiting process.
            }
        }
        Start-Sleep -Milliseconds 500
    }
    return $false
}

function Test-HealthEndpoint {
    param(
        [string]$Url,
        [int]$TimeoutSeconds = 20
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        try {
            $resp = Invoke-WebRequest -Uri $Url -UseBasicParsing -TimeoutSec 3 -ErrorAction Stop
            $statusCode = [int]$resp.StatusCode
            $body = ""
            if ($resp.Content -is [byte[]]) {
                $body = [System.Text.Encoding]::UTF8.GetString($resp.Content)
            } elseif ($null -ne $resp.Content) {
                $body = [string]$resp.Content
            }
            if ($statusCode -eq 200 -and $body.IndexOf("arkepass-asset-node", [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                return $true
            }
        } catch {
            # Retry until timeout expires.
        }
        Start-Sleep -Seconds 1
    }
    return $false
}

function Invoke-AutoUpdate {
    $mutex = $null
    $hasMutex = $false

    try {
        $mutex = New-Object System.Threading.Mutex($false, $MutexName)
        try {
            $hasMutex = $mutex.WaitOne(0)
        } catch [System.Threading.AbandonedMutexException] {
            $hasMutex = $true
        }
        if (-not $hasMutex) {
            Write-Log "Another auto-update instance is already running ($MutexName); skipping this run."
            $script:ExitCode = 0
            return
        }

        Ensure-ToolEnvironment

        if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
            Write-Log "git executable not found in PATH." "ERROR"
            $script:ExitCode = 1
            return
        }
        if (-not (Get-Command go -ErrorAction SilentlyContinue)) {
            Write-Log "go executable not found in PATH." "ERROR"
            $script:ExitCode = 1
            return
        }
        if (-not (Test-Path -LiteralPath $RepoDir)) {
            Write-Log "Repository directory does not exist: $RepoDir" "ERROR"
            $script:ExitCode = 1
            return
        }

        $mirrorDir = Join-Path $RepoDir "deploy\mirror"
        if (-not (Test-Path -LiteralPath $mirrorDir)) {
            Write-Log "Mirror directory does not exist: $mirrorDir" "ERROR"
            $script:ExitCode = 1
            return
        }

        # Refuse to overwrite if working tree has local uncommitted changes.
        $statusRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty")
        if ($statusRes.ExitCode -ne 0) {
            Write-Log "git status failed: $($statusRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }
        if (-not [string]::IsNullOrWhiteSpace($statusRes.Output)) {
            Write-Log "Working tree in $RepoDir has uncommitted changes; refusing to overwrite and exiting safely." "WARN"
            $script:ExitCode = 0
            return
        }

        $fetchRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "fetch", "origin", $Branch, "--quiet")
        if ($fetchRes.ExitCode -ne 0) {
            Write-Log "git fetch origin $Branch failed: $($fetchRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }

        $headRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "rev-parse", "HEAD")
        $remoteRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "rev-parse", "origin/$Branch")
        if ($headRes.ExitCode -ne 0 -or $remoteRes.ExitCode -ne 0) {
            Write-Log "Failed to resolve HEAD or origin/$Branch." "ERROR"
            $script:ExitCode = 1
            return
        }

        $localSha = $headRes.Output.Trim()
        $remoteSha = $remoteRes.Output.Trim()

        if ($localSha -eq $remoteSha -and -not $Force) {
            $script:ExitCode = 0
            return
        }

        $diffRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "diff", "--name-only", "$localSha..$remoteSha", "--", "deploy/mirror/")
        if ($diffRes.ExitCode -ne 0) {
            Write-Log "git diff failed: $($diffRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }
        $mirrorChanged = -not [string]::IsNullOrWhiteSpace($diffRes.Output)

        if (-not $mirrorChanged -and -not $Force) {
            if ($DryRun) {
                Write-Log "[DRY-RUN] No changes under deploy/mirror/ ($localSha -> $remoteSha). Would fast-forward source only without rebuilding or restarting $ServiceName."
                $script:ExitCode = 0
                return
            }
            $pullOnlyRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "pull", "--ff-only", "origin", $Branch)
            if ($pullOnlyRes.ExitCode -ne 0) {
                Write-Log "git pull --ff-only failed: $($pullOnlyRes.Output)" "ERROR"
                $script:ExitCode = 1
                return
            }
            Write-Log "Synced source ($localSha -> $remoteSha) with no changes under deploy/mirror/; skipped rebuild and service restart."
            $script:ExitCode = 0
            return
        }

        $newBin = "$BinPath.new.exe"
        $bakBin = "$BinPath.bak"

        if ($DryRun) {
            Write-Log "[DRY-RUN] Update needed ($localSha -> $remoteSha, mirrorChanged=$mirrorChanged, force=$Force)."
            Write-Log "[DRY-RUN] 1. git -C $RepoDir pull --ff-only origin $Branch"
            Write-Log "[DRY-RUN] 2. go test ./internal/assetsync/... ./internal/fwsync/... ./internal/storeutil/... (cwd=$mirrorDir)"
            Write-Log "[DRY-RUN] 3. go build -o $newBin ./cmd/arkepass-asset-node (GOPROXY=$($env:GOPROXY))"
            Write-Log "[DRY-RUN] 4. Stop-Service $ServiceName -> backup $BinPath to $bakBin -> move $newBin to $BinPath -> Start-Service $ServiceName"
            Write-Log "[DRY-RUN] 5. Poll $HealthUrl (up to 20s) and auto-rollback from $bakBin on failure."
            $script:ExitCode = 0
            return
        }

        Write-Log "Starting arkepass-asset-node update ($localSha -> $remoteSha, force=$Force, GOPROXY=$($env:GOPROXY))."

        $pullRes = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "pull", "--ff-only", "origin", $Branch)
        if ($pullRes.ExitCode -ne 0) {
            Write-Log "git pull --ff-only origin $Branch failed: $($pullRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }

        $binDir = Split-Path -Parent $BinPath
        if (-not [string]::IsNullOrWhiteSpace($binDir) -and -not (Test-Path -LiteralPath $binDir)) {
            New-Item -ItemType Directory -Path $binDir -Force | Out-Null
        }
        if (Test-Path -LiteralPath $newBin) {
            Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
        }

        Write-Log "Running Go tests in $mirrorDir..."
        $testRes = Invoke-NativeCommand -FilePath "go" -Arguments @("test", "./internal/assetsync/...", "./internal/fwsync/...", "./internal/storeutil/...") -WorkingDirectory $mirrorDir
        if ($testRes.ExitCode -ne 0) {
            if (Test-Path -LiteralPath $newBin) {
                Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
            }
            if ($localSha -ne $remoteSha) {
                $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
            }
            Write-Log "go test failed; running service untouched. Output: $($testRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }

        Write-Log "Building candidate binary $newBin..."
        $buildRes = Invoke-NativeCommand -FilePath "go" -Arguments @("build", "-o", $newBin, "./cmd/arkepass-asset-node") -WorkingDirectory $mirrorDir
        if ($buildRes.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $newBin)) {
            if (Test-Path -LiteralPath $newBin) {
                Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
            }
            if ($localSha -ne $remoteSha) {
                $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
            }
            Write-Log "go build failed; running service untouched. Output: $($buildRes.Output)" "ERROR"
            $script:ExitCode = 1
            return
        }

        # Stop service and wait for binary handle release.
        Write-Log "Stopping service $ServiceName..."
        try {
            $svc = Get-Service -Name $ServiceName -ErrorAction Stop
            if ($svc.Status -ne [System.ServiceProcess.ServiceControllerStatus]::Stopped) {
                Stop-Service -Name $ServiceName -Force -ErrorAction Stop
            }
        } catch {
            Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
            if ($localSha -ne $remoteSha) {
                $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
            }
            Write-Log "Failed to stop service ${ServiceName}: $($_.Exception.Message)" "ERROR"
            $script:ExitCode = 1
            return
        }

        if (-not (Wait-ServiceStoppedAndUnlocked -Name $ServiceName -ExecutablePath $BinPath -TimeoutSeconds 20)) {
            Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
            if ($localSha -ne $remoteSha) {
                $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
            }
            Write-Log "Timed out waiting for $ServiceName to stop and release $BinPath; aborting swap and attempting to restart existing binary." "ERROR"
            try { Start-Service -Name $ServiceName -ErrorAction SilentlyContinue } catch { }
            $script:ExitCode = 1
            return
        }

        $hasBackup = $false
        try {
            if (Test-Path -LiteralPath $BinPath) {
                Copy-Item -LiteralPath $BinPath -Destination $bakBin -Force -ErrorAction Stop
                $hasBackup = $true
            }
            Move-Item -LiteralPath $newBin -Destination $BinPath -Force -ErrorAction Stop
        } catch {
            Write-Log "Failed to swap binary into ${BinPath}: $($_.Exception.Message)" "ERROR"
            if ($hasBackup -and (Test-Path -LiteralPath $bakBin)) {
                try {
                    Copy-Item -LiteralPath $bakBin -Destination $BinPath -Force -ErrorAction Stop
                    Start-Service -Name $ServiceName -ErrorAction SilentlyContinue
                } catch { }
            }
            if (Test-Path -LiteralPath $newBin) {
                Remove-Item -LiteralPath $newBin -Force -ErrorAction SilentlyContinue
            }
            if ($localSha -ne $remoteSha) {
                $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
            }
            $script:ExitCode = 1
            return
        }

        Write-Log "Starting service $ServiceName with new binary..."
        $startOk = $true
        try {
            Start-Service -Name $ServiceName -ErrorAction Stop
        } catch {
            $startOk = $false
            Write-Log "Start-Service $ServiceName failed: $($_.Exception.Message)" "ERROR"
        }

        $healthOk = $false
        if ($startOk) {
            $healthOk = Test-HealthEndpoint -Url $HealthUrl -TimeoutSeconds 20
        }

        if ($startOk -and $healthOk) {
            Write-Log "Update succeeded ($localSha -> $remoteSha); health check passed at $HealthUrl."
            $script:ExitCode = 0
            return
        }

        # Automatic rollback on startup or healthcheck failure.
        Write-Log "New binary failed startup/health check at $HealthUrl (startOk=$startOk, healthOk=$healthOk). Initiating automatic rollback..." "ERROR"
        try {
            Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue
        } catch { }
        $null = Wait-ServiceStoppedAndUnlocked -Name $ServiceName -ExecutablePath $BinPath -TimeoutSeconds 20

        if ($hasBackup -and (Test-Path -LiteralPath $bakBin)) {
            try {
                Copy-Item -LiteralPath $bakBin -Destination $BinPath -Force -ErrorAction Stop
                Start-Service -Name $ServiceName -ErrorAction Stop
                $rbHealth = Test-HealthEndpoint -Url $HealthUrl -TimeoutSeconds 20
                if ($localSha -ne $remoteSha) {
                    $null = Invoke-NativeCommand -FilePath "git" -Arguments @("-C", $RepoDir, "reset", "--hard", $localSha)
                }
                if ($rbHealth) {
                    Write-Log "Rollback completed: restored $bakBin -> $BinPath and $HealthUrl is healthy again." "WARN"
                } else {
                    Write-Log "Rollback restored $bakBin -> $BinPath and started $ServiceName, but $HealthUrl did not pass within 20s!" "ERROR"
                }
            } catch {
                Write-Log "Rollback failed while restoring $bakBin or starting ${ServiceName}: $($_.Exception.Message)" "ERROR"
            }
        } else {
            Write-Log "No backup binary available at $bakBin for rollback." "ERROR"
        }

        $script:ExitCode = 1
    } catch {
        Write-Log "Unhandled error: $($_.Exception.Message)" "ERROR"
        $script:ExitCode = 1
    } finally {
        if ($null -ne $mutex) {
            if ($hasMutex) {
                try { $mutex.ReleaseMutex() } catch { }
            }
            $mutex.Dispose()
        }
    }
}

Invoke-AutoUpdate
exit $script:ExitCode
