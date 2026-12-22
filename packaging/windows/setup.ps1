# SPDX-License-Identifier: MPL-2.0
#
# Installs the tools that package.ps1 needs, on Windows 10/11 x64. Run it
# once in an administrator PowerShell:
#
#   powershell -ExecutionPolicy Bypass -File packaging\windows\setup.ps1
#
# Installs with winget: Visual Studio 2022 Build Tools (C++), CMake, Ninja,
# protoc, Git, Python, .NET SDK. Then Go (version from go.mod), Qt to C:\Qt
# (aqtinstall), and the WiX v7 tool to C:\tools\wix.
#
# WiX v7 needs its EULA accepted (Open Source Maintenance Fee): free while the
# company makes less than $10,000 a year, then $120 a year. See
# https://docs.firegiant.com/wix/osmf/
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$QtVersion = if ($env:QT_VERSION) { $env:QT_VERSION } else { '6.12.1' }
$WixVersion = if ($env:WIX_VERSION) { $env:WIX_VERSION } else { '7.0.1' }
$QtDir = 'C:\Qt'
$WixDir = 'C:\tools\wix'
# aqtinstall 3.3.0 cannot find Qt 6.11+ for Windows; the fix is merged but not
# released. Same commit as in CI. Use "aqtinstall" when 3.4 is out.
$AqtSource = 'git+https://github.com/miurahr/aqtinstall.git@4c759852b1108cc801d8e24979136b895b5155d4'

function Invoke-Native {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

function Update-Path {
    $machine = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $user = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = "$machine;$user"
}

function Install-Winget {
    param([string]$Id, [string[]]$Extra = @())
    Write-Output "-- $Id"
    & winget install --exact --id $Id --scope machine --silent --disable-interactivity `
        --accept-source-agreements --accept-package-agreements @Extra
    # -1978335189: already installed, no newer version.
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne -1978335189) {
        throw "winget install $Id failed with exit code $LASTEXITCODE"
    }
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script in an administrator PowerShell.'
}

$goMod = Join-Path $PSScriptRoot '..\..\go.mod'
$GoVersion = (Select-String -Path $goMod -Pattern '^go\s+(\S+)' | Select-Object -First 1).Matches[0].Groups[1].Value

Write-Output '== Tools from winget'
Install-Winget 'Microsoft.VisualStudio.2022.BuildTools' @('--override',
    '--wait --quiet --norestart --nocache --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended')
Install-Winget 'Kitware.CMake'
Install-Winget 'Ninja-build.Ninja'
Install-Winget 'Google.Protobuf'
Install-Winget 'Git.Git'
Install-Winget 'Python.Python.3.13'
Install-Winget 'Microsoft.DotNet.SDK.10'
Update-Path

Write-Output "== Go $GoVersion"
$goMsi = Join-Path $env:TEMP "go$GoVersion.windows-amd64.msi"
Invoke-WebRequest -Uri "https://go.dev/dl/go$GoVersion.windows-amd64.msi" -OutFile $goMsi
$p = Start-Process msiexec.exe -Wait -PassThru -ArgumentList @('/i', "`"$goMsi`"", '/qn', '/norestart')
if ($p.ExitCode -ne 0) { throw "Go install failed with exit code $($p.ExitCode)" }
Remove-Item $goMsi
Update-Path

Write-Output "== Qt $QtVersion"
Invoke-Native python @('-m', 'pip', 'install', '--quiet', '--upgrade', 'pip', $AqtSource)
Invoke-Native python @('-m', 'aqt', 'install-qt', 'windows', 'desktop', $QtVersion, 'win64_msvc2022_64',
    '-m', 'qtgrpc', 'qt5compat', '-O', $QtDir)

Write-Output "== WiX $WixVersion"
if (Test-Path (Join-Path $WixDir 'wix.exe')) {
    Invoke-Native dotnet @('tool', 'update', 'wix', '--tool-path', $WixDir, '--version', $WixVersion)
} else {
    Invoke-Native dotnet @('tool', 'install', 'wix', '--tool-path', $WixDir, '--version', $WixVersion)
}

Write-Output '== Done'
& go version
& cmake --version | Select-Object -First 1
& ninja --version
& protoc --version
& (Join-Path $WixDir 'wix.exe') --version
Get-Item (Join-Path $QtDir "$QtVersion\msvc2022_64\bin\windeployqt.exe") | Select-Object -ExpandProperty FullName
