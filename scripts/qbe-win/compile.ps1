# Builds a native Windows QBE 1.3 executable with an MSVC-compatible
# compiler. Mirrors scripts/build-qbe.sh: the pinned source archive is
# verified before extraction, then all QBE targets are compiled with the
# same compiler selected for qcc.
param(
  [string]$Cc = "clang-cl",
  [string]$Out = "qcc-qbe.exe",
  [string]$Cflags = "/O2",
  [string]$IncludeDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Get-Sha256Hex([string]$Path) {
  $sha = [System.Security.Cryptography.SHA256]::Create()
  try {
    $stream = [System.IO.File]::OpenRead($Path)
    try {
      $bytes = $sha.ComputeHash($stream)
      return ([BitConverter]::ToString($bytes) -replace "-", "").ToLowerInvariant()
    } finally {
      $stream.Dispose()
    }
  } finally {
    $sha.Dispose()
  }
}
$version = "1.3"
$digest = "d587905d620dc5e1d2bfa7c2cc642b9b837aa89a3188c6e37b53d756cf66e320"
$url = "https://c9x.me/compile/release/qbe-$version.tar.xz"
$work = Join-Path $root "build\win\qbe"
$srcDir = Join-Path $work "qbe-$version"
$objDir = Join-Path $root "build\win\qbe-obj"
$archive = Join-Path $work "qbe-$version.tar.xz"
$outPath = if ([IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }

New-Item -ItemType Directory -Force -Path $work | Out-Null
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

if (-not (Test-Path $archive)) {
  $part = "$archive.part"
  $complete = $false
  try {
    if (Get-Command curl.exe -ErrorAction SilentlyContinue) {
      & curl.exe -fsSL --proto "=https" --retry 2 -o $part $url
      if ($LASTEXITCODE -ne 0) { throw "failed to download $url" }
    } else {
      [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
      Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $part
    }
    $actual = Get-Sha256Hex $part
    if ($actual -ne $digest) { throw "qbe-$version SHA-256 mismatch: $actual" }
    Move-Item -Force $part $archive
    $complete = $true
  } finally {
    if (-not $complete -and (Test-Path $part)) { Remove-Item -Force $part }
  }
} else {
  $actual = Get-Sha256Hex $archive
  if ($actual -ne $digest) { throw "qbe-$version SHA-256 mismatch: $actual" }
}

if (Test-Path $srcDir) { Remove-Item -Recurse -Force $srcDir }
Push-Location $work
try {
  & tar.exe -xf $archive
  if ($LASTEXITCODE -ne 0) { throw "failed to extract $archive" }
} finally {
  Pop-Location
}

$config = "#define Deftgt T_amd64_sysv`n"
[IO.File]::WriteAllText((Join-Path $srcDir "config.h"), $config, [Text.Encoding]::ASCII)

$sources = @(
  "main.c", "util.c", "parse.c", "abi.c", "cfg.c", "mem.c", "ssa.c",
  "alias.c", "load.c", "copy.c", "fold.c", "gvn.c", "gcm.c", "simpl.c",
  "ifopt.c", "live.c", "spill.c", "rega.c", "emit.c",
  "amd64/targ.c", "amd64/sysv.c", "amd64/isel.c", "amd64/emit.c",
  "amd64/winabi.c",
  "arm64/targ.c", "arm64/abi.c", "arm64/isel.c", "arm64/emit.c",
  "rv64/targ.c", "rv64/abi.c", "rv64/isel.c", "rv64/emit.c"
)

$flags = @($Cflags -split "\s+" | Where-Object { $_ -ne "" })
$flags += @(
  "/nologo", "/TC", "/std:c11",
  "/D_CRT_SECURE_NO_WARNINGS", "/D_CRT_NONSTDC_NO_WARNINGS",
  "/D_CRT_DECLARE_NONSTDC_NAMES=0"
)
if ($IncludeDir -ne "") { $flags += "/I$IncludeDir" }

$objs = @()
foreach ($rel in $sources) {
  $src = Join-Path $srcDir $rel
  $obj = Join-Path $objDir (($rel -replace "[/\\]", "_") -replace "\.c$", ".obj")
  & $Cc @flags "/c" $src "/Fo:$obj"
  if ($LASTEXITCODE -ne 0) { throw "failed to compile $rel" }
  $objs += $obj
}

$getoptSrc = Join-Path $IncludeDir "getopt.c"
$getoptObj = Join-Path $objDir "getopt.obj"
& $Cc @flags "/c" $getoptSrc "/Fo:$getoptObj"
if ($LASTEXITCODE -ne 0) { throw "failed to compile getopt.c" }
$objs += $getoptObj

& $Cc "/nologo" @objs "/Fe:$outPath"
if ($LASTEXITCODE -ne 0) { throw "failed to link $outPath" }
