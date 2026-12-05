# Builds TidyTiles: native TidyTiles.exe + self-contained WPF editor into out\<Platform>\<Configuration>\
# Usage: powershell -ExecutionPolicy Bypass -File tools\build.ps1 [-Configuration Release|Debug] [-Platform x64|ARM64] [-SkipEditor]
param(
    [string]$Configuration = 'Release',
    [string]$Platform = 'x64',
    [switch]$SkipEditor
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
New-Item -ItemType Directory -Force "$root\out" | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -products * -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild not found. Install VS 2022 Build Tools with the C++ workload.' }

& $msbuild "$root\TidyTiles.vcxproj" -restore -m -nologo -v:m "-p:Configuration=$Configuration;Platform=$Platform" "-flp:logfile=$root\out\build.log;errorsonly;verbosity=minimal"
if ($LASTEXITCODE -ne 0) { throw "Native build failed (see out\build.log)" }

if (-not $SkipEditor) {
    $dotnet = (Get-Command dotnet -ErrorAction SilentlyContinue).Source
    if (-not $dotnet) { $dotnet = "$env:ProgramFiles\dotnet\dotnet.exe" }
    $dest = "$root\out\$Platform\$Configuration\editor"
    & $dotnet publish "$root\src\editor\TidyTiles.Editor\TidyTiles.Editor.csproj" -c $Configuration "-p:Platform=$Platform" -o $dest -nologo -v:m
    if ($LASTEXITCODE -ne 0) { throw 'Editor build failed' }
}
Write-Host "Done: $root\out\$Platform\$Configuration"
