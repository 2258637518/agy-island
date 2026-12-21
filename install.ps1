<#
.SYNOPSIS
  Agy Island one-click installer / updater / uninstaller.

.EXAMPLE
  # Online install or update (latest GitHub release):
  irm https://github.com/GloomyBunny/agy-island/releases/latest/download/install.ps1 | iex

  # Offline: extract the release zip and double-click install.cmd, or run:
  powershell -ExecutionPolicy Bypass -File install.ps1 [-Source <zip|folder>] [-Yes]

  # Uninstall (add -Purge to also delete settings):
  powershell -ExecutionPolicy Bypass -File "$env:USERPROFILE\.gemini\config\plugins\agy-island\install.ps1" -Uninstall
#>
param(
  [string]$Source,
  [switch]$Uninstall,
  [switch]$Purge,
  [switch]$Yes
)

# Messages are ASCII-only on purpose: Windows PowerShell 5.1 and `irm | iex` may decode
# non-ASCII script text with the wrong code page.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$Repo        = 'GloomyBunny/agy-island'
$AssetName   = 'agy-island-win-x64.zip'
$PluginDir   = Join-Path $env:USERPROFILE '.gemini\config\plugins\agy-island'
$DataDir     = Join-Path $env:LOCALAPPDATA 'agy-island'
$RuntimeDirs = @('assets', 'hooks', 'sidecars', 'skills', 'ui')
$RootFiles   = @('plugin.json', 'hooks.json', 'README.md', 'LICENSE', 'CHANGELOG.md', 'install.ps1', 'install.cmd')
$MinNode     = 20

function Info($m) { Write-Host "[agy-island] $m" -ForegroundColor Cyan }
function Ok($m)   { Write-Host "[agy-island] $m" -ForegroundColor Green }
function Warn($m) { Write-Host "[agy-island] $m" -ForegroundColor Yellow }
function Fail($m) { throw $m }

function Confirm-Step($question) {
  if ($Yes) { return $true }
  $ans = Read-Host "$question [Y/n]"
  return ($ans -eq '' -or $ans -match '^(y|yes)$')
}

function Stop-InstalledShell([string]$dir) {
  $exe = (Join-Path $dir 'native\win32\bin\agy-island.exe').ToLowerInvariant()
  Get-Process -Name 'agy-island' -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and $_.Path.ToLowerInvariant().StartsWith($exe)
  } | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
}

# A running exe cannot be overwritten but can be renamed, so move it aside and replace files live.
function Move-LockedExe([string]$dir) {
  $bin = Join-Path $dir 'native\win32\bin'
  Get-ChildItem $bin -Filter 'agy-island.exe.old-*' -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item -Force $_.FullName -ErrorAction SilentlyContinue }
  $exe = Join-Path $bin 'agy-island.exe'
  if (Test-Path $exe) {
    try { Rename-Item -Force $exe "agy-island.exe.old-$([DateTime]::Now.Ticks)" }
    catch { Remove-Item -Force $exe }
  }
}

function Test-WebView2 {
  $id = '{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'
  $keys = @(
    "HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\$id",
    "HKLM:\SOFTWARE\Microsoft\EdgeUpdate\Clients\$id",
    "HKCU:\SOFTWARE\Microsoft\EdgeUpdate\Clients\$id"
  )
  foreach ($k in $keys) {
    $pv = (Get-ItemProperty $k -ErrorAction SilentlyContinue).pv
    if ($pv -and $pv -ne '0.0.0.0') { return $pv }
  }
  return $null
}

function Invoke-Uninstall {
  if (Test-Path $PluginDir) {
    Stop-InstalledShell $PluginDir
    Start-Sleep -Milliseconds 300
    Remove-Item -Recurse -Force $PluginDir
    Ok "Removed $PluginDir"
  } else {
    Warn "Agy Island is not installed at $PluginDir"
  }
  if ($Purge -and (Test-Path $DataDir)) {
    Remove-Item -Recurse -Force $DataDir
    Ok "Removed settings and runtime data at $DataDir"
  }
  Info 'Restart Antigravity to finish uninstalling.'
}

function Test-Environment {
  Info 'Checking environment...'
  if (-not [Environment]::Is64BitOperatingSystem) { Fail 'Agy Island requires 64-bit Windows.' }
  $build = [Environment]::OSVersion.Version.Build
  if ($build -lt 17763) { Fail "Windows 10 1809 (build 17763) or newer is required (current build $build)." }
  Ok "Windows build $build (x64)"

  if (-not (Test-Path (Join-Path $env:USERPROFILE '.gemini'))) {
    Warn 'Antigravity config folder (~/.gemini) not found. Make sure Antigravity is installed and has been started once.'
  }

  # Plugin hooks are executed with the system `node`, so it must be on PATH.
  $nodeOk = $false
  if (Get-Command node -ErrorAction SilentlyContinue) {
    $ver = ((& node --version) -replace '^v', '').Trim()
    if ([int]($ver.Split('.')[0]) -ge $MinNode) { $nodeOk = $true; Ok "Node.js v$ver" }
    else { Warn "Node.js v$ver is too old (need >= $MinNode)." }
  } else {
    Warn "Node.js >= $MinNode was not found on PATH."
  }
  if (-not $nodeOk) {
    if ((Get-Command winget -ErrorAction SilentlyContinue) -and (Confirm-Step 'Install the official Node.js LTS with winget now?')) {
      & winget install --id OpenJS.NodeJS.LTS -e --accept-source-agreements --accept-package-agreements
      if ($LASTEXITCODE -ne 0) { Fail 'Node.js installation failed. Install it from https://nodejs.org and run this script again.' }
      Ok 'Node.js installed (takes effect after restarting Antigravity).'
    } else {
      Fail 'Please install Node.js LTS from https://nodejs.org and run this script again.'
    }
  }

  $wv = Test-WebView2
  if ($wv) { Ok "WebView2 Runtime $wv" }
  else { Warn 'WebView2 Runtime not detected; the chat panel needs it: https://developer.microsoft.com/microsoft-edge/webview2/' }
}

function Expand-ToPluginRoot([string]$zip, [string]$tmp) {
  $dst = Join-Path $tmp 'pkg'
  Expand-Archive -Force -Path $zip -DestinationPath $dst
  $manifest = Get-ChildItem $dst -Recurse -Filter plugin.json | Select-Object -First 1
  if (-not $manifest) { Fail "plugin.json not found inside $zip" }
  return $manifest.DirectoryName
}

function Get-ReleasePackage([string]$tmp) {
  [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
  $base = "https://github.com/$Repo/releases/latest/download"
  $zip = Join-Path $tmp $AssetName
  Info "Downloading $base/$AssetName"
  try {
    Invoke-WebRequest -UseBasicParsing -Uri "$base/$AssetName" -OutFile $zip
  } catch {
    Fail "Download failed ($($_.Exception.Message)). Check your network, or download the zip from https://github.com/$Repo/releases and run install.cmd inside it."
  }
  $expected = $null
  try {
    $raw = (Invoke-WebRequest -UseBasicParsing -Uri "$base/$AssetName.sha256").Content
    if ($raw -is [byte[]]) { $raw = [Text.Encoding]::ASCII.GetString($raw) }
    $expected = ($raw.Trim() -split '\s+')[0].ToLowerInvariant()
  } catch {
    Warn 'Checksum file not available; skipping SHA256 verification.'
  }
  if ($expected) {
    $actual = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
    if ($expected -ne $actual) { Fail "SHA256 mismatch (expected $expected, got $actual)." }
    Ok 'SHA256 verified'
  }
  return (Expand-ToPluginRoot $zip $tmp)
}

function Invoke-Install {
  Test-Environment

  $tmp = Join-Path ([IO.Path]::GetTempPath()) "agy-island-install-$([Guid]::NewGuid().ToString('N'))"
  New-Item -ItemType Directory -Force -Path $tmp | Out-Null
  try {
    $scriptDir = if ($PSCommandPath) { Split-Path -Parent $PSCommandPath } else { $null }
    if ($Source) {
      $full = (Resolve-Path $Source).Path
      $srcRoot = if ((Get-Item $full).PSIsContainer) { $full } else { Expand-ToPluginRoot $full $tmp }
    } elseif ($scriptDir -and (Test-Path (Join-Path $scriptDir 'plugin.json'))) {
      $srcRoot = $scriptDir
    } else {
      $srcRoot = Get-ReleasePackage $tmp
    }

    $manifest = Get-Content -Raw -Encoding UTF8 (Join-Path $srcRoot 'plugin.json') | ConvertFrom-Json
    if ($manifest.name -ne 'agy-island') { Fail "Not an Agy Island package: $srcRoot" }
    $srcExe = Join-Path $srcRoot 'native\win32\bin\agy-island.exe'
    if (-not (Test-Path $srcExe)) {
      Fail 'native\win32\bin\agy-island.exe is missing. Use the release zip, or run "npm run build:native" in a source checkout first.'
    }

    $srcFull = [IO.Path]::GetFullPath($srcRoot).TrimEnd('\')
    $dstFull = [IO.Path]::GetFullPath($PluginDir).TrimEnd('\')
    if ($srcFull -ieq $dstFull) {
      Ok "Already located in the plugin folder: $PluginDir"
    } else {
      $oldManifest = Join-Path $PluginDir 'plugin.json'
      if (Test-Path $oldManifest) {
        $old = (Get-Content -Raw -Encoding UTF8 $oldManifest | ConvertFrom-Json).version
        Info "Updating v$old -> v$($manifest.version)"
      } else {
        Info "Installing v$($manifest.version) -> $PluginDir"
      }

      $binDir = Join-Path $PluginDir 'native\win32\bin'
      New-Item -ItemType Directory -Force -Path $binDir | Out-Null
      Move-LockedExe $PluginDir
      foreach ($d in $RuntimeDirs) {
        $dst = Join-Path $PluginDir $d
        if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
        Copy-Item -Recurse -Force (Join-Path $srcRoot $d) $dst
      }
      foreach ($f in $RootFiles) {
        $p = Join-Path $srcRoot $f
        if (Test-Path $p) { Copy-Item -Force $p (Join-Path $PluginDir $f) }
      }
      $dstExe = Join-Path $binDir 'agy-island.exe'
      Copy-Item -Force $srcExe $dstExe
      Unblock-File -Path $dstExe -ErrorAction SilentlyContinue
      # Old shell keeps running from the renamed file; stop it so the sidecar relaunches the new one.
      Stop-InstalledShell $PluginDir
      Start-Sleep -Milliseconds 200
      Get-ChildItem $binDir -Filter 'agy-island.exe.old-*' -ErrorAction SilentlyContinue |
        ForEach-Object { Remove-Item -Force $_.FullName -ErrorAction SilentlyContinue }
    }

    Ok "Agy Island v$($manifest.version) is installed."
    Write-Host ''
    Write-Host '  Next steps:'
    Write-Host '    1. Restart Antigravity if it is running.'
    Write-Host '    2. Open Settings -> Plugins and make sure "Agy Island" is enabled.'
    Write-Host '    3. When the island appears, press Alt+Q to open the chat panel.'
    Write-Host ''
  } finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
  }
}

try {
  if ($Uninstall) { Invoke-Uninstall } else { Invoke-Install }
} catch {
  Write-Host "[agy-island] $($_.Exception.Message)" -ForegroundColor Red
  # Only set a process exit code when run as a file; `exit` under `irm | iex` would close the user's shell.
  if ($PSCommandPath) { exit 1 }
}
