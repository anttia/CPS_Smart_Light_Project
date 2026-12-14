# Updates the Arduino firmware and restarts the dashboard.
#
#   .\deploy.ps1                       # lux_lamp, the port is detected automatically
#   .\deploy.ps1 -Sketch cps_blink_colors
#   .\deploy.ps1 -Port COM3 -NoDashboard
#
# Steps:
#   1. closes the running dashboard (python dashboard.py stop) so that the serial port is freed
#   2. compiles and uploads firmware/<Sketch> with arduino-cli
#   3. restarts the dashboard without a console window (pythonw), so that the
#      latest dashboard code is also in use
#   4. checks that the dashboard is running and writing the Arduino's data to the log
param(
    [string]$Sketch = "lux_lamp",
    [string]$Port = "",
    [string]$Fqbn = "arduino:avr:uno",
    [switch]$NoDashboard
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$dashDir = Join-Path $root "dashboard"
$sketchDir = Join-Path $root "firmware\$Sketch"
if (-not (Test-Path $sketchDir)) { throw "Sketch not found: $sketchDir" }

$cli = (Get-Command arduino-cli -ErrorAction SilentlyContinue).Source
if (-not $cli) { $cli = Join-Path $env:USERPROFILE "scoop\shims\arduino-cli.exe" }
if (-not (Test-Path $cli)) { throw "arduino-cli not found (install: scoop install arduino-cli)" }

# 1. Close the dashboard
Write-Host "== 1/4 Closing the dashboard"
Push-Location $dashDir
try { python dashboard.py stop } finally { Pop-Location }

# 2. Firmware
if (-not $Port) {
    $boards = & $cli board list --format json | ConvertFrom-Json
    $match = $boards.detected_ports | Where-Object { $_.matching_boards.fqbn -contains $Fqbn } | Select-Object -First 1
    if (-not $match) { throw "Board $Fqbn not found. Is the USB cable connected?" }
    $Port = $match.port.address
}
Write-Host "== 2/4 Uploading $Sketch to port $Port"
& $cli compile --upload -b $Fqbn -p $Port $sketchDir
$uploadOk = ($LASTEXITCODE -eq 0)
if (-not $uploadOk) { Write-Host "Upload failed (exit $LASTEXITCODE)" -ForegroundColor Red }

# 3. Start the dashboard (also after a failed upload, because it was closed above)
if ($NoDashboard) { if ($uploadOk) { exit 0 } else { exit 1 } }
Write-Host "== 3/4 Starting the dashboard"
$started = Get-Date
$proc = Start-Process pythonw -ArgumentList "dashboard.py --port $Port" -WorkingDirectory $dashDir -PassThru

# 4. Check: the process is alive and the new log file is filling up
Write-Host "== 4/4 Checking"
Start-Sleep -Seconds 6
if ($proc.HasExited) {
    Write-Host "The dashboard closed immediately (exit $($proc.ExitCode)). Run 'python dashboard.py' to see the error." -ForegroundColor Red
    exit 1
}
$log = Get-ChildItem (Join-Path $dashDir "measurements") -Filter "measurement_*.csv" -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $started } |
       Sort-Object LastWriteTime | Select-Object -Last 1
$rows = if ($log) { @(Get-Content $log.FullName | Select-Object -Skip 1) } else { @() }
if ($rows.Count -gt 0) {
    Write-Host "Dashboard running (PID $($proc.Id)), $($rows.Count) rows in file $($log.Name). Latest:"
    Write-Host "  $($rows[-1])"
} else {
    Write-Host "Dashboard running (PID $($proc.Id)), but no data has arrived from the Arduino yet." -ForegroundColor Yellow
    Write-Host "(Not all sketches, e.g. cps_blink_colors, send data.)"
}
if ($uploadOk) { exit 0 } else { exit 1 }
