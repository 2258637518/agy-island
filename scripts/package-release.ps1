param(
  [string]$OutDir
)

# Builds dist/agy-island-win-x64.zip (+ .sha256 & install.ps1) containing only runtime files.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $OutDir) { $OutDir = Join-Path $root 'dist' }

$plugin = Get-Content -Raw -Encoding UTF8 (Join-Path $root 'plugin.json') | ConvertFrom-Json
$pkg = Get-Content -Raw -Encoding UTF8 (Join-Path $root 'package.json') | ConvertFrom-Json
if ($plugin.version -ne $pkg.version) {
  throw "Version mismatch: plugin.json=$($plugin.version) package.json=$($pkg.version)"
}
$version = $plugin.version

$runtimeDirs = @('assets', 'hooks', 'sidecars', 'skills', 'ui')
$runtimeFiles = @('plugin.json', 'hooks.json', 'README.md', 'LICENSE', 'CHANGELOG.md', 'install.ps1', 'install.cmd')
$exeRel = 'native\win32\bin\agy-island.exe'

foreach ($rel in $runtimeDirs + $runtimeFiles + $exeRel) {
  if (-not (Test-Path (Join-Path $root $rel))) { throw "Missing release input: $rel" }
}

# Guard against shipping a stale exe built before the latest native source change.
$exeTime = (Get-Item (Join-Path $root $exeRel)).LastWriteTimeUtc
$newestSrc = Get-ChildItem (Join-Path $root 'native\win32\src') -File |
  Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1
if ($newestSrc.LastWriteTimeUtc -gt $exeTime) {
  throw "agy-island.exe is older than $($newestSrc.Name); run 'npm run build:native' first."
}

$stage = Join-Path $OutDir 'stage'
if (Test-Path $OutDir) {
  Get-ChildItem $OutDir -File | Where-Object { $_.Name -like 'agy-island*.zip*' -or $_.Name -eq 'install.ps1' } |
    ForEach-Object { Remove-Item -Force $_.FullName }
}
$pluginStage = Join-Path $stage 'agy-island'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $pluginStage | Out-Null

foreach ($d in $runtimeDirs) {
  Copy-Item -Recurse -Force (Join-Path $root $d) (Join-Path $pluginStage $d)
}
foreach ($f in $runtimeFiles) {
  Copy-Item -Force (Join-Path $root $f) (Join-Path $pluginStage $f)
}
$binStage = Join-Path $pluginStage 'native\win32\bin'
New-Item -ItemType Directory -Force -Path $binStage | Out-Null
Copy-Item -Force (Join-Path $root $exeRel) $binStage

# Stable asset name so releases/latest/download/<name> always resolves to the newest build.
$zipName = 'agy-island-win-x64.zip'
$zipPath = Join-Path $OutDir $zipName
if (Test-Path $zipPath) { Remove-Item -Force $zipPath }

# .NET Framework's CreateFromDirectory writes '\' separators; add entries manually with '/' for cross-tool compatibility.
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$stagePrefix = (Resolve-Path $stage).Path.TrimEnd('\') + '\'
$zip = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
try {
  Get-ChildItem -Recurse -File $stage | Sort-Object FullName | ForEach-Object {
    $entryName = $_.FullName.Substring($stagePrefix.Length).Replace('\', '/')
    [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $_.FullName, $entryName, [System.IO.Compression.CompressionLevel]::Optimal)
  }
} finally {
  $zip.Dispose()
}
Remove-Item -Recurse -Force $stage

$hash = (Get-FileHash -Algorithm SHA256 $zipPath).Hash.ToLowerInvariant()
Set-Content -Encoding ASCII -Path "$zipPath.sha256" -Value "$hash  $zipName"
# Standalone installer asset for the `irm .../install.ps1 | iex` one-liner.
Copy-Item -Force (Join-Path $root 'install.ps1') (Join-Path $OutDir 'install.ps1')

$sizeKb = [math]::Round((Get-Item $zipPath).Length / 1KB, 1)
Write-Host "[package] v$version -> $zipPath ($sizeKb KB)"
Write-Host "[package] sha256 $hash"
Write-Host "[package] upload to GitHub Release v${version}: $zipName, $zipName.sha256, install.ps1"
