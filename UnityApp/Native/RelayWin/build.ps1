# Builds RelayWin.dll (MN1 Relay's Windows side) into Assets/Plugins/x86_64.
# Needs Visual Studio (or the Build Tools) with "Desktop development with C++" and a Windows 10/11 SDK.
# The WebView2 SDK (NuGet package Microsoft.Web.WebView2) is fetched into packages/ the first time.
#   powershell -ExecutionPolicy Bypass -File UnityApp\Native\RelayWin\build.ps1
param(
    [string]$WebView2Version = "1.0.4370.26",
    [string]$UnityVersion = "6000.3.27f1"
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$sdk = Join-Path $here "packages\Microsoft.Web.WebView2.$WebView2Version"
if (-not (Test-Path "$sdk\build\native\include\WebView2.h")) {
    $nupkg = Join-Path $here "packages\webview2.$WebView2Version.zip"
    New-Item -ItemType Directory -Force (Split-Path $nupkg) | Out-Null
    Write-Host "Fetching Microsoft.Web.WebView2 $WebView2Version from nuget.org"
    Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$WebView2Version/microsoft.web.webview2.$WebView2Version.nupkg" -OutFile $nupkg
    Expand-Archive $nupkg $sdk -Force
    Remove-Item $nupkg
}

# Unity's native plugin headers (IUnityGraphicsD3D11.h).
$unityApi = "C:\Program Files\Unity\Hub\Editor\$UnityVersion\Editor\Data\PluginAPI"
if (-not (Test-Path "$unityApi\IUnityGraphicsD3D11.h")) { throw "Unity $UnityVersion's PluginAPI folder not found: $unityApi" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio with the C++ tools was not found" }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"

$out = Join-Path $here "..\..\Assets\Plugins\x86_64"
New-Item -ItemType Directory -Force $out | Out-Null
$obj = Join-Path $here "obj"
New-Item -ItemType Directory -Force $obj | Out-Null

$cl = "cl /nologo /LD /O2 /EHsc /std:c++20 /permissive- /utf-8 /MT /W3 /DUNICODE /D_UNICODE " +
      "/I`"$sdk\build\native\include`" /I`"$unityApi`" /Fo`"$obj\\`" `"$here\RelayWin.cpp`" " +
      "/link /LIBPATH:`"$sdk\build\native\x64`" /OUT:`"$out\RelayWin.dll`" /IMPLIB:`"$obj\RelayWin.lib`""
# (cmd's own redirections: vcvars64 writes notes to stderr, which Windows PowerShell would take as an error)
cmd /c "`"$vcvars`" >nul 2>&1 && $cl 2>&1"
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host "Built $((Resolve-Path "$out\RelayWin.dll").Path)"
