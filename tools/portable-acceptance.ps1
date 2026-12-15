[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageRoot,
    [ValidateRange(1, 120)][int]$StartupDelaySeconds = 2,
    [ValidateRange(1, 120)][int]$StopTimeoutSeconds = 20
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = [IO.Path]::GetFullPath($PackageRoot)
$executable = Join-Path $root 'NetworkFlowMonitor.exe'
$loggerName = 'NetworkFlowMonitor.SystemTrace'
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) { throw "Executable not found: $executable" }

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'The acceptance probe must run elevated.'
}

function Test-NfmLogger {
    return (@(logman query -ets 2>$null) | Select-String -SimpleMatch $loggerName) -ne $null
}

if (Test-NfmLogger) { throw "Refusing to start while $loggerName already exists." }

$proc = $null
$runningBeforeStop = $false
$exited = $false
$exitCode = $null
try {
    $proc = Start-Process -FilePath $executable -ArgumentList @('--elevated-session') -PassThru
    Start-Sleep -Seconds $StartupDelaySeconds
    $proc.Refresh()
    $runningBeforeStop = -not $proc.HasExited
    if ($runningBeforeStop) {
        $null = $proc.CloseMainWindow()
        $exited = $proc.WaitForExit($StopTimeoutSeconds * 1000)
        if (-not $exited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    }
    if ($exited) { $proc.Refresh(); $exitCode = $proc.ExitCode }
} finally {
    if ($null -ne $proc) {
        $proc.Refresh()
        if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    }
}

$loggerPresent = Test-NfmLogger
if ($loggerPresent) { & logman stop $loggerName -ets 2>$null | Out-Null }
$passed = $runningBeforeStop -and $exited -and $exitCode -eq 0 -and -not $loggerPresent
[ordered]@{
    executable_sha256 = (Get-FileHash -LiteralPath $executable -Algorithm SHA256).Hash
    pid = if ($null -ne $proc) { $proc.Id } else { $null }
    running_before_stop = $runningBeforeStop
    exited_cleanly = $exited
    exit_code = $exitCode
    logger_present_after_exit = $loggerPresent
    passed = $passed
    measured_at_utc = [DateTime]::UtcNow.ToString('o')
} | ConvertTo-Json
if (-not $passed) { exit 1 }
