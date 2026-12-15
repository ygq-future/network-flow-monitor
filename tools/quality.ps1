<#
.SYNOPSIS
    Repository quality gate for Network Flow Monitor.
.DESCRIPTION
    Modes: Format (C++ clang-format), Fast (headless format + Debug build/tests),
    Full (Fast + clang-tidy + MSVC /analyze + Release build/tests + CPack ZIP),
    Commit (Conventional Commits validation).
#>

[CmdletBinding()]
param(
    [ValidateSet('Format', 'Fast', 'Full', 'Commit')][string]$Mode = 'Fast',
    [ValidateRange(1, 64)][int]$Jobs = [Math]::Min(12, [Environment]::ProcessorCount),
    [switch]$Clean,
    [switch]$VerboseOutput,
    [string]$CommitMsgFile = '',
    [string]$CommitMessage = '',
    [string]$CommitRange = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$projectRoot = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'

function Test-ConventionalCommitMessage {
    param([string]$Message, [string]$SourceLabel = 'commit message')
    if ([string]::IsNullOrWhiteSpace($Message)) { throw "Empty $SourceLabel." }
    $lines = @($Message -split "\r?\n" | Where-Object { $_ -notmatch '^\s*#' })
    while ($lines.Count -gt 0 -and [string]::IsNullOrWhiteSpace($lines[0])) { $lines = @($lines | Select-Object -Skip 1) }
    if ($lines.Count -eq 0) { throw "Empty $SourceLabel after stripping comments." }
    $subject = $lines[0].Trim()
    if ($subject -match '^(Merge\b|Revert\s+")') { return $subject }
    if ($subject -notmatch '^(feat|fix|docs|style|refactor|perf|test|build|ci|chore|revert)(\([a-z0-9_.,/-]+\))?!?: [^\s].*$') {
        throw ("Invalid {0}: '{1}'. Expected '<type>(<scope>): <summary>'." -f $SourceLabel, $subject)
    }
    if ($subject.Length -gt 100) { throw ("Invalid {0}: subject exceeds 100 chars ({1}): '{2}'" -f $SourceLabel, $subject.Length, $subject) }
    if ($lines.Count -gt 1 -and -not [string]::IsNullOrWhiteSpace($lines[1])) { throw ("Invalid {0}: second line must be blank." -f $SourceLabel) }
    return $subject
}

$vsEnvCacheFile = Join-Path $projectRoot 'build\.vsenv-x64.json'
$loadedFromCache = $false
if ($Mode -ne 'Commit' -and (Test-Path -LiteralPath $vsEnvCacheFile)) {
    try {
        $cached = Get-Content -LiteralPath $vsEnvCacheFile -Raw | ConvertFrom-Json
        if ((Test-Path -LiteralPath $cached.cmake) -and (Test-Path -LiteralPath $cached.ninja) -and (Test-Path -LiteralPath $cached.clangFormat)) {
            foreach ($prop in $cached.env.PSObject.Properties) { [System.Environment]::SetEnvironmentVariable($prop.Name, $prop.Value, 'Process') }
            $cmake = $cached.cmake; $ninja = $cached.ninja; $cpack = $cached.cpack
            $clangFormat = $cached.clangFormat; $clangTidy = $cached.clangTidy
            $loadedFromCache = $true
        }
    } catch { $loadedFromCache = $false }
}

if (-not $loadedFromCache -and $Mode -ne 'Commit') {
    if (-not (Test-Path -LiteralPath $vswhere)) { throw "Visual Studio Installer not found at $vswhere" }
    $vsInstall = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
    if ([string]::IsNullOrWhiteSpace($vsInstall)) { throw 'Visual Studio with x64 C++ workload is required.' }
    $env:PATH = "$(Split-Path -Parent $vswhere);$env:PATH"
    Import-Module (Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll') -Force
    Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

    $findTool = { param($rel) & $vswhere -latest -products * -find $rel | Select-Object -First 1 }
    $cmake = & $findTool 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    $ninja = & $findTool 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    $cpack = & $findTool 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cpack.exe'
    $clangFormat = & $findTool 'VC\Tools\Llvm\x64\bin\clang-format.exe'
    $clangTidy = & $findTool 'VC\Tools\Llvm\x64\bin\clang-tidy.exe'
    $env:PATH = "$(Split-Path -Parent $cmake);$(Split-Path -Parent $ninja);$env:PATH"

    try {
        New-Item -ItemType Directory -Path (Join-Path $projectRoot 'build') -Force | Out-Null
        $envMap = @{}
        foreach ($k in @('PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR', 'VCToolsInstallDir', 'WindowsSdkDir', 'WindowsSDKVersion', 'UniversalCRTSdkDir', 'UCRTVersion', 'VSCMD_VER')) {
            $v = [System.Environment]::GetEnvironmentVariable($k, 'Process')
            if ($null -ne $v) { $envMap[$k] = $v }
        }
        @{ cmake = $cmake; ninja = $ninja; cpack = $cpack; clangFormat = $clangFormat; clangTidy = $clangTidy; env = $envMap } |
            ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $vsEnvCacheFile -Encoding UTF8
    } catch {}
}
$env:VSLANG = '1033'

if ($Mode -ne 'Commit') {
    $req = @($cmake, $ninja, $clangFormat, $clangTidy) + $(if ($Mode -eq 'Full') { @($cpack) } else { @() })
    foreach ($t in $req) { if ([string]::IsNullOrWhiteSpace($t) -or -not (Test-Path -LiteralPath $t)) { throw "Required tool not found: $t" } }
}
$sourceFiles = @(Get-ChildItem -Path (Join-Path $projectRoot 'src'), (Join-Path $projectRoot 'include'), (Join-Path $projectRoot 'tests') -Recurse -File |
    Where-Object { $_.Extension -in '.c', '.cc', '.cpp', '.cxx', '.h', '.hpp', '.hxx' } | Sort-Object FullName)

$global:PassCount = 0; $global:WarnCount = 0; $global:FailCount = 0

function Write-SummaryAndExit {
    param([string]$GateMode, [int]$ExitCode)
    Write-Host "`n----------------------------------------"
    Write-Host ('PASS {0,3}' -f $global:PassCount) -ForegroundColor Green
    Write-Host ('WARN {0,3}' -f $global:WarnCount) -ForegroundColor $(if ($global:WarnCount -gt 0) { 'Yellow' } else { 'DarkGray' })
    Write-Host ('FAIL {0,3}' -f $global:FailCount) -ForegroundColor $(if ($global:FailCount -gt 0) { 'Red' } else { 'DarkGray' })
    Write-Host ("`nQuality gate '{0}': {1}" -f $GateMode, $(if ($ExitCode -eq 0) { 'PASS' } else { 'FAIL' })) -ForegroundColor $(if ($ExitCode -eq 0) { 'Green' } else { 'Red' })
    exit $ExitCode
}

function Filter-OutputLines {
    param([string[]]$Lines)
    $out = [System.Collections.Generic.List[string]]::new()
    foreach ($raw in $Lines) {
        if ($null -eq $raw) { continue }
        $line = $raw.ToString().TrimEnd()
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line -match '(?i)\b(?:deprecated|obsolete|will stop functioning|will be removed)\b') { $out.Add($line); continue }
        if ($line -match '^(?:注意:\s*包含文件:\s*|Note:\s*including\s*file:\s*)' -or $line -match '^\s*\[\s*\d+/\d+\]' -or $line -match '^\s*(?:Building|Linking|Generating)\b') { continue }
        $out.Add($line)
    }
    return $out.ToArray()
}

function Extract-Diagnostics {
    param([string[]]$Lines, [int]$Max = 30)
    $diags = [System.Collections.Generic.List[string]]::new()
    foreach ($l in $Lines) {
        if ($l -match '(?::\s*(?:fatal )?error\b|:\s*warning\b|error\s+[A-Z]\d+|warning\s+[A-Z]\d+|\bFAILED\b|Assertion failed|\bFAIL\b|(?i)\b(?:deprecated|obsolete)\b)') { $diags.Add($l) }
    }
    if ($diags.Count -eq 0) { foreach ($l in $Lines) { $diags.Add($l) } }
    $out = [System.Collections.Generic.List[string]]::new()
    for ($i = 0; $i -lt [Math]::Min($diags.Count, $Max); $i++) { $out.Add($diags[$i]) }
    if ($diags.Count -gt $Max) { $out.Add("... $($diags.Count - $Max) additional diagnostics omitted") }
    return $out.ToArray()
}

function Invoke-GateStep {
    param([Parameter(Mandatory)][string]$Name, [Parameter(Mandatory)][scriptblock]$Action, [scriptblock]$ParseDetail)
    $pad = $Name.PadRight(30)
    $global:LASTEXITCODE = 0
    if ($VerboseOutput) {
        Write-Host "[RUN ] $Name"
        try {
            $res = & $Action
            if ($null -ne $LASTEXITCODE -and $LASTEXITCODE -ne 0) { throw "Exit code $LASTEXITCODE" }
            $d = if ($ParseDetail) { & $ParseDetail @($res) } else { '' }
            Write-Host ("[PASS] {0} {1}" -f $pad, $d).TrimEnd() -ForegroundColor Green
            $global:PassCount++
        } catch {
            Write-Host "[FAIL] $pad`n$($_.ToString())" -ForegroundColor Red
            $global:FailCount++; Write-SummaryAndExit -GateMode $Mode -ExitCode 1
        }
        return
    }
    $captured = @(); $failed = $false; $ex = $null
    try {
        $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $captured = & $Action 2>&1
        $ErrorActionPreference = $prev
        if ($null -ne $LASTEXITCODE -and $LASTEXITCODE -ne 0) { $failed = $true }
    } catch { $failed = $true; $ex = $_ }
    $lines = Filter-OutputLines -Lines @($captured | Where-Object { $null -ne $_ } | ForEach-Object { $_.ToString() })
    if (-not $failed) {
        $d = if ($ParseDetail) { & $ParseDetail $lines } else { '' }
        Write-Host ("[PASS] {0} {1}" -f $pad, $d).TrimEnd() -ForegroundColor Green
        $global:PassCount++
    } else {
        $global:FailCount++
        Write-Host "[FAIL] $pad`n" -ForegroundColor Red
        $diags = @(Extract-Diagnostics -Lines @($lines))
        if ($diags.Length -gt 0) { foreach ($d in $diags) { Write-Host "  $d" -ForegroundColor Red } }
        $fl = @($lines | Where-Object { $_ -match '(?i)fail|assert|expect|\*\*\*' } | Select-Object -Last 60)
        foreach ($l in $fl) { Write-Host "  $l" -ForegroundColor Red }
        if ($diags.Length -eq 0 -and $ex) { Write-Host "  $($ex.ToString())" -ForegroundColor Red }
        Write-SummaryAndExit -GateMode $Mode -ExitCode 1
    }
}

$parseCTest = {
    param($lines)
    if (($lines -join "`n") -match '(\d+)%\s+tests\s+passed,\s+(\d+)\s+tests\s+failed\s+out\s+of\s+(\d+)') {
        return "$([int]$matches[3] - [int]$matches[2]) passed"
    }
    return ''
}

Write-Host "Quality gate: $Mode`n"

if ($Mode -eq 'Commit') {
    Invoke-GateStep -Name 'Commit message convention' -Action {
        $n = 0
        if (-not [string]::IsNullOrWhiteSpace($CommitMsgFile)) {
            if (-not (Test-Path -LiteralPath $CommitMsgFile)) { throw "Not found: $CommitMsgFile" }
            Test-ConventionalCommitMessage -Message (Get-Content -LiteralPath $CommitMsgFile -Raw -Encoding UTF8) -SourceLabel $CommitMsgFile | Out-Null; $n++
        }
        if (-not [string]::IsNullOrWhiteSpace($CommitMessage)) {
            Test-ConventionalCommitMessage -Message $CommitMessage -SourceLabel 'CommitMessage' | Out-Null; $n++
        }
        if (-not [string]::IsNullOrWhiteSpace($CommitRange)) {
            $shas = @(& git rev-list $CommitRange 2>&1)
            if ($LASTEXITCODE -ne 0) { throw "git rev-list failed: $($shas -join ' ')" }
            foreach ($s in ($shas | ForEach-Object { $_.ToString().Trim() } | Where-Object { $_ })) {
                $msg = (& git log -1 --format=%B $s) -join "`n"
                if ($LASTEXITCODE -ne 0) { throw "Failed to read commit $s" }
                Test-ConventionalCommitMessage -Message $msg -SourceLabel "commit $($s.Substring(0, [Math]::Min(7, $s.Length)))" | Out-Null; $n++
            }
        }
        if ($n -eq 0) { throw 'Specify -CommitMsgFile, -CommitMessage, or -CommitRange.' }
        return "$n checked"
    } -ParseDetail { param($l) $a = @($l); if ($a.Length -gt 0) { $a[-1] } else { '' } }
    Write-SummaryAndExit -GateMode $Mode -ExitCode 0
}

if ($Mode -eq 'Format') {
    Invoke-GateStep -Name 'C++ format' -Action {
        & $clangFormat -i --style=file @($sourceFiles.FullName); return $LASTEXITCODE
    } -ParseDetail { "$($sourceFiles.Count) files formatted" }
    Write-SummaryAndExit -GateMode $Mode -ExitCode 0
}

Invoke-GateStep -Name 'Deprecation policy' -Action {
    $v = [System.Collections.Generic.List[string]]::new()
    foreach ($cfg in @(Get-ChildItem -Path (Join-Path $projectRoot 'cmake'), (Join-Path $projectRoot 'CMakeLists.txt') -File -ErrorAction SilentlyContinue)) {
        $c = Get-Content -LiteralPath $cfg.FullName -Raw -ErrorAction SilentlyContinue
        if ($c -match '/_CRT_SECURE_NO_WARNINGS\b' -and $c -match 'add_compile_definitions') { $v.Add("Forbidden CRT suppression in $($cfg.Name)") }
    }
    if ($v.Count -gt 0) { throw ($v -join "`n") }
} -ParseDetail { '0 violations' }

Invoke-GateStep -Name 'Version consistency' -Action {
    $cm = Get-Content -LiteralPath (Join-Path $projectRoot 'CMakeLists.txt') -Raw
    if ($cm -notmatch 'project\s*\(\s*NetworkFlowMonitor[\s\S]*?\bVERSION\s+(\d+\.\d+\.\d+)\b') { throw 'Cannot extract VERSION from CMakeLists.txt' }
    $ver = $matches[1]
    $rc = Join-Path $projectRoot 'resources\network_flow_monitor.rc'
    if (Test-Path -LiteralPath $rc) {
        $rcc = Get-Content -LiteralPath $rc -Raw
        $cv = ($ver -replace '\.', ',') + ',0'
        if ($rcc -notmatch "PRODUCTVERSION\s+$([regex]::Escape($cv))" -or $rcc -notmatch "VALUE\s+`"ProductVersion`",\s*`"$([regex]::Escape($ver))`"") {
            throw "Version mismatch in resources/network_flow_monitor.rc (expected $ver)"
        }
    }
    $note = Join-Path $projectRoot ".github\release-note\v$ver.md"
    if (-not (Test-Path -LiteralPath $note)) { throw "Missing release note: .github/release-note/v$ver.md" }
    $nc = (Get-Content -LiteralPath $note -Raw).Trim()
    if ([string]::IsNullOrWhiteSpace($nc) -or $nc -notmatch [regex]::Escape($ver)) { throw "Invalid release note: .github/release-note/v$ver.md" }
    return $ver
} -ParseDetail { param($l) $a = @($l); if ($a.Length -gt 0 -and $a[-1]) { "v$($a[-1])" } else { '' } }

Invoke-GateStep -Name 'C++ format' -Action {
    $out = & $clangFormat --dry-run --Werror --style=file @($sourceFiles.FullName) 2>&1
    if ($LASTEXITCODE -ne 0) { Write-Output $out; return $LASTEXITCODE }
    return 0
} -ParseDetail { "$($sourceFiles.Count) files" }

$ensureCfg = {
    param([string]$dir, [string[]]$argsList)
    if ($Clean -or -not (Test-Path -LiteralPath (Join-Path $dir 'build.ninja')) -or -not (Test-Path -LiteralPath (Join-Path $dir 'CMakeCache.txt'))) {
        & $cmake @argsList; return $LASTEXITCODE
    }
    return 0
}

Invoke-GateStep -Name 'C++ Debug configure' -Action { & $ensureCfg (Join-Path $projectRoot 'build\windows-x64-debug') @('--preset', 'windows-x64-debug') }

$tidyBuild = Join-Path $projectRoot 'build\windows-x64-tidy'
Invoke-GateStep -Name 'C++ LSP compile_commands' -Action {
    if ($Clean -or -not (Test-Path -LiteralPath (Join-Path $tidyBuild 'compile_commands.json'))) {
        & $cmake -S $projectRoot -B $tidyBuild -G 'Ninja' -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DNFM_ENABLE_CLANG_TIDY=ON "-DNFM_CLANG_TIDY_EXECUTABLE=$clangTidy" "-DCMAKE_MAKE_PROGRAM=$ninja"
        return $LASTEXITCODE
    }
    return 0
}

$buildArgs = @('--parallel', $Jobs.ToString()) + $(if ($Clean) { @('--clean-first') } else { @() })
$checkedBuild = {
    param([string[]]$targetArgs, [string]$warnPattern, [string]$label)
    $out = & $cmake (@('--build') + $targetArgs + $buildArgs) 2>&1
    $rc = $LASTEXITCODE
    if ($null -ne $out) { Write-Output $out }
    if ($rc -ne 0) { return $rc }
    $w = @($out | Where-Object { $null -ne $_ -and $_.ToString() -match $warnPattern })
    if ($w.Count -gt 0) { throw ("$label reported $($w.Count) issue(s):`n" + ($w -join "`n")) }
    return 0
}

Invoke-GateStep -Name 'C++ Debug build' -Action { & $checkedBuild @('--preset', 'windows-x64-debug') '(?::\s*warning\b|warning\s+C\d+:)' 'Compiler' } -ParseDetail { '0 warnings' }
Invoke-GateStep -Name 'C++ tests' -Action { & $cmake -E chdir 'build/windows-x64-debug' ctest --output-on-failure -LE 'requires-admin' --parallel $Jobs } -ParseDetail $parseCTest

if ($Mode -eq 'Fast') { Write-SummaryAndExit -GateMode $Mode -ExitCode 0 }

Invoke-GateStep -Name 'clang-tidy' -Action { & $checkedBuild @($tidyBuild) ':\d+:\d+:\s*(?:warning|error):' 'clang-tidy' } -ParseDetail { '0 diagnostics' }

$analyzeBuild = Join-Path $projectRoot 'build\windows-x64-analyze'
Invoke-GateStep -Name 'Configure MSVC analyze' -Action {
    & $ensureCfg $analyzeBuild @('-S', $projectRoot, '-B', $analyzeBuild, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug', '-DBUILD_TESTING=ON', '-DNFM_ENABLE_MSVC_ANALYZE=ON', "-DCMAKE_MAKE_PROGRAM=$ninja")
}
Invoke-GateStep -Name 'MSVC analyze' -Action { & $checkedBuild @($analyzeBuild) '(?::\s*warning\b|warning\s+C\d+:)' 'MSVC /analyze' } -ParseDetail { '0 warnings' }

Invoke-GateStep -Name 'Configure Release x64' -Action { & $ensureCfg (Join-Path $projectRoot 'build\windows-x64-release') @('--preset', 'windows-x64-release') }
Invoke-GateStep -Name 'C++ Release build' -Action { & $cmake (@('--build', '--preset', 'windows-x64-release') + $buildArgs) }
Invoke-GateStep -Name 'C++ Release tests' -Action { & $cmake -E chdir 'build/windows-x64-release' ctest --output-on-failure -LE 'requires-admin' --parallel $Jobs } -ParseDetail $parseCTest

Invoke-GateStep -Name 'Package Release' -Action {
    $distRoot = Join-Path $projectRoot 'build\dist'
    New-Item -ItemType Directory -Force -Path $distRoot | Out-Null
    & $cpack --config (Join-Path $projectRoot 'build\windows-x64-release\CPackConfig.cmake') -B $distRoot
}

Write-SummaryAndExit -GateMode $Mode -ExitCode 0
