# Measures folder size and idle memory of a built or packaged TidyTiles.
# Usage: powershell -ExecutionPolicy Bypass -File tools\measure.ps1 [-Folder <dir containing TidyTiles.exe>] [-IdleSeconds 20]
# Default folder: the staged package in out\dist (run package.ps1 first), else out\x64\Release.
param(
    [string]$Folder,
    [int]$IdleSeconds = 20
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

if (-not $Folder) {
    $staged = Get-ChildItem "$root\out\dist" -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    $Folder = if ($staged) { $staged.FullName } else { "$root\out\x64\Release" }
}
$exe = Join-Path $Folder 'TidyTiles.exe'
if (-not (Test-Path $exe)) { throw "TidyTiles.exe not found in $Folder" }
if (Get-Process TidyTiles -ErrorAction SilentlyContinue) { throw 'TidyTiles is already running; exit it first so the numbers are clean.' }

function MB($bytes) { [math]::Round($bytes / 1MB, 1) }
$total = (Get-ChildItem $Folder -Recurse -File | Where-Object { $_.FullName -notmatch '\\config\\' -and $_.Extension -ne '.pdb' } | Measure-Object Length -Sum).Sum
$editorDir = Join-Path $Folder 'editor'
$editor = if (Test-Path $editorDir) { (Get-ChildItem $editorDir -Recurse -File | Where-Object Extension -ne '.pdb' | Measure-Object Length -Sum).Sum } else { 0 }

"Folder           : $Folder"
"Folder size      : $(MB $total) MB  (exe $(MB (Get-Item $exe).Length) MB, editor $(MB $editor) MB)"

$proc = Start-Process $exe -PassThru
Write-Host "Idling $IdleSeconds s ..."
Start-Sleep -Seconds $IdleSeconds
$procs = Get-Process TidyTiles -ErrorAction SilentlyContinue
$ids = @($procs | ForEach-Object Id)
$cpu1 = ($procs | Measure-Object CPU -Sum).Sum
Start-Sleep -Seconds 10
$procs = Get-Process TidyTiles
$cpu2 = ($procs | Measure-Object CPU -Sum).Sum

foreach ($p in $procs) {
    $role = if ($p.Id -eq $proc.Id) { 'tray (supervisor)' } else { 'zone engine (core)' }
    "{0,-20}: working set {1,6} MB, private {2,6} MB" -f $role, (MB $p.WorkingSet64), (MB $p.PrivateMemorySize64)
}
"Total working set: $(MB (($procs | Measure-Object WorkingSet64 -Sum).Sum)) MB, private $(MB (($procs | Measure-Object PrivateMemorySize64 -Sum).Sum)) MB"
"Idle CPU          : {0:N2} s over 10 s ({1:N2} %% of one core)" -f ($cpu2 - $cpu1), (($cpu2 - $cpu1) / 10 * 100)
"Threads           : $((($procs | ForEach-Object { $_.Threads.Count }) | Measure-Object -Sum).Sum)"

$procs | Stop-Process -Force
Start-Sleep -Milliseconds 500
