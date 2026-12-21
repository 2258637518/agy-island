param(
  [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcDir = Join-Path $scriptDir 'src'
$binDir = Join-Path $scriptDir 'bin'
$objDir = Join-Path $scriptDir 'obj'
$depsDir = Join-Path $scriptDir '.deps\webview2'

New-Item -ItemType Directory -Force -Path $binDir, $objDir, $depsDir | Out-Null

# 1. Locate MSVC via vswhere (include prerelease/Insiders)
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
  throw "vswhere.exe not found at $vswhere"
}
$vsPath = & $vswhere -all -prerelease -products * -latest -property installationPath
if (-not $vsPath) {
  throw "Visual Studio C++ toolchain not found"
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
  throw "vcvars64.bat not found at $vcvars"
}

Write-Host "[build] Using VS at: $vsPath"

# Import vcvars64 environment into current PowerShell process
$envDump = cmd /c "`"$vcvars`" >nul && set"
foreach ($line in $envDump) {
  if ($line -match '^([^=]+)=(.*)$') {
    [System.Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
  }
}

# 2. Ensure WebView2 static headers & lib exist
$wvHeader = Join-Path $depsDir 'include\WebView2.h'
$wvLib = Join-Path $depsDir 'x64\WebView2LoaderStatic.lib'
if (-not (Test-Path $wvHeader) -or -not (Test-Path $wvLib)) {
  Write-Host "[build] Downloading Microsoft.Web.WebView2 NuGet package..."
  $nupkgUrl = 'https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4402.50/microsoft.web.webview2.1.0.4402.50.nupkg'
  $zipPath = Join-Path $depsDir 'webview2.zip'
  $extractDir = Join-Path $depsDir 'pkg'
  Invoke-WebRequest -Uri $nupkgUrl -OutFile $zipPath -UseBasicParsing
  if (Test-Path $extractDir) { Remove-Item -Recurse -Force $extractDir }
  Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force

  New-Item -ItemType Directory -Force -Path (Join-Path $depsDir 'include'), (Join-Path $depsDir 'x64') | Out-Null
  Copy-Item (Join-Path $extractDir 'build\native\include\WebView2.h') $wvHeader -Force
  $wvEnvOpt = Join-Path $extractDir 'build\native\include\WebView2EnvironmentOptions.h'
  if (Test-Path $wvEnvOpt) {
    Copy-Item $wvEnvOpt (Join-Path $depsDir 'include\WebView2EnvironmentOptions.h') -Force
  }
  Copy-Item (Join-Path $extractDir 'build\native\x64\WebView2LoaderStatic.lib') $wvLib -Force
  Remove-Item -Force $zipPath -ErrorAction SilentlyContinue
  Remove-Item -Recurse -Force $extractDir -ErrorAction SilentlyContinue
}

# 3. Compile main Win32 native shell (/MT static CRT, zero runtime DLL dependencies)
$exePath = Join-Path $binDir 'agy-island.exe'
$mainSources = @(
  'src\main.cpp',
  'src\mini_json.cpp',
  'src\hotkey.cpp',
  'src\state_machine.cpp',
  'src\host_utils.cpp',
  'src\http_client.cpp',
  'src\frame_conductor.cpp',
  'src\capsule_window.cpp',
  'src\capsule_manager.cpp',
  'src\hover_pill_window.cpp',
  'src\card_popup_window.cpp',
  'src\panel_window.cpp',
  'src\screen_capture.cpp',
  'src\region_selector.cpp',
  'src\taskbar_utils.cpp'
)

Write-Host "[build] Compiling agy-island.exe..."
Push-Location $scriptDir
try {
  & cl.exe /nologo /MP /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX `
    /Isrc /I.deps\webview2\include /Foobj\ /Fe"bin\agy-island.exe" `
    @mainSources `
    /link /SUBSYSTEM:WINDOWS `
    'user32.lib', 'gdi32.lib', 'd2d1.lib', 'dwrite.lib', 'dwmapi.lib', 'shell32.lib', 'ole32.lib', 'winhttp.lib', 'advapi32.lib', 'psapi.lib', 'winmm.lib', 'windowscodecs.lib', `
    .deps\webview2\x64\WebView2LoaderStatic.lib
  if ($LASTEXITCODE -ne 0) {
    throw "cl.exe failed with exit code $LASTEXITCODE"
  }

  # Embed PerMonitorV2 manifest
  & mt.exe -nologo -manifest 'src\app.manifest' "-outputresource:bin\agy-island.exe;#1"
  if ($LASTEXITCODE -ne 0) {
    throw "mt.exe failed with exit code $LASTEXITCODE"
  }

  # 4. Verify zero external runtime dependencies via dumpbin /dependents
  Write-Host "[build] Verifying static CRT & WebView2Loader linkage..."
  $depsOut = & dumpbin.exe /nologo /dependents 'bin\agy-island.exe'
  $depsOut | ForEach-Object { Write-Host "  $_" }
  $forbidden = $depsOut | Where-Object { $_ -match 'VCRUNTIME|MSVCP|ucrtbase|WebView2Loader\.dll' }
  if ($forbidden) {
    throw "Forbidden dynamic runtime dependency detected: $($forbidden -join ', ')"
  }

  # 5. Compile and run C++ unit tests
  if (-not $SkipTests) {
    Write-Host "[build] Compiling agy-island-tests.exe..."
    & cl.exe /nologo /MP /std:c++20 /EHsc /W4 /O2 /MT /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX `
      /I. /Isrc /Foobj\ /Fe"bin\agy-island-tests.exe" `
      tests_main.cpp src\mini_json.cpp src\hotkey.cpp src\state_machine.cpp src\screen_capture.cpp src\host_utils.cpp src\taskbar_utils.cpp `
      /link user32.lib gdi32.lib dwmapi.lib ole32.lib shell32.lib psapi.lib advapi32.lib windowscodecs.lib
    if ($LASTEXITCODE -ne 0) {
      throw "Test compilation failed with exit code $LASTEXITCODE"
    }
    & 'bin\agy-island-tests.exe'
    if ($LASTEXITCODE -ne 0) {
      throw "C++ unit tests failed with exit code $LASTEXITCODE"
    }
  }
} finally {
  Pop-Location
}

Write-Host "[build] SUCCESS -> $exePath"
