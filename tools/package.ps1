# Builds TidyTiles and produces ready-to-run zips in out\dist:
#   TidyTiles-<version>-<platform>.zip        lite: TidyTiles.exe (native editor built in), ~1 MB
#   TidyTiles-<version>-<platform>-full.zip   + editor\ (WPF "advanced editor", ~160 MB), only if built
# Usage: powershell -ExecutionPolicy Bypass -File tools\package.ps1 [-Platform x64|ARM64] [-SkipBuild] [-SkipEditor]
param(
    [string]$Platform = 'x64',
    [switch]$SkipBuild,
    [switch]$SkipEditor
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$config = 'Release'

if (-not $SkipBuild) {
    if ($SkipEditor) { & "$PSScriptRoot\build.ps1" -Configuration $config -Platform $Platform -SkipEditor }
    else { & "$PSScriptRoot\build.ps1" -Configuration $config -Platform $Platform }
}

$buildDir = "$root\out\$Platform\$config"
if (-not (Test-Path "$buildDir\TidyTiles.exe")) { throw "TidyTiles.exe not found in $buildDir" }
$hasEditor = Test-Path "$buildDir\editor\TidyTiles.Editor.exe"

$version = (Select-String -Path "$root\src\common\version\version.h" -Pattern 'TIDYTILES_VERSION_STRING\s+"([^"]+)"').Matches[0].Groups[1].Value
$distRoot = "$root\out\dist"
Remove-Item $distRoot -Recurse -Force -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.IO.Compression.FileSystem

function New-Package([string]$name, [bool]$withEditor) {
    $stage = "$distRoot\$name"
    $zip = "$distRoot\$name.zip"
    New-Item -ItemType Directory -Force $stage | Out-Null
    Copy-Item "$buildDir\TidyTiles.exe" $stage
    if ($withEditor) {
        # Everything except debug symbols. (WPF cannot be trimmed, see ARCHITECTURE.md.)
        robocopy "$buildDir\editor" "$stage\editor" /E /XF *.pdb /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }
    }
    Copy-Item "$root\LICENSE", "$root\NOTICE.md", "$root\README.md" $stage
    # "config" is created on first run next to the exe; nothing to ship.
    [System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [System.IO.Compression.CompressionLevel]::Optimal, $true)
    $mb = [math]::Round(((Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
    Write-Host ("{0}: zip {1} MB, unpacked {2} MB" -f $zip, [math]::Round((Get-Item $zip).Length / 1MB, 1), $mb)
}

Write-Host ""
New-Package "TidyTiles-$version-$Platform" $false
if ($hasEditor) { New-Package "TidyTiles-$version-$Platform-full" $true }
else { Write-Host "(WPF editor not built: no -full package)" }

# robocopy leaves a non-zero exit code on success; don't leak it to CI.
exit 0
