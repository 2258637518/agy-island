param(
  [switch]$Deploy,
  [switch]$Rollback,
  # Dev deploy target: -TargetDir > $env:AGY_ISLAND_DEPLOY_DIR > official per-user plugin folder.
  [string]$TargetDir = $(if ($env:AGY_ISLAND_DEPLOY_DIR) { $env:AGY_ISLAND_DEPLOY_DIR } else { Join-Path $env:USERPROFILE '.gemini\config\plugins\agy-island' }),
  # Keep backups outside the plugins folder so the host never scans them as plugins.
  [string]$BackupRoot = (Join-Path $env:LOCALAPPDATA 'agy-island\deploy-backups')
)

$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

if (-not $Deploy -and -not $Rollback) {
  $Deploy = $true
}

function Stop-TargetNativeShell {
  param([string]$Dir)
  $exeMatch = (Join-Path $Dir 'native\win32\bin\agy-island.exe').ToLowerInvariant()
  Get-Process -Name 'agy-island' -ErrorAction SilentlyContinue | ForEach-Object {
    try {
      if ($_.Path -and $_.Path.ToLowerInvariant() -eq $exeMatch) {
        Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
      }
    } catch {}
  }
  # Read runtime.json once before inspecting processes to avoid repeated IO and PID-reuse kills.
  $rtPath = Join-Path $env:LOCALAPPDATA 'agy-island\runtime.json'
  $rtPid = 0
  if (Test-Path $rtPath) {
    try {
      $rt = Get-Content $rtPath -Raw | ConvertFrom-Json
      if ($rt.pid) { $rtPid = [int]$rt.pid }
    } catch {}
  }

  # Also stop any running Sidecar node process whose cwd or command line is inside $Dir so host auto-restarts it cleanly.
  $dirLower = $Dir.ToLowerInvariant()
  # Host runs node sidecars using Antigravity.exe --import=.../sidecar_sdk/register_loader.js server.mjs.
  Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | ForEach-Object {
    try {
      $cmd = if ($_.CommandLine) { $_.CommandLine.ToLowerInvariant() } else { '' }
      if ($cmd.Contains('sidecar_sdk') -and $cmd.Contains('server.mjs')) {
        if ($_.ProcessId -eq $rtPid -or $cmd.Contains($dirLower)) {
          Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
        }
      }
    } catch {}
  }
  if ($rtPid -gt 0) {
    try {
      $procInfo = Get-CimInstance Win32_Process -Filter "ProcessId=$rtPid" -ErrorAction SilentlyContinue
      $procCmd = if ($procInfo -and $procInfo.CommandLine) { $procInfo.CommandLine.ToLowerInvariant() } else { '' }
      if ($procCmd.Contains('server.mjs') -and ($procCmd.Contains('sidecar_sdk') -or $procCmd.Contains($dirLower))) {
        Stop-Process -Id $rtPid -Force -ErrorAction SilentlyContinue
      }
    } catch {}
  }
  Start-Sleep -Milliseconds 500
}

function Sync-DirectoryInPlace {
  param([string]$SrcDir, [string]$DstDir, [string[]]$SubDirs, [string[]]$RootFiles)
  if (-not (Test-Path $DstDir)) {
    New-Item -ItemType Directory -Force -Path $DstDir | Out-Null
  }
  # Overwrite files in-place and mirror deletions without deleting $DstDir root so host-held cwd handles stay valid.
  foreach ($d in $SubDirs) {
    $srcSub = Join-Path $SrcDir $d
    $dstSub = Join-Path $DstDir $d
    if (Test-Path $srcSub) {
      New-Item -ItemType Directory -Force -Path $dstSub | Out-Null
      $null = & robocopy $srcSub $dstSub /MIR /NFL /NDL /NJH /NJS /NP
      if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed syncing $srcSub -> $dstSub (exit $LASTEXITCODE)"
      }
    }
  }
  foreach ($f in $RootFiles) {
    $p = Join-Path $SrcDir $f
    if (Test-Path $p) {
      Copy-Item -Force $p (Join-Path $DstDir $f)
    }
  }
  $srcExe = Join-Path $SrcDir 'native\win32\bin\agy-island.exe'
  if (Test-Path $srcExe) {
    $targetNativeBin = Join-Path $DstDir 'native\win32\bin'
    New-Item -ItemType Directory -Force -Path $targetNativeBin | Out-Null
    Copy-Item -Force $srcExe (Join-Path $targetNativeBin 'agy-island.exe')
  }
}

$syncDirs = @('assets', 'hooks', 'skills', 'sidecars', 'ui')
$syncRootFiles = @('plugin.json', 'hooks.json', 'README.md', 'LICENSE', 'CHANGELOG.md', 'install.ps1', 'install.cmd')

if ($Rollback) {
  if (-not (Test-Path $BackupRoot)) {
    throw "Backup root does not exist: $BackupRoot"
  }
  $latest = Get-ChildItem $BackupRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
  if (-not $latest) {
    throw "No backup snapshots found under $BackupRoot"
  }
  Write-Host "[rollback] Restoring from $($latest.FullName) -> $TargetDir"
  Stop-TargetNativeShell -Dir $TargetDir
  Sync-DirectoryInPlace -SrcDir $latest.FullName -DstDir $TargetDir -SubDirs $syncDirs -RootFiles $syncRootFiles
  Write-Host "[rollback] SUCCESS -> $TargetDir"
  exit 0
}

# Verify build artifacts before deploying
$required = @(
  'plugin.json',
  'hooks.json',
  'assets\logo.svg',
  'skills\agy-island\SKILL.md',
  'hooks\report-event.mjs',
  'hooks\pre-tool-gate.mjs',
  'sidecars\island\sidecar.json',
  'sidecars\island\server.mjs',
  'ui\index.html',
  'native\win32\bin\agy-island.exe'
)

foreach ($rel in $required) {
  $full = Join-Path $sourceRoot $rel
  if (-not (Test-Path $full)) {
    throw "Missing required artifact before deploy: $full"
  }
}

Write-Host "[deploy] Target: $TargetDir"
# Backup existing deployment if present
if (Test-Path $TargetDir) {
  New-Item -ItemType Directory -Force -Path $BackupRoot | Out-Null
  $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
  $backupDir = Join-Path $BackupRoot "backup-$stamp"
  Write-Host "[deploy] Backing up existing installation -> $backupDir"
  Copy-Item -Recurse -Force $TargetDir $backupDir

  # Keep only latest 5 backups
  $oldBackups = Get-ChildItem $BackupRoot -Directory | Sort-Object Name -Descending | Select-Object -Skip 5
  foreach ($old in $oldBackups) {
    Remove-Item -Recurse -Force $old.FullName -ErrorAction SilentlyContinue
  }
}

Stop-TargetNativeShell -Dir $TargetDir
Sync-DirectoryInPlace -SrcDir $sourceRoot -DstDir $TargetDir -SubDirs $syncDirs -RootFiles $syncRootFiles

Write-Host "[deploy] Deployed agy-island successfully -> $TargetDir"
