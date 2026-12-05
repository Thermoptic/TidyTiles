# Builds TidyTiles and produces a ready-to-run zip: out\dist\TidyTiles-<version>-<platform>.zip
# Usage: powershell -ExecutionPolicy Bypass -File tools\package.ps1 [-Platform x64|ARM64] [-SkipBuild]
param(
    [string]$Platform = 'x64',
    [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$config = 'Release'

if (-not $SkipBuild) {
    & "$PSScriptRoot\build.ps1" -Configuration $config -Platform $Platform
}

$buildDir = "$root\out\$Platform\$config"
if (-not (Test-Path "$buildDir\TidyTiles.exe") -or -not (Test-Path "$buildDir\editor\TidyTiles.Editor.exe")) {
    throw "Build output incomplete in $buildDir (need TidyTiles.exe and editor\TidyTiles.Editor.exe)."
}

$version = (Select-String -Path "$root\src\common\version\version.h" -Pattern 'TIDYTILES_VERSION_STRING\s+"([^"]+)"').Matches[0].Groups[1].Value
$name = "TidyTiles-$version-$Platform"
$distRoot = "$root\out\dist"
$stage = "$distRoot\$name"
$zip = "$distRoot\$name.zip"

Remove-Item $stage, $zip -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $stage | Out-Null

Copy-Item "$buildDir\TidyTiles.exe" $stage
# Editor: everything except debug symbols. (WPF cannot be trimmed, see ARCHITECTURE.md.)
robocopy "$buildDir\editor" "$stage\editor" /E /XF *.pdb /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }
Copy-Item "$root\LICENSE", "$root\NOTICE.md" $stage
Copy-Item "$root\README.md" "$stage\README.md"
# "config" is created on first run next to the exe; nothing to ship.

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [System.IO.Compression.CompressionLevel]::Optimal, $true)

function Get-DirMB($p) { [math]::Round(((Get-ChildItem $p -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1) }
Write-Host ""
Write-Host "Package : $zip"
Write-Host ("Zip     : {0} MB" -f [math]::Round((Get-Item $zip).Length / 1MB, 1))
Write-Host ("Unpacked: {0} MB (exe {1} MB, editor {2} MB)" -f (Get-DirMB $stage), [math]::Round((Get-Item "$stage\TidyTiles.exe").Length / 1MB, 2), (Get-DirMB "$stage\editor"))
