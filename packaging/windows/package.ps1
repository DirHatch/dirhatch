# SPDX-License-Identifier: MPL-2.0
#
# Builds the Windows packages: an MSI installer and a portable .zip (x64).
# Run packaging\windows\setup.ps1 once first (or install the same tools).
# No administrator rights needed. Packages go to build\windows\out\.
#
#   powershell -ExecutionPolicy Bypass -File packaging\windows\package.ps1
#
# Environment:
#   QT                Qt folder (default: QT_ROOT_DIR, or C:\Qt\6.12.1\msvc2022_64)
#   WIX               wix.exe (default: wix in PATH, or C:\tools\wix\wix.exe)
#   PACKAGE_VERSION   version in the file names (default: version.txt)
#
# The files are not signed (no Authenticode certificate yet): SmartScreen
# shows "Windows protected your PC" > More info > Run anyway.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $Root

$Qt = if ($env:QT) { $env:QT } elseif ($env:QT_ROOT_DIR) { $env:QT_ROOT_DIR } else { 'C:\Qt\6.12.1\msvc2022_64' }
$Wix = if ($env:WIX) { $env:WIX }
       elseif (Get-Command wix -ErrorAction SilentlyContinue) { 'wix' }
       else { 'C:\tools\wix\wix.exe' }
$Version = (Get-Content version.txt -TotalCount 1).Trim()
$NameVersion = if ($env:PACKAGE_VERSION) { $env:PACKAGE_VERSION } else { $Version }
# MSI versions are numbers only: 0.2.0-alpha.1 installs as 0.2.0.
$MsiVersion = ($Version -split '[-+]', 2)[0]

function Invoke-Native {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

# MSVC x64 environment.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ tools not found. Run packaging\windows\setup.ps1 first.' }
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}
$env:CC = 'cl'
$env:CXX = 'cl'

Invoke-Native cmake @('--preset', 'release', "-DCMAKE_PREFIX_PATH=$Qt", '-DBUILD_TESTING=OFF')
Invoke-Native cmake @('--build', '--preset', 'release')

$Work = Join-Path $Root 'build\windows'
$App = Join-Path $Work 'DirHatch'
$Out = Join-Path $Work 'out'
if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
New-Item -ItemType Directory -Force $App, $Out | Out-Null

$Bin = Join-Path $Root 'build\release\apps\desktop'
Copy-Item (Join-Path $Bin 'dirhatch.exe'), (Join-Path $Bin 'dirhatch-core.exe') $App
Get-ChildItem $Bin -Filter '*.dll' | Copy-Item -Destination $App
Copy-Item (Join-Path $Root 'LICENSE'), (Join-Path $Root 'THIRD_PARTY.md') $App

Invoke-Native (Join-Path $Qt 'bin\windeployqt.exe') @('--release', '--no-compiler-runtime',
    '--no-translations', '--no-opengl-sw', '--no-system-d3d-compiler', (Join-Path $App 'dirhatch.exe'))

# The MSVC runtime DLLs next to the app: no separate VC++ Redistributable install.
$crt = Get-ChildItem (Join-Path $env:VCToolsRedistDir 'x64') -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
if (-not $crt) { throw "MSVC runtime not found in $env:VCToolsRedistDir" }
Copy-Item (Join-Path $crt.FullName '*.dll') $App

Compress-Archive -Path $App -DestinationPath (Join-Path $Out "DirHatch-$NameVersion-windows-x64.zip")

# -acceptEula wix7: WiX v7 is free while the company earns less than $10,000
# a year, then the Open Source Maintenance Fee applies:
# https://docs.firegiant.com/wix/osmf/
Invoke-Native $Wix @('build', '-acceptEula', 'wix7', '-arch', 'x64',
    '-d', "Version=$MsiVersion", '-d', "AppDir=$App",
    '-d', "Icon=$(Join-Path $Root 'apps\desktop\icons\dirhatch.ico')",
    '-o', (Join-Path $Out "DirHatch-$NameVersion-windows-x64.msi"),
    (Join-Path $PSScriptRoot 'DirHatch.wxs'))
# Debug data of the MSI build; not shipped.
Remove-Item (Join-Path $Out '*.wixpdb')

Get-ChildItem $Out | Select-Object Name, @{ n = 'MB'; e = { [math]::Round($_.Length / 1MB, 1) } }
