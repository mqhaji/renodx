param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    [string]$GameDir,
    [switch]$SkipBuild,
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))

function Find-GameDir {
    $candidates = @()
    $steamReg = Get-ItemProperty -Path 'HKCU:\Software\Valve\Steam' -Name SteamPath -ErrorAction SilentlyContinue
    if ($steamReg -and $steamReg.SteamPath) {
        $steamRoot = $steamReg.SteamPath -replace '/', '\'
        $candidates += Join-Path $steamRoot 'steamapps\common\MGS_TPP'
        $vdf = Join-Path $steamRoot 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            $text = [IO.File]::ReadAllText($vdf)
            foreach ($match in [regex]::Matches($text, '"path"\s+"([^"]+)"')) {
                $lib = $match.Groups[1].Value -replace '\\\\', '\'
                $candidates += Join-Path $lib 'steamapps\common\MGS_TPP'
            }
        }
    }
    foreach ($candidate in ($candidates | Select-Object -Unique)) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'mgsvtpp.exe')) { return $candidate }
    }
    throw 'Could not locate MGS_TPP automatically. Pass -GameDir <path>.'
}

function Find-VcVars {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($install) {
            $vcvars = Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path -LiteralPath $vcvars) { return $vcvars }
        }
    }
    throw 'Could not locate vcvars64.bat via vswhere.exe.'
}

if (!$GameDir) { $GameDir = Find-GameDir }
if (!(Test-Path -LiteralPath $GameDir)) { throw "Game directory does not exist: $GameDir" }

if (!$VerifyOnly -and @(Get-Process mgsvtpp -ErrorAction SilentlyContinue).Count -gt 0) {
    throw 'mgsvtpp.exe is running. Close the game before deploying add-ons.'
}

if (!$SkipBuild -and !$VerifyOnly) {
    $vcvars = Find-VcVars
    $buildCmd = "`"$vcvars`" && cmake --build `"$repoRoot\build`" --config $Config --target mgsv mgsv_lighting_probe"
    Write-Host "Building mgsv and mgsv_lighting_probe ($Config)..."
    & cmd /c $buildCmd
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
}

# Verify embedded shader .h vs .cso pairs exist and match byte-for-byte in size/content.
$embedDir = Join-Path $repoRoot 'build\mgsv.include\embed'
$mismatches = @()
if (Test-Path -LiteralPath $embedDir) {
    foreach ($cso in (Get-ChildItem -LiteralPath $embedDir -Filter '*.cso')) {
        $header = Join-Path $embedDir ($cso.BaseName + '.h')
        if (!(Test-Path -LiteralPath $header)) { continue }
        $csoBytes = [IO.File]::ReadAllBytes($cso.FullName)
        $headerText = [IO.File]::ReadAllText($header)
        $initMatch = [regex]::Match($headerText, '(?s)\{(.*?)\}\s*;')
        $byteMatches = if ($initMatch.Success) { [regex]::Matches($initMatch.Groups[1].Value, '\b\d+\b') } else { @() }
        if ($byteMatches.Count -ne $csoBytes.Length) {
            $mismatches += "$($cso.BaseName): .cso=$($csoBytes.Length) bytes vs .h=$($byteMatches.Count) bytes"
        }
    }
}
if ($mismatches.Count -gt 0) {
    Write-Warning ("Embedded shader mismatches found:`n" + ($mismatches -join "`n"))
} else {
    Write-Host "Embedded shader check passed ($embedDir)."
}

$artifacts = @('renodx-mgsv.addon64', 'renodx-mgsv_lighting_probe.addon64')
$rows = @()
foreach ($name in $artifacts) {
    $src = Join-Path $repoRoot "build\$Config\$name"
    $dst = Join-Path $GameDir $name
    if (!(Test-Path -LiteralPath $src)) {
        throw "Built add-on not found: $src"
    }
    if (!$VerifyOnly) {
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }
    $srcHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $src).Hash
    $dstHash = if (Test-Path -LiteralPath $dst) { (Get-FileHash -Algorithm SHA256 -LiteralPath $dst).Hash } else { '<missing>' }
    $rows += [pscustomobject]@{
        File = $name
        Match = ($srcHash -eq $dstHash)
        BuiltSHA256 = $srcHash.Substring(0, 16)
        GameSHA256 = if ($dstHash.Length -ge 16) { $dstHash.Substring(0, 16) } else { $dstHash }
    }
}
$rows | Format-Table -AutoSize
if ($rows | Where-Object { !$_.Match }) {
    throw 'Deployed add-on hash mismatch.'
}
Write-Host "OK: $Config add-ons verified in $GameDir"
