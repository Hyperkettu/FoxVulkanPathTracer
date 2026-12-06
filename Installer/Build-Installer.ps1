# Builds Fox Engine's Windows installer: the Release x64 build first, then FoxEngine.iss with Inno Setup 6.
# The installer goes to Installer\Output\FoxEngineSetup-<version>.exe.
#
#   .\Installer\Build-Installer.ps1             build the engine, then the installer
#   .\Installer\Build-Installer.ps1 -SkipBuild  the installer from the executable built before
#
# Needs Visual Studio 2022 (C++), the Vulkan SDK (VULKAN_SDK), the .NET 10 SDK and Inno Setup 6
# (winget install JRSoftware.InnoSetup). The version is Core/Version.h's.

param(
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio is not installed (no vswhere.exe).' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the C++ tools found.' }

if (-not $SkipBuild) {
    $msbuild = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
    & $msbuild (Join-Path $root 'FoxVulkanPathTracer.sln') -p:Configuration=Release -p:Platform=x64 -m -v:minimal
    if ($LASTEXITCODE -ne 0) { throw "The build failed ($LASTEXITCODE)." }
}

# The C++ runtime, installed beside the executable (no separate redistributable to run)
$crt = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC\*\x64\Microsoft.VC14*.CRT') -Directory |
    Sort-Object { [version]($_.Parent.Parent.Name -replace '[^0-9.]', '') } | Select-Object -Last 1
if (-not $crt) { throw "No C++ runtime under $vs\VC\Redist\MSVC." }

if (-not $env:VULKAN_SDK) { throw 'VULKAN_SDK is not set: SDL2.dll comes from the Vulkan SDK.' }

$iscc = @(
    (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source,
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 is not installed: winget install JRSoftware.InnoSetup' }

& $iscc "/DVcRedist=$($crt.FullName)" "/DVulkanSdk=$env:VULKAN_SDK" (Join-Path $PSScriptRoot 'FoxEngine.iss')
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed ($LASTEXITCODE)." }

Get-ChildItem (Join-Path $PSScriptRoot 'Output\FoxEngineSetup-*.exe') | Sort-Object LastWriteTime | Select-Object -Last 1 |
    ForEach-Object { "Installer: $($_.FullName) ($([math]::Round($_.Length / 1MB)) MB)" }
