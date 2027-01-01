@echo off
rem brain-shim: Windows CMD/PowerShell launcher that lazily downloads the
rem SHA256-verified native binary on first run, then runs it directly.
setlocal EnableExtensions

set "BRAIN_BIN_DIR=%~dp0"
set "BRAIN_REAL=%BRAIN_BIN_DIR%.brain.exe"
if exist "%BRAIN_REAL%" goto :run

set "BRAIN_CACHE_REAL=%LOCALAPPDATA%\brain\bin\.brain.exe"
if exist "%BRAIN_CACHE_REAL%" (
  set "BRAIN_REAL=%BRAIN_CACHE_REAL%"
  goto :run
)

set "BRAIN_ARCH=amd64"
if /I "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "BRAIN_ARCH=arm64"
if /I "%PROCESSOR_ARCHITEW6432%"=="ARM64" set "BRAIN_ARCH=arm64"

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference = 'Stop';" ^
  "[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12;" ^
  "$repo = 'icheer/brain-cli';" ^
  "$arch = $env:BRAIN_ARCH;" ^
  "$dlBase = if ($env:BRAIN_RELEASE_BASE) { $env:BRAIN_RELEASE_BASE } else { 'https://github.com/' + $repo + '/releases/download' };" ^
  "$ver = $env:BRAIN_VERSION;" ^
  "if ($ver) { if (-not $ver.StartsWith('v')) { $ver = 'v' + $ver } }" ^
  "else {" ^
  "  $headers = @{ 'User-Agent' = 'brain-shim' };" ^
  "  $tok = if ($env:GITHUB_TOKEN) { $env:GITHUB_TOKEN } elseif ($env:GH_TOKEN) { $env:GH_TOKEN } else { '' };" ^
  "  if ($tok) { $headers['Authorization'] = 'Bearer ' + $tok };" ^
  "  try { $ver = (Invoke-RestMethod -Uri ('https://api.github.com/repos/' + $repo + '/releases/latest') -Headers $headers).tag_name } catch { $ver = '' };" ^
  "  if (-not $ver) {" ^
  "    $req = [Net.HttpWebRequest]::Create('https://github.com/' + $repo + '/releases/latest');" ^
  "    $req.AllowAutoRedirect = $false; $req.UserAgent = 'brain-shim';" ^
  "    $resp = $req.GetResponse(); $loc = $resp.Headers['Location']; $resp.Close();" ^
  "    if ($loc -match '/releases/tag/([^/?#]+)') { $ver = $Matches[1] }" ^
  "  }" ^
  "};" ^
  "if (-not $ver) { throw 'failed to resolve latest release' };" ^
  "$base = 'brain_' + $ver.TrimStart('v') + '_windows_' + $arch;" ^
  "$targetDir = $env:BRAIN_BIN_DIR.TrimEnd('\');" ^
  "$target = Join-Path $targetDir '.brain.exe';" ^
  "try { $probe = Join-Path $targetDir ('.probe.' + $PID); [IO.File]::WriteAllText($probe, ''); Remove-Item -Force $probe }" ^
  "catch { $targetDir = Join-Path $env:LOCALAPPDATA 'brain\bin'; New-Item -ItemType Directory -Force -Path $targetDir | Out-Null; $target = Join-Path $targetDir '.brain.exe' };" ^
  "$tmp = Join-Path ([IO.Path]::GetTempPath()) ('brain-shim-' + [Guid]::NewGuid().ToString('N'));" ^
  "New-Item -ItemType Directory -Force -Path $tmp | Out-Null;" ^
  "try {" ^
  "  [Console]::Error.WriteLine(('brain: first run - downloading ' + $ver + ' (windows/' + $arch + ')...'));" ^
  "  $tgz = Join-Path $tmp ($base + '.tar.gz');" ^
  "  $sums = Join-Path $tmp 'SHA256SUMS';" ^
  "  Invoke-WebRequest -UseBasicParsing -Uri ($dlBase + '/' + $ver + '/' + $base + '.tar.gz') -OutFile $tgz;" ^
  "  Invoke-WebRequest -UseBasicParsing -Uri ($dlBase + '/' + $ver + '/SHA256SUMS') -OutFile $sums;" ^
  "  $want = '';" ^
  "  foreach ($line in Get-Content $sums) { if ($line -match '^([0-9a-fA-F]{64})\s+\*?(.+)$' -and $Matches[2].Trim() -eq ($base + '.tar.gz')) { $want = $Matches[1].ToLower(); break } };" ^
  "  if (-not $want) { throw ($base + '.tar.gz not found in SHA256SUMS') };" ^
  "  $got = (Get-FileHash -Algorithm SHA256 -Path $tgz).Hash.ToLower();" ^
  "  if ($got -ne $want) { throw ('SHA256 mismatch: expected ' + $want + ', got ' + $got) };" ^
  "  & tar.exe -xzf $tgz -C $tmp 'brain.exe'; if ($LASTEXITCODE -ne 0) { throw 'tar extraction failed' };" ^
  "  $stage = Join-Path $targetDir ('.brain.tmp.' + $PID + '.exe');" ^
  "  Copy-Item -Force (Join-Path $tmp 'brain.exe') $stage;" ^
  "  Move-Item -Force $stage $target;" ^
  "} finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }"
if errorlevel 1 exit /b 1

if exist "%BRAIN_REAL%" goto :run
if exist "%BRAIN_CACHE_REAL%" (
  set "BRAIN_REAL=%BRAIN_CACHE_REAL%"
  goto :run
)
echo brain-shim: native binary missing after bootstrap 1>&2
exit /b 1

:run
"%BRAIN_REAL%" %*
exit /b %ERRORLEVEL%
