# Builds TidyTiles.exe (native part). Usage: tools\build.ps1 [-Configuration Release|Debug] [-Platform x64|ARM64]
param([string]$Configuration = 'Release', [string]$Platform = 'x64')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -products * -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild not found. Install VS 2022 Build Tools with the C++ workload.' }
& $msbuild "$root\TidyTiles.vcxproj" -restore -m -nologo -v:m "-p:Configuration=$Configuration;Platform=$Platform" "-flp:logfile=$root\out\build.log;errorsonly;verbosity=minimal"
exit $LASTEXITCODE
