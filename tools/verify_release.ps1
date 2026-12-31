param(
    [string]$ReleaseDir = ''
)

$ErrorActionPreference = 'Stop'

if (-not $ReleaseDir) {
    Write-Host 'FAIL: -ReleaseDir required'
    exit 1
}

Write-Host ("ReleaseDir = " + $ReleaseDir)

$exe = Join-Path $ReleaseDir 'modbus_fast_poll.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    Write-Host 'FAIL: modbus_fast_poll.exe not found'
    Write-Host ("  tried: " + $exe)
    exit 1
}
Write-Host ("  found: " + $exe)

Write-Host ''
Write-Host '=== 1. Check required files ==='
$required = @(
    'modbus_fast_poll.exe',
    'modbus_cli.exe',
    'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6SerialPort.dll',
    'platforms\qwindows.dll'
)
$missing = 0
foreach ($f in $required) {
    $p = Join-Path $ReleaseDir $f
    if (Test-Path -LiteralPath $p) {
        Write-Host ("  OK   " + $f)
    } else {
        Write-Host ("  MISS " + $f)
        $missing++
    }
}
if ($missing -gt 0) {
    Write-Host ("FAIL: missing " + $missing + " files")
    exit 1
}

Write-Host ''
Write-Host '=== 2. Launch with clean PATH (no Qt dirs) ==='
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $exe
$psi.WorkingDirectory = $ReleaseDir
$psi.UseShellExecute = $false
$psi.RedirectStandardError = $true
$psi.EnvironmentVariables['PATH'] = 'C:\Windows\system32;C:\Windows;C:\Windows\System32\Wbem'
$psi.EnvironmentVariables['QT_PLUGIN_PATH'] = ''
$psi.EnvironmentVariables['QT_QPA_PLATFORM_PLUGIN_PATH'] = ''

$proc = [System.Diagnostics.Process]::Start($psi)
Write-Host ("  started pid=" + $proc.Id)
Start-Sleep -Seconds 5

if ($proc.HasExited) {
    $stderr = $proc.StandardError.ReadToEnd()
    Write-Host ("  FAIL: exited with code " + $proc.ExitCode)
    if ($stderr) { Write-Host $stderr }
    exit 1
}

Write-Host '  OK: running (GUI created) => self-contained'
$proc.CloseMainWindow() | Out-Null
Start-Sleep -Seconds 2
if (-not $proc.HasExited) { $proc.Kill() }

Write-Host ''
Write-Host '=== 2b. CLI self-check (clean PATH) ==='
$cli = Join-Path $ReleaseDir 'modbus_cli.exe'
$cliPsi = New-Object System.Diagnostics.ProcessStartInfo
$cliPsi.FileName = $cli
$cliPsi.Arguments = 'crc --hex "01 05 00 00 FF 00"'
$cliPsi.WorkingDirectory = $ReleaseDir
$cliPsi.UseShellExecute = $false
$cliPsi.RedirectStandardOutput = $true
$cliPsi.RedirectStandardError = $true
$cliPsi.EnvironmentVariables['PATH'] = 'C:\Windows\system32;C:\Windows;C:\Windows\System32\Wbem'
$cliProc = [System.Diagnostics.Process]::Start($cliPsi)
$cliOut = $cliProc.StandardOutput.ReadToEnd()
$cliErr = $cliProc.StandardError.ReadToEnd()
if (-not $cliProc.WaitForExit(10000)) { $cliProc.Kill(); Write-Host '  FAIL: CLI timeout'; exit 1 }
if ($cliProc.ExitCode -ne 0 -or ($cliOut -notmatch '8C 3A')) {
    Write-Host ("  FAIL: CLI exit=" + $cliProc.ExitCode)
    if ($cliOut) { Write-Host $cliOut }
    if ($cliErr) { Write-Host $cliErr }
    exit 1
}
Write-Host '  OK: modbus_cli.exe crc => 8C 3A'

Write-Host ''
Write-Host '=== 3. Summary ==='
$files = Get-ChildItem -LiteralPath $ReleaseDir -Recurse -File
$totalMB = [math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB, 2)
Write-Host ("  files: " + $files.Count)
Write-Host ("  size : " + $totalMB + " MB")

Write-Host ''
Write-Host 'VERIFY PASSED'
exit 0
