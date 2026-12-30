Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Show-Usage {
    param([string]$Message = '')
    if ($Message) {
        [Console]::Error.WriteLine("install.ps1: $Message")
        [Console]::Error.WriteLine('usage: install.ps1 [--prefix DIR] [--destdir DIR] [--uninstall]')
    } else {
        Write-Output 'usage: install.ps1 [--prefix DIR] [--destdir DIR] [--uninstall]'
    }
}

function Remove-TrailingSeparators {
    param([string]$Path)
    if ($Path.Length -eq 0) {
        return $Path
    }
    $trimmed = $Path.TrimEnd('\', '/')
    if ($trimmed.Length -eq 0) {
        return $Path.Substring(0, 1)
    }
    if ($trimmed -match '^[A-Za-z]:$') {
        return "$trimmed\"
    }
    return $trimmed
}

$prefix = if ($null -ne $env:PREFIX) { $env:PREFIX } else { '' }
$destdir = if ($null -ne $env:DESTDIR) { $env:DESTDIR } else { '' }
$uninstall = $false

$i = 0
while ($i -lt $args.Count) {
    $arg = [string]$args[$i]
    switch -Regex ($arg) {
        '^--?uninstall$' {
            $uninstall = $true
        }
        '^--?prefix=(.*)$' {
            $value = $Matches[1]
            if ($value.Length -eq 0) {
                Show-Usage '--prefix requires a directory'
                exit 2
            }
            $prefix = $value
        }
        '^--?prefix$' {
            $i++
            if ($i -ge $args.Count) {
                Show-Usage '--prefix requires a directory'
                exit 2
            }
            $prefix = [string]$args[$i]
            if ($prefix.Length -eq 0) {
                Show-Usage '--prefix requires a directory'
                exit 2
            }
        }
        '^--?destdir=(.*)$' {
            $value = $Matches[1]
            if ($value.Length -eq 0) {
                Show-Usage '--destdir requires a directory'
                exit 2
            }
            $destdir = $value
        }
        '^--?destdir$' {
            $i++
            if ($i -ge $args.Count) {
                Show-Usage '--destdir requires a directory'
                exit 2
            }
            $destdir = [string]$args[$i]
            if ($destdir.Length -eq 0) {
                Show-Usage '--destdir requires a directory'
                exit 2
            }
        }
        '^(?:-h|--help|-\?)$' {
            Show-Usage
            exit 0
        }
        default {
            Show-Usage "unknown argument '$arg'"
            exit 2
        }
    }
    $i++
}

$prefix = Remove-TrailingSeparators $prefix
$destdir = Remove-TrailingSeparators $destdir

$make = $env:MAKE
if ([string]::IsNullOrEmpty($make)) {
    foreach ($candidate in @('make', 'mingw32-make')) {
        if (Get-Command $candidate -ErrorAction SilentlyContinue) {
            $make = $candidate
            break
        }
    }
}
if ([string]::IsNullOrEmpty($make) -or -not (Get-Command $make -ErrorAction SilentlyContinue)) {
    [Console]::Error.WriteLine('install.ps1: make not found on PATH')
    exit 127
}

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$target = if ($uninstall) { 'uninstall' } else { 'install' }
$makeArgs = @('-C', $repo, $target, "DESTDIR=$destdir")
if ($prefix.Length -gt 0) {
    $makeArgs += "prefix=$prefix"
    $makeArgs += "PREFIX=$prefix"
}

& $make @makeArgs
exit $LASTEXITCODE
