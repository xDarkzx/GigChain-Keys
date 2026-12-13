# Configure, build and test from any PowerShell prompt.
param(
    [ValidateSet('debug', 'release', 'dev', 'asan', 'spike')][string]$Preset = 'debug',
    [string]$Filter = '',
    [string]$Target = '',
    [switch]$NoTest
)
$ErrorActionPreference = 'Stop'

if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'vcpkg' } # (next to the project)
if (-not $env:QT_ROOT_DIR) { $env:QT_ROOT_DIR = 'C:\Qt\6.10.2\msvc2022_64' }

$vsInstaller = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
if (-not $env:VSCMD_VER) {
    $vs = & "$vsInstaller\vswhere.exe" -latest -products * -property installationPath
    $env:PATH = "$vsInstaller;$env:PATH" # the dev shell looks for vswhere on PATH
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}

Set-Location (Split-Path $PSScriptRoot -Parent)

cmake --preset $Preset
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($Target) { cmake --build --preset $Preset --target $Target } else { cmake --build --preset $Preset }
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($NoTest) { exit 0 }

if ($Filter) { ctest --preset $Preset -R $Filter } else { ctest --preset $Preset }
exit $LASTEXITCODE
