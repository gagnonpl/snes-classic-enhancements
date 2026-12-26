# Requirements: 7-Zip executable with SquashFS support, and Windows tar.exe.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string] $Firmware,

    [Parameter(Position = 1)]
    [string] $Output,

    [string] $SevenZipPath
)

$ErrorActionPreference = 'Stop'

function Get-MD5([string] $Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm MD5).Hash.ToLowerInvariant()
}

function Find-SevenZip {
    if ($SevenZipPath) {
        $item = Get-Item -LiteralPath $SevenZipPath
        if ($item.PSIsContainer) {
            throw "Expected a path to the full 7-Zip executable, not a directory."
        }
        return $item.FullName
    }
    $bundled = Join-Path $PSScriptRoot 'windows\7z.exe'
    if (Test-Path -LiteralPath $bundled -PathType Leaf) {
        return $bundled
    }
    $command = Get-Command 7z.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($command) {
        return $command.Source
    }
    foreach ($dir in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
        if ($dir) {
            $candidate = Join-Path $dir '7-Zip\7z.exe'
            if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                return $candidate
            }
        }
    }
    throw "7-Zip was not found. Install full 7-Zip from https://www.7-zip.org/ or specify -SevenZipPath."
}

function Assert-RegularFile([string] $Path) {
    $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop
    if ($item.PSIsContainer -or $item.Length -le 0 -or
        ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Missing or invalid file: $Path"
    }
}

$stage = $null
$tempOutput = $null
try {
    $repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
    $module = Join-Path $repo 'hmods\nes-integration'
    $image = (Get-Item -LiteralPath $Firmware).FullName
    Assert-RegularFile $image
    if ($Output) {
        $outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
    } else {
        $outputPath = Join-Path $repo 'hmods\nes-integration.hmod'
    }
    if ([IO.Path]::GetExtension($outputPath) -ne '.hmod' -or
        (Test-Path -LiteralPath $outputPath -PathType Container)) {
        throw "Output must be a .hmod file."
    }
    $outputDir = [IO.Path]::GetDirectoryName($outputPath)
    if (-not (Test-Path -LiteralPath $outputDir -PathType Container)) {
        throw "Output directory does not exist: $outputDir"
    }
    if ($image -eq $outputPath) {
        throw "Input and output cannot be the same file."
    }

    $hash = Get-MD5 $image
    $known = @()
    foreach ($line in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'supported-firmwares.md5')) {
        if ($line -match '^([0-9a-fA-F]{32})\s+(\S+)$' -and $Matches[1] -eq $hash) {
            $known += $Matches[2]
        }
    }
    if ($known.Count -ne 1) {
        throw "Unsupported firmware MD5: $hash (see supported-firmwares.md5)"
    }
    $firmwareName = $known[0]
    $payloads = @()
    foreach ($line in Get-Content -LiteralPath (Join-Path $PSScriptRoot 'supported-payloads.md5')) {
        if ($line -match '^([0-9a-fA-F]{32})\s+(\S+)$' -and $Matches[2] -eq $firmwareName) {
            $payloads += $Matches[1].ToLowerInvariant()
        }
    }
    if ($payloads.Count -ne 1) {
        throw "Missing payload checksum for $firmwareName"
    }
    $expectedPayload = $payloads[0]
    Write-Host "Verified firmware: $firmwareName ($hash)"

    foreach ($helper in @('bin\unblock-signals', 'usr\lib\kachi-playtime.so')) {
        $helperPath = Join-Path $module $helper
        if (-not (Test-Path -LiteralPath $helperPath -PathType Leaf)) {
            throw "Missing prebuilt helper: $helper. Use a complete release; developers can run build-helpers.sh."
        }
        Assert-RegularFile $helperPath
    }
    Assert-RegularFile (Join-Path $module 'readme.md')
    Assert-RegularFile (Join-Path $module 'bin\clover-kachikachi')

    $sevenZip = Find-SevenZip
    $tar = Get-Command tar.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if (-not $tar) {
        throw "Windows tar.exe was not found. Use Windows 10/11 with tar.exe available."
    }

    $stage = Join-Path ([IO.Path]::GetTempPath()) ('nes-integration-' + [guid]::NewGuid().ToString('N'))
    $extracted = Join-Path $stage 'extracted'
    $pkg = Join-Path $stage 'package'
    New-Item -ItemType Directory -Path $extracted, $pkg | Out-Null

    Write-Host 'Extracting Kachikachi and its resources...'
    & $sevenZip x -y "-o$extracted" $image 'usr/bin/kachikachi' 'usr/bin/clover-kachikachi' 'usr/share/kachikachi' 'usr/share/kachikachi/*'
    if ($LASTEXITCODE -ne 0) {
        throw "7-Zip extraction failed (exit $LASTEXITCODE)."
    }

    [string[]] $required = @(
        'usr/bin/kachikachi',
        'usr/bin/clover-kachikachi',
        'usr/share/kachikachi/fds_bios.bin',
        'usr/share/kachikachi/tv_overlay_hi.png',
        'usr/share/kachikachi/tv_overlay_lo.png'
    )
    foreach ($path in $required) {
        Assert-RegularFile (Join-Path $extracted $path)
    }

    $resources = Join-Path $extracted 'usr\share\kachikachi'
    [string[]] $paths = @('usr/bin/kachikachi', 'usr/bin/clover-kachikachi')
    foreach ($item in Get-ChildItem -LiteralPath $resources -Force -Recurse) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Unexpected reparse point in payload: $($item.FullName)"
        }
        if (-not $item.PSIsContainer) {
            $paths += $item.FullName.Substring($extracted.Length + 1).Replace('\', '/')
        }
    }
    # Reproduce LC_ALL=C, GNU md5sum's two-space separator, and Unix LF.
    [Array]::Sort($paths, [StringComparer]::Ordinal)
    $lines = foreach ($path in $paths) {
        (Get-MD5 (Join-Path $extracted $path)) + '  ' + $path
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes(($lines -join "`n") + "`n")
    $hasher = [Security.Cryptography.MD5]::Create()
    try {
        $fingerprint = [BitConverter]::ToString($hasher.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $hasher.Dispose()
    }
    if ($fingerprint -ne $expectedPayload) {
        throw "Extracted payload does not match the tested firmware."
    }
    Write-Host "Verified extracted payload."

    $bin = Join-Path $pkg 'bin'
    $lib = Join-Path $pkg 'usr\lib'
    $share = Join-Path $pkg 'usr\share'
    New-Item -ItemType Directory -Path $bin, $lib, $share -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $module 'readme.md') -Destination $pkg
    if ($firmwareName -match '^dp-(nes|hvc)-release-') {
        $runtime = [IO.File]::ReadAllBytes((Join-Path $module 'usr\lib\kachi-playtime.so'))
        if (-not [Text.Encoding]::ASCII.GetString($runtime).Contains('kachi_rewind_abi_v2')) {
            throw "Stale NES helper. Run bash tools/nes-integration/build-helpers.sh first."
        }
        $bootDir = Join-Path $pkg 'etc\init.d'
        $hookDir = Join-Path $pkg 'etc\nes-integration'
        New-Item -ItemType Directory -Path $bootDir, $hookDir -Force | Out-Null
        $sourceDir = Join-Path $repo 'src\nes-integration'
        $bootText = [IO.File]::ReadAllText((Join-Path $sourceDir 'nes-hold-a.sh'))
        $luaText = [IO.File]::ReadAllText((Join-Path $sourceDir 'nes-hold-a.lua'))
        [IO.File]::WriteAllText((Join-Path $bootDir 'S02nesholda'), $bootText.Replace("`r`n", "`n"), [Text.UTF8Encoding]::new($false))
        [IO.File]::WriteAllText((Join-Path $hookDir 'nes-hold-a.lua'), $luaText.Replace("`r`n", "`n"), [Text.UTF8Encoding]::new($false))
    }
    # Force LF without changing the script's contents if an older checkout has CRLF.
    $wrapper = [IO.File]::ReadAllText((Join-Path $module 'bin\clover-kachikachi'))
    [IO.File]::WriteAllText((Join-Path $bin 'clover-kachikachi'),
        $wrapper.Replace("`r`n", "`n"), [Text.UTF8Encoding]::new($false))
    Copy-Item -LiteralPath (Join-Path $module 'bin\unblock-signals') -Destination $bin
    Copy-Item -LiteralPath (Join-Path $module 'usr\lib\kachi-playtime.so') -Destination $lib
    Copy-Item -LiteralPath (Join-Path $extracted 'usr\bin\kachikachi') -Destination $bin
    Copy-Item -LiteralPath (Join-Path $extracted 'usr\bin\clover-kachikachi') -Destination (Join-Path $bin 'clover-kachikachi.orig')
    Copy-Item -LiteralPath $resources -Destination $share -Recurse

    # Hakchi normalizes executable permissions for bin files during installation.
    $tempOutput = Join-Path $outputDir ('.nes-integration-' + [guid]::NewGuid().ToString('N') + '.tmp')
    & $tar.Source -czf $tempOutput -C $pkg .
    if ($LASTEXITCODE -ne 0) {
        throw "tar.exe failed (exit $LASTEXITCODE)."
    }
    Move-Item -LiteralPath $tempOutput -Destination $outputPath -Force
    $tempOutput = $null
    Write-Host "Created: $outputPath"
    Write-Host 'This hmod contains Nintendo firmware files for your own local use; do not redistribute it.'
} catch {
    Write-Error $_ -ErrorAction Continue
    exit 1
} finally {
    if ($tempOutput -and (Test-Path -LiteralPath $tempOutput)) {
        Remove-Item -LiteralPath $tempOutput -Force -ErrorAction SilentlyContinue
    }
    if ($stage -and (Test-Path -LiteralPath $stage)) {
        Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
    }
}
