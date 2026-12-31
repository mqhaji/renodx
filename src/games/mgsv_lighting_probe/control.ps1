param(
    [ValidateSet('Status', 'Compile', 'Reload', 'Restore', 'ConfigureDenoiser', 'ReflectionCamera', 'Profile', 'Stability', 'Mark', 'CancelStability', 'PresentWatch', 'CancelPresentWatch', 'Ownership', 'CancelOwnership', 'PluginTiming', 'Setting', 'D3D12Timing', 'CpuTiming', 'Measure', 'Lua', 'Gamepad', 'LiveShaders', 'Screenshot', 'FrameTimeline', 'SceneCensus', 'EngineState', 'Dred', 'D3D12Capture', 'ShaderHit', 'Highlight', 'Compare', 'Watch')]
    [string]$Action = 'Status',
    [ValidateSet('Reflections', 'Bend', 'ShadowPixels', 'ReflectionPixels', 'MaterialPixels', 'Pixels', 'Reconstruction')]
    [string]$Feature = 'Reflections',
    [ValidateSet('Default', 'NoStabilization', 'SpatialOnly', 'TrackingPrepassOnly', 'ShortHistory')]
    [string]$DenoiserMode = 'Default',
    [int]$ProcessId = 0,
    [string]$SourceDirectory,
    [string]$OutputDirectory,
    [ValidatePattern('^0x[0-9A-Fa-f]{8}$')]
    [string[]]$PixelShader,
    [string[]]$File = @(),
    [string]$WatchPath,
    [ValidateSet('Debug', 'Release')]
    [string]$BuildConfig = 'Release',
    [string[]]$Shader = @(),
    [uint32]$Generation = 1,
    [ValidateRange(1, 6000)]
    [int]$Frames = 120,
    [ValidateRange(16, 2048)]
    [int]$BudgetMiB = 512,
    [ValidateLength(0, 160)]
    [string]$Label = 'unlabeled',
    [switch]$Pixels,
    [switch]$Lean,
    [switch]$Patches,
    [float[]]$PatchRegion,
    [switch]$DrawInventory,
    [switch]$Timing,
    [switch]$Prebuilt,
    [switch]$PreTonemap,
    [switch]$Layers,
    [switch]$KeepRaw,
    [switch]$Clear,
    [float[]]$Color,
    [switch]$FreezeClock,
    [switch]$IncludeTimeline,
    [switch]$NoWait,
    [string[]]$SnapshotShader = @(),
    [string[]]$SnapshotRole = @(),
    [string]$Key,
    [string[]]$Settings = @(),
    [string]$Code,
    [float]$Value = 0,
    [string[]]$Configurations = @(),
    [string[]]$Presets = @(),
    [string[]]$Overrides = @(),
    [ValidateRange(0, 16)]
    [int]$Captures = 3,
    [ValidateRange(0, 60)]
    [int]$WarmupSeconds = 3,
    [ValidateRange(1, 60)]
    [int]$TimeoutSeconds = 25,
    [int]$RunningSettingsBytes = 0
)

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$mgsvRoot = Join-Path $repoRoot 'src/games/mgsv'
$shaderRoot = Join-Path $mgsvRoot 'lighting/reflections'
if ($Feature -eq 'Bend') { $shaderRoot = Join-Path $mgsvRoot 'lighting/shadows/contact' }
if ($Feature -eq 'ShadowPixels') { $shaderRoot = Join-Path $mgsvRoot 'lighting/native' }
if ($Feature -in @('ReflectionPixels', 'MaterialPixels', 'Pixels')) { $shaderRoot = $mgsvRoot }
$pixelFeatures = @('ShadowPixels', 'ReflectionPixels', 'MaterialPixels', 'Pixels')
if ($Feature -eq 'Reconstruction') { $shaderRoot = Join-Path $mgsvRoot 'reconstruction' }
if (!$SourceDirectory) { $SourceDirectory = $shaderRoot }
$requestId = [Guid]::NewGuid().ToString('N')
$clientLock = $null
$commandEvent = $null
$completionEvent = $null
$lockOwned = $false

if ($Action -in @('Compile', 'Reload', 'Watch') -and $null -eq ('MgsvProbe.Bytecode' -as [type])) {
    Add-Type -TypeDefinition @'
namespace MgsvProbe {
    public static class Bytecode {
        public static uint Crc32(byte[] bytes) {
            uint crc = 0xffffffffu;
            foreach (byte value in bytes) {
                crc ^= value;
                for (int bit = 0; bit < 8; ++bit)
                    crc = (crc >> 1) ^ ((crc & 1u) != 0u ? 0xedb88320u : 0u);
            }
            return ~crc;
        }
    }
}
'@
}

function Invoke-Compiler([string[]]$CompilerArguments, [string]$LogPath, [string]$CompilerName = 'fxc.exe') {
    $quoted = foreach ($argument in $CompilerArguments) {
        '"' + ($argument -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
    }
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $repoRoot "bin/$CompilerName"
    $start.Arguments = $quoted -join ' '
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $compiler = New-Object Diagnostics.Process
    $compiler.StartInfo = $start
    try {
        [void]$compiler.Start()
        $stdout = $compiler.StandardOutput.ReadToEndAsync()
        $stderr = $compiler.StandardError.ReadToEndAsync()
        if (!$compiler.WaitForExit(60000)) {
            $compiler.Kill()
            throw 'The shader compiler timed out.'
        }
        [IO.File]::AppendAllText($LogPath, $stdout.Result + $stderr.Result)
        if ($compiler.ExitCode -ne 0) { throw "Shader compilation failed. See $LogPath" }
    } finally {
        $compiler.Dispose()
    }
}

function Send-Control([hashtable]$Command) {
    $Command.request = [Guid]::NewGuid().ToString('N')
    $temporary = Join-Path $controlDirectory 'request.tmp'
    [IO.File]::WriteAllText($temporary, ($Command | ConvertTo-Json -Depth 10))
    Move-Item -LiteralPath $temporary -Destination (Join-Path $controlDirectory 'request.json') -Force
    [void]$completionEvent.Reset()
    [void]$commandEvent.Set()
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $replyPath = Join-Path $controlDirectory ('replies/' + $Command.request + '.json')
    do {
        if (Test-Path -LiteralPath $replyPath) {
            $reply = Get-Content -Raw -LiteralPath $replyPath | ConvertFrom-Json
            if ($reply.request -ne $Command.request) { throw 'The probe replied to a different request.' }
            if (!$reply.ok) { throw $reply.message }
            return $reply
        }
        [void]$completionEvent.WaitOne(250)
        [void]$completionEvent.Reset()
        if (!(Get-Process -Id $ProcessId -ErrorAction SilentlyContinue)) { throw 'The target process exited.' }
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'The probe did not complete the request. The game must be presenting frames; check its log for capture or shader-generation errors.'
}

function Get-SettingsBytes {
    $declaration = [regex]::Match([IO.File]::ReadAllText((Join-Path $mgsvRoot 'shared.h')), '(?s)struct ShaderInjectData\s*\{(.*?)\};')
    if (!$declaration.Success) { throw 'Cannot find the shared settings declaration.' }
    $count = [regex]::Matches($declaration.Groups[1].Value, '(?m)^\s*float\s+\w+\s*;').Count
    if ($RunningSettingsBytes -gt 0) { return $RunningSettingsBytes }
    return 4 * $count
}

function Parse-SettingPairs([string[]]$Items) {
    $map = [ordered]@{}
    foreach ($item in $Items) {
        $pair = $item -split '=', 2
        if ($pair.Count -ne 2) { throw "Invalid setting '$item'; expected Key=Value." }
        $map[$pair[0].Trim()] = [float]::Parse($pair[1].Trim(), [Globalization.CultureInfo]::InvariantCulture)
    }
    return $map
}

function Invoke-SingleFileReload([string]$FilePath, [object]$CurrentStatus, [string]$OutDir) {
    $resolved = (Resolve-Path -LiteralPath $FilePath).Path
    $leaf = [IO.Path]::GetFileName($resolved)
    $dir = [IO.Path]::GetDirectoryName($resolved)
    [void](New-Item -ItemType Directory -Force -Path $OutDir)
    $settingsBytes = Get-SettingsBytes

    if ($leaf -match '_?(0x[0-9A-Fa-f]{8})\.ps_5_0\.hlsl$') {
        $hashHex = '0x' + $Matches[1].Substring(2).ToUpperInvariant()
        $gen = [uint32]([uint64]$CurrentStatus.pixel_revision + 1)
        $preprocessed = Join-Path $OutDir "$hashHex.preprocessed.hlsl"
        $object = Join-Path $OutDir "$hashHex.cso"
        $log = Join-Path $OutDir "$hashHex.log"
        Invoke-Compiler @('/nologo', '/I', $dir, '/I', $mgsvRoot, '/P', $preprocessed, $resolved) $log
        Invoke-Compiler @('/nologo', '/T', 'ps_5_0', '/E', 'main', '/Ges', '/O3', '/Fo', $object, $preprocessed) $log
        $bytes = [IO.File]::ReadAllBytes($object)
        $record = [ordered]@{
            file = "$hashHex.cso"
            bytes = $bytes.Length
            crc32 = [MgsvProbe.Bytecode]::Crc32($bytes)
            sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $object).Hash
            source = $resolved
            hash = [Convert]::ToUInt32($hashHex.Substring(2), 16)
        }
        $bundle = Join-Path $OutDir 'bundle.json'
        [IO.File]::WriteAllText($bundle, ([ordered]@{ generation = $gen; settings_bytes = $settingsBytes; shaders = @($record) } | ConvertTo-Json -Depth 10))
        return Send-Control @{ action = 'reload-pixels'; expected_revision = $CurrentStatus.pixel_revision; bundle = $bundle }
    }

    if ($leaf -match '^(.+)\.(cs_5_0|cs_6_8)\.hlsl$') {
        $stem = $Matches[1]
        $target = $Matches[2]
        if ($stem -in @('record_reflection_scene', 'reflection_mips', 'sssr_trace', 'sssr_resolve')) {
            if (!$CurrentStatus.dx12_reflections.available) { throw 'Restart with the updated addon and probe to enable DX12 reflection reload.' }
            if ($CurrentStatus.dx12_reflections.pending) { throw 'A reflection shader set is still pending.' }
            $reflRoot = Join-Path $mgsvRoot 'lighting/reflections'
            $gen = [uint32]([uint64]$CurrentStatus.dx12_reflections.revision + 1)
            $records = @()
            foreach ($pass in @('record_reflection_scene', 'reflection_mips', 'sssr_trace', 'sssr_resolve')) {
                $passTarget = if ($pass -eq 'record_reflection_scene') { 'cs_5_0' } else { 'cs_6_8' }
                $srcFile = Join-Path $dir "$pass.$passTarget.hlsl"
                if (!(Test-Path -LiteralPath $srcFile)) { $srcFile = Join-Path $reflRoot "$pass.$passTarget.hlsl" }
                $preprocessed = Join-Path $OutDir "$pass.preprocessed.hlsl"
                $object = Join-Path $OutDir "$pass.cso"
                $log = Join-Path $OutDir "$pass.log"
                if ($passTarget -eq 'cs_6_8') {
                    Invoke-Compiler @('-T', $passTarget, '-I', $dir, '-I', $reflRoot, '-P', $preprocessed, $srcFile) $log 'dxc.exe'
                    Invoke-Compiler @('-T', $passTarget, '-E', 'main', '-Ges', '-O3', '-Fo', $object, $preprocessed) $log 'dxc.exe'
                } else {
                    Invoke-Compiler @('/nologo', '/I', $dir, '/I', $reflRoot, '/P', $preprocessed, $srcFile) $log
                    Invoke-Compiler @('/nologo', '/T', $passTarget, '/E', 'main', '/Ges', '-O3', '/Fo', $object, $preprocessed) $log
                }
                $bytes = [IO.File]::ReadAllBytes($object)
                $records += [ordered]@{ file = "$pass.cso"; bytes = $bytes.Length; crc32 = [MgsvProbe.Bytecode]::Crc32($bytes); sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $object).Hash; source = $srcFile }
            }
            $bundle = Join-Path $OutDir 'bundle.json'
            [IO.File]::WriteAllText($bundle, ([ordered]@{ generation = $gen; settings_bytes = $settingsBytes; shaders = $records } | ConvertTo-Json -Depth 10))
            return Send-Control @{ action = 'reload-dx12-reflections'; expected_revision = $CurrentStatus.dx12_reflections.revision; bundle = $bundle }
        }
        if ($stem -in @('bend_setup', 'bend_clear', 'bend_trace')) {
            $bendRoot = Join-Path $mgsvRoot 'lighting/shadows/contact'
            $gen = [uint32]([uint64]$CurrentStatus.bend_revision + 1)
            $records = @()
            foreach ($pass in @('bend_setup', 'bend_clear', 'bend_trace')) {
                $srcFile = Join-Path $dir "$pass.cs_5_0.hlsl"
                if (!(Test-Path -LiteralPath $srcFile)) { $srcFile = Join-Path $bendRoot "$pass.cs_5_0.hlsl" }
                $snapshot = Join-Path $OutDir "$pass.source.hlsl"
                Copy-Item -LiteralPath $srcFile -Destination $snapshot
                if ($pass -eq 'bend_setup') {
                    $text = [IO.File]::ReadAllText($snapshot)
                    $entry = [regex]'void\s+main\s*\([^)]*\)\s*\{'
                    if ($entry.Matches($text).Count -ne 1) { throw 'Bend setup entry point changed.' }
                    $text = $entry.Replace($text, '$0' + "`n bend_dispatch.Store(332u, ${gen}u);`n bend_dispatch.Store(72u, asuint(CUSTOM_CONTACT_SHADOW_LENGTH));")
                    $mainBody = $text.Substring($entry.Match($text).Index)
                    $sourceValue = [regex]::Match($mainBody, 'float4\s+(sampled_position|position)\b').Groups[1].Value
                    if ($sourceValue) {
                        $lastBrace = $text.LastIndexOf('}')
                        $text = $text.Insert($lastBrace, "bend_dispatch.Store4(316u, asuint(float4(${sourceValue}.xyz, CUSTOM_SHADOW_NOISE_FRAME)));`n")
                    }
                    [IO.File]::WriteAllText($snapshot, $text)
                }
                $preprocessed = Join-Path $OutDir "$pass.preprocessed.hlsl"
                $object = Join-Path $OutDir "$pass.cso"
                $log = Join-Path $OutDir "$pass.log"
                Invoke-Compiler @('/nologo', '/I', $dir, '/I', $bendRoot, '/P', $preprocessed, $snapshot) $log
                Invoke-Compiler @('/nologo', '/T', 'cs_5_0', '/E', 'main', '/Ges', '/O3', '/Fo', $object, $preprocessed) $log
                $bytes = [IO.File]::ReadAllBytes($object)
                $records += [ordered]@{ file = "$pass.cso"; bytes = $bytes.Length; crc32 = [MgsvProbe.Bytecode]::Crc32($bytes); sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $object).Hash; source = $srcFile }
            }
            $bundle = Join-Path $OutDir 'bundle.json'
            [IO.File]::WriteAllText($bundle, ([ordered]@{ generation = $gen; settings_bytes = $settingsBytes; shaders = $records } | ConvertTo-Json -Depth 10))
            return Send-Control @{ action = 'reload-bend'; expected_revision = $CurrentStatus.bend_revision; bundle = $bundle }
        }
        if ($stem -eq 'prepare_reconstruction') {
            $gen = [uint32]([uint64]$CurrentStatus.reconstruction.revision + 1)
            $preprocessed = Join-Path $OutDir "$stem.preprocessed.hlsl"
            $object = Join-Path $OutDir "$stem.cso"
            $log = Join-Path $OutDir "$stem.log"
            Invoke-Compiler @('/nologo', '/I', $dir, '/I', $mgsvRoot, '/P', $preprocessed, $resolved) $log
            Invoke-Compiler @('/nologo', '/T', 'cs_5_0', '/E', 'main', '/Ges', '/O3', '/Fo', $object, $preprocessed) $log
            $bytes = [IO.File]::ReadAllBytes($object)
            $record = [ordered]@{ file = "$stem.cso"; bytes = $bytes.Length; crc32 = [MgsvProbe.Bytecode]::Crc32($bytes); sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $object).Hash; source = $resolved }
            $bundle = Join-Path $OutDir 'bundle.json'
            [IO.File]::WriteAllText($bundle, ([ordered]@{ generation = $gen; settings_bytes = $settingsBytes; shaders = @($record) } | ConvertTo-Json -Depth 10))
            return Send-Control @{ action = 'reload-reconstruction'; expected_revision = $CurrentStatus.reconstruction.revision; bundle = $bundle }
        }
        $preprocessed = Join-Path $OutDir "$stem.preprocessed.hlsl"
        $object = Join-Path $OutDir "$stem.cso"
        $log = Join-Path $OutDir "$stem.log"
        if ($target -eq 'cs_6_8') {
            Invoke-Compiler @('-T', $target, '-I', $dir, '-I', $mgsvRoot, '-P', $preprocessed, $resolved) $log 'dxc.exe'
            Invoke-Compiler @('-T', $target, '-E', 'main', '-Ges', '-O3', '-Fo', $object, $preprocessed) $log 'dxc.exe'
        } else {
            Invoke-Compiler @('/nologo', '/I', $dir, '/I', $mgsvRoot, '/P', $preprocessed, $resolved) $log
            Invoke-Compiler @('/nologo', '/T', $target, '/E', 'main', '/Ges', '/O3', '/Fo', $object, $preprocessed) $log
        }
        return Send-Control @{ action = 'live-shaders'; files = @(@{ name = $stem; path = $object }) }
    }

    throw "Unsupported single-file shader '$leaf'. Expected *_0xXXXXXXXX.ps_5_0.hlsl, *.cs_5_0.hlsl, or *.cs_6_8.hlsl."
}

function Capture-SingleScreenshot([string]$OutPath, [bool]$UsePreTonemap, [bool]$RetainRaw, [bool]$WriteNpy, [bool]$CaptureLayers = $false) {
    $target = (Send-Control @{ action = 'status' }).screenshot.taken + 1
    [void](Send-Control @{ action = 'screenshot'; path = $OutPath; pre_tonemap = $UsePreTonemap; layers = $CaptureLayers })
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    do {
        Start-Sleep -Milliseconds 100
        $polled = Send-Control @{ action = 'status' }
    } while ($polled.screenshot.taken -lt $target -and [DateTime]::UtcNow -lt $deadline)
    if ($polled.screenshot.taken -lt $target) { throw 'The game did not present a frame in time.' }
    if ($polled.screenshot.error) { throw $polled.screenshot.error }
    if ($CaptureLayers) { return 'layers saved' }
    $pyArgs = @('-I', (Join-Path $PSScriptRoot 'screenshot.py'), $OutPath)
    if ($UsePreTonemap -or $WriteNpy) { $pyArgs += '--npy' }
    if ($RetainRaw) { $pyArgs += '--keep-raw' }
    $converted = & python @pyArgs 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "Converting the screenshot failed: $converted" }
    if (!$RetainRaw) {
        Remove-Item -LiteralPath "$OutPath.bin", "$OutPath.json" -ErrorAction SilentlyContinue
    }
    return $converted.Trim()
}

try {
    if ($Action -ne 'Compile') {
        if (!$ProcessId) {
            $games = @(Get-Process mgsvtpp -ErrorAction SilentlyContinue)
            if ($games.Count -ne 1) { throw 'Specify -ProcessId when exactly one MGSV process is not available.' }
            $ProcessId = $games[0].Id
        }
        $eventPrefix = "Local\RenoDX.MGSV.LightingProbe.$ProcessId"
        $clientLock = New-Object Threading.Mutex($false, "$eventPrefix.Client")
        try { $lockOwned = $clientLock.WaitOne($TimeoutSeconds * 1000) }
        catch [Threading.AbandonedMutexException] { $lockOwned = $true }
        if (!$lockOwned) { throw 'Another probe controller is still running.' }
        $commandEvent = [Threading.EventWaitHandle]::OpenExisting("$eventPrefix.Control")
        $completionEvent = [Threading.EventWaitHandle]::OpenExisting("$eventPrefix.Control.Complete")
        $controlDirectory = Join-Path $repoRoot "build/analysis/mgsv/mgsv-probe-control/$ProcessId"
        $status = Send-Control @{ action = 'status' }
        if ($Action -eq 'Reload' -and $File.Count -eq 0) {
            $Generation = [uint32]([uint64]$status.revision + 1)
            if ($Feature -eq 'Reflections') {
                if (!$status.dx12_reflections.available) { throw 'Restart with the updated addon and probe to enable DX12 reflection reload.' }
                if ($status.dx12_reflections.pending) { throw 'A reflection shader set is still pending.' }
                $Generation = [uint32]([uint64]$status.dx12_reflections.revision + 1)
            }
            if ($Feature -eq 'Bend') { $Generation = [uint32]([uint64]$status.bend_revision + 1) }
            if ($Feature -eq 'Reconstruction') {
                if (!$status.reconstruction.available) { throw 'Restart with the matching addon and probe to enable reconstruction reload.' }
                if ($status.reconstruction.pending) { throw 'A reconstruction update is still pending.' }
                $Generation = [uint32]([uint64]$status.reconstruction.revision + 1)
            }
            if ($Feature -in $pixelFeatures) { $Generation = [uint32]([uint64]$status.pixel_revision + 1) }
        }
    }

    if ($Action -eq 'Reload' -and $File.Count -gt 0) {
        $results = @()
        foreach ($item in $File) {
            $subOut = Join-Path $repoRoot "build/analysis/mgsv/mgsv-probe-control/$ProcessId/compiled/$([Guid]::NewGuid().ToString('N'))"
            $status = Invoke-SingleFileReload $item $status $subOut
            $results += $item
        }
    } elseif ($Action -eq 'Watch') {
        $rootToWatch = if ($WatchPath) { (Resolve-Path -LiteralPath $WatchPath).Path } else { $mgsvRoot }
        $watcher = New-Object IO.FileSystemWatcher $rootToWatch
        $watcher.IncludeSubdirectories = $true
        $watcher.Filter = '*.hlsl*'
        $watcher.NotifyFilter = [IO.NotifyFilters]::LastWrite -bor [IO.NotifyFilters]::FileName
        $watcher.EnableRaisingEvents = $true
        Write-Host "Watching $rootToWatch for .hlsl/.hlsli changes (Ctrl+C to stop)..."
        $lastRun = @{}
        try {
            while ($true) {
                $changed = $watcher.WaitForChanged([IO.WatcherChangeTypes]::Changed -bor [IO.WatcherChangeTypes]::Renamed, 500)
                if ($changed.TimedOut) { continue }
                $ext = [IO.Path]::GetExtension($changed.Name).ToLowerInvariant()
                if ($ext -notin @('.hlsl', '.hlsli')) { continue }
                $full = Join-Path $rootToWatch $changed.Name
                if (!(Test-Path -LiteralPath $full)) { continue }
                $now = [DateTime]::UtcNow
                if ($lastRun.ContainsKey($full) -and ($now - $lastRun[$full]).TotalMilliseconds -lt 250) { continue }
                $lastRun[$full] = $now
                Start-Sleep -Milliseconds 100
                $targets = @()
                if ($ext -eq '.hlsl') {
                    $targets = @($full)
                } else {
                    $incName = [IO.Path]::GetFileName($full)
                    $targets = @(Get-ChildItem -LiteralPath $mgsvRoot -Recurse -Filter '*.hlsl' | Where-Object {
                        [IO.File]::ReadAllText($_.FullName).Contains($incName)
                    } | ForEach-Object { $_.FullName })
                }
                foreach ($target in $targets) {
                    $sw = [Diagnostics.Stopwatch]::StartNew()
                    try {
                        $status = Send-Control @{ action = 'status' }
                        $subOut = Join-Path $repoRoot "build/analysis/mgsv/mgsv-probe-control/$ProcessId/watch/$([Guid]::NewGuid().ToString('N'))"
                        [void](Invoke-SingleFileReload $target $status $subOut)
                        $sw.Stop()
                        Write-Host ("[{0:HH:mm:ss}] OK   {1} ({2} ms)" -f [DateTime]::Now, $target, $sw.ElapsedMilliseconds)
                    } catch {
                        $sw.Stop()
                        Write-Warning ("[{0:HH:mm:ss}] FAIL {1}: {2}" -f [DateTime]::Now, $target, $_.Exception.Message)
                    }
                }
            }
        } finally {
            $watcher.Dispose()
        }
        return
    } elseif ($Action -in @('Compile', 'Reload')) {
        $SourceDirectory = (Resolve-Path -LiteralPath $SourceDirectory).Path
        if (!$Generation) { throw 'A live shader generation must be nonzero.' }
        if (!$OutputDirectory) {
            $owner = if ($Action -eq 'Compile') { 'offline' } else { "$ProcessId" }
            $OutputDirectory = Join-Path $repoRoot "build/analysis/mgsv/mgsv-probe-control/$owner/compiled/$requestId"
        }
        $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
        [void](New-Item -ItemType Directory -Path $OutputDirectory)
        $settingsBytes = Get-SettingsBytes
        $records = @()
        $passes = @('record_reflection_scene', 'reflection_mips', 'sssr_trace', 'sssr_resolve')
        if ($Feature -eq 'Reconstruction') { $passes = @('prepare_reconstruction') }
        if ($Feature -eq 'Bend') { $passes = @('bend_setup', 'bend_clear', 'bend_trace') }
        if ($Feature -eq 'ShadowPixels') {
            $passes = @(Get-ChildItem -LiteralPath $shaderRoot -Filter '*_0x*.ps_5_0.hlsl' | Where-Object { [IO.File]::ReadAllText($_.FullName).Contains('ReadBendShadow') } | ForEach-Object { [regex]::Match($_.Name, '0x[0-9A-F]{8}').Value })
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) { if ($hash -notin $passes) { throw "Unknown direct-light shader: $hash" } }
                $passes = $selected
            }
        }
        if ($Feature -eq 'ReflectionPixels') {
            $passes = @('0xDC3A84C3', '0x93B69040')
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) { if ($hash -notin $passes) { throw "Unknown reflection compositor: $hash" } }
                $passes = $selected
            }
        }
        if ($Feature -eq 'MaterialPixels') {
            $registry = [IO.File]::ReadAllText((Join-Path $shaderRoot 'materials/native/material_shaders.h'))
            $pixelRegistry = [regex]::Match($registry, '(?s)\bMATERIAL_SHADERS\s*=\s*std::to_array<MaterialShader>\(\{(?<entries>.*?)\}\);')
            if (!$pixelRegistry.Success) { throw 'The material pixel producer table was not found.' }
            $passes = @([regex]::Matches($pixelRegistry.Groups['entries'].Value, '\.hash\s*=\s*(0x[0-9A-F]{8})') | ForEach-Object { $_.Groups[1].Value })
            if ($passes.Count -eq 0 -or @($passes | Sort-Object -Unique).Count -ne $passes.Count) { throw 'The material producer registry is empty or contains duplicates.' }
            $passes += @('0x2C230875', '0xC3538951', '0x4FBDBB39', '0x410AE8C5', '0xC973024D', '0xBDE1F4CD', '0x6E29F0AB', '0x2EA8F13F', '0x59B44963', '0x844CE327')
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) { if ($hash -notin $passes) { throw "Unknown registered material or lighting shader: $hash" } }
                $passes = $selected
            }
        }
        if ($Feature -eq 'Pixels') {
            if (!$PixelShader) { throw 'Pixels requires -PixelShader.' }
            $passes = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
        }
        foreach ($pass in $passes) {
            $filename = "$pass.cs_5_0.hlsl"
            $target = 'cs_5_0'
            if ($Feature -eq 'Reflections' -and $pass -ne 'record_reflection_scene') { $target = 'cs_6_8'; $filename = "$pass.$target.hlsl" }
            if ($Feature -in $pixelFeatures) { $filename = "$pass.ps_5_0.hlsl"; $target = 'ps_5_0' }
            $source = Join-Path $SourceDirectory $filename
            $includeRoot = $shaderRoot
            if (!(Test-Path -LiteralPath $source)) { $source = Join-Path $shaderRoot $filename }
            if ($Feature -eq 'ShadowPixels' -and !(Test-Path -LiteralPath $source)) {
                $source = (Get-ChildItem -LiteralPath $shaderRoot -Filter "*_${pass}.ps_5_0.hlsl" | Select-Object -First 1).FullName
            }
            if ($Feature -eq 'ShadowPixels' -and $pass -eq '0x5AFD2E17') {
                $source = Join-Path $SourceDirectory 'sun_environment_capture.ps_5_0.hlsl'
                if (!(Test-Path -LiteralPath $source)) { $source = Join-Path $shaderRoot 'sun_environment_capture.ps_5_0.hlsl' }
            }
            if ($Feature -in @('ReflectionPixels', 'MaterialPixels', 'Pixels')) {
                $matches = @(Get-ChildItem -LiteralPath $shaderRoot -Recurse -Filter "*_${pass}.ps_5_0.hlsl")
                if ($matches.Count -ne 1) { throw "Expected one source shader for $pass." }
                $includeRoot = $matches[0].DirectoryName
                if (!(Test-Path -LiteralPath $source)) {
                    $source = Join-Path $SourceDirectory $matches[0].Name
                    if (!(Test-Path -LiteralPath $source)) { $source = $matches[0].FullName }
                }
            }
            $preprocessed = Join-Path $OutputDirectory "$pass.preprocessed.hlsl"
            $log = Join-Path $OutputDirectory "$pass.log"
            $snapshot = Join-Path $OutputDirectory "$pass.source.hlsl"
            Copy-Item -LiteralPath $source -Destination $snapshot
            if ($pass -eq 'bend_setup') {
                $text = [IO.File]::ReadAllText($snapshot)
                $entry = [regex]'void\s+main\s*\([^)]*\)\s*\{'
                if ($entry.Matches($text).Count -ne 1) { throw 'Bend setup entry point changed.' }
                $text = $entry.Replace($text, '$0' + "`n bend_dispatch.Store(332u, ${Generation}u);`n bend_dispatch.Store(72u, asuint(CUSTOM_CONTACT_SHADOW_LENGTH));")
                $mainBody = $text.Substring($entry.Match($text).Index)
                $sourceValue = [regex]::Match($mainBody, 'float4\s+(sampled_position|position)\b').Groups[1].Value
                if ($sourceValue) {
                    $lastBrace = $text.LastIndexOf('}')
                    $text = $text.Insert($lastBrace, "bend_dispatch.Store4(316u, asuint(float4(${sourceValue}.xyz, CUSTOM_SHADOW_NOISE_FRAME)));`n")
                }
                [IO.File]::WriteAllText($snapshot, $text)
            }
            if ($target -eq 'cs_6_8') {
                Invoke-Compiler @('-T', $target, '-I', $SourceDirectory, '-I', $shaderRoot, '-P', $preprocessed, $snapshot) $log 'dxc.exe'
            } else {
                Invoke-Compiler @('/nologo', '/I', $SourceDirectory, '/I', $includeRoot, '/P', $preprocessed, $snapshot) $log
            }
            $object = Join-Path $OutputDirectory "$pass.cso"
            if ($target -eq 'cs_6_8') {
                Invoke-Compiler @('-T', $target, '-E', 'main', '-Ges', '-O3', '-Fo', $object, $preprocessed) $log 'dxc.exe'
            } else {
                Invoke-Compiler @('/nologo', '/T', $target, '/E', 'main', '/Ges', '/O3', '/Fo', $object, $preprocessed) $log
            }
            $bytes = [IO.File]::ReadAllBytes($object)
            $records += [ordered]@{ file = "$pass.cso"; bytes = $bytes.Length; crc32 = [MgsvProbe.Bytecode]::Crc32($bytes); sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $object).Hash; source = $source }
            if ($Feature -in $pixelFeatures) { $records[-1].hash = [Convert]::ToUInt32($pass.Substring(2), 16) }
        }
        $bundle = Join-Path $OutputDirectory 'bundle.json'
        [IO.File]::WriteAllText($bundle, ([ordered]@{ generation = $Generation; settings_bytes = $settingsBytes; shaders = $records } | ConvertTo-Json -Depth 10))
        if ($Action -eq 'Compile') {
            [ordered]@{ ok = $true; bundle = $bundle; generation = $Generation } | ConvertTo-Json -Depth 10
            return
        }
        if ($Feature -eq 'Reconstruction') {
            $status = Send-Control @{ action = 'reload-reconstruction'; expected_revision = $status.reconstruction.revision; bundle = $bundle }
        } elseif ($Feature -eq 'Bend') {
            $status = Send-Control @{ action = 'reload-bend'; expected_revision = $status.bend_revision; bundle = $bundle }
        } elseif ($Feature -in $pixelFeatures) {
            $status = Send-Control @{ action = 'reload-pixels'; expected_revision = $status.pixel_revision; bundle = $bundle }
        } else {
            $status = Send-Control @{ action = 'reload-dx12-reflections'; expected_revision = $status.dx12_reflections.revision; bundle = $bundle }
        }
    } elseif ($Action -eq 'EngineState') {
        $reply = Send-Control @{ action = 'engine-state' }
        $status = $reply.message | ConvertFrom-Json
    } elseif ($Action -eq 'Dred') {
        $status = (Send-Control @{ action = 'dred' }).dred
    } elseif ($Action -eq 'D3D12Capture') {
        $directory = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $repoRoot ("build/analysis/mgsv/mgsv-d3d12-capture/capture_{0}_{1}" -f $ProcessId, [DateTime]::UtcNow.ToString('yyyyMMdd_HHmmss')) }
        $filter = ($Shader -join ',')
        [void](Send-Control @{ action = 'd3d12-capture'; filter = $filter; directory = $directory })
        $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 150
            $polled = Send-Control @{ action = 'status' }
        } while ($polled.d3d12_capture.active -and [DateTime]::UtcNow -lt $deadline)
        $manifest = Join-Path $directory 'manifest.json'
        $preview = ''
        if (Test-Path -LiteralPath $manifest) {
            $preview = (& python -I (Join-Path $PSScriptRoot 'screenshot.py') --d3d12-manifest $manifest 2>&1 | Out-String).Trim()
        }
        $status = [ordered]@{ ok = !$polled.d3d12_capture.active; directory = $directory; captured = $polled.d3d12_capture.captured; error = $polled.d3d12_capture.error; preview = $preview }
    } elseif ($Action -eq 'ShaderHit') {
        $hashes = @()
        if ($PixelShader) { $hashes = @($PixelShader) }
        [void](Send-Control @{ action = 'shader-hit'; frames = $Frames; hashes = $hashes })
        $deadline = [DateTime]::UtcNow.AddSeconds([Math]::Max($TimeoutSeconds, [int]($Frames / 2) + 15))
        do {
            Start-Sleep -Milliseconds 200
            $polled = Send-Control @{ action = 'status' }
        } while ($polled.shader_hit.active -and [DateTime]::UtcNow -lt $deadline)
        $status = $polled.shader_hit
    } elseif ($Action -eq 'Highlight') {
        if ($Clear) {
            $status = (Send-Control @{ action = 'highlight'; clear = $true }).highlight
        } else {
            if (!$PixelShader) { throw 'Highlight requires -PixelShader or -Clear.' }
            $payload = @{ action = 'highlight'; hashes = @($PixelShader) }
            if ($Color -and $Color.Count -gt 0) { $payload.color = @($Color) }
            $status = (Send-Control $payload).highlight
        }
    } elseif ($Action -eq 'ReflectionCamera') {
        if (!$status.dx12_reflections.available -or $null -eq $status.dx12_reflections.camera_revision) { throw 'Restart with the matching addon and probe to enable reflection camera snapshots.' }
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 4 }
        if ($Frames -gt 4) { throw 'Reflection camera snapshots support at most four submissions.' }
        if ($SnapshotShader.Count -eq 0) { $SnapshotShader = @('record_reflection_scene') }
        if ($SnapshotRole.Count -eq 0) { $SnapshotRole = @('cs_b0', 'cs_b1') }
        $status = Send-Control @{ action = 'capture-reflection-camera'; frames = $Frames; pixels = $Pixels.IsPresent; budget_mib = $BudgetMiB; label = $Label; snapshot_shaders = @($SnapshotShader); snapshot_roles = @($SnapshotRole) }
    } elseif ($Action -eq 'ConfigureDenoiser') {
        if (!$status.dx12_reflections.available -or $null -eq $status.dx12_reflections.denoiser_mode) { throw 'Restart with the matching addon and probe to enable live NRD settings.' }
        $status = Send-Control @{ action = 'configure-reflection-denoiser'; mode = $DenoiserMode }
    } elseif ($Action -eq 'Ownership') {
        if (!$status.ownership.supported) { throw 'The loaded probe has no supported native ownership hooks. Restart with the updated probe and query Status for details.' }
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = if ($DrawInventory) { 1 } else { 3 } }
        if ($Frames -gt 30) { throw 'Ownership captures support at most 30 frames.' }
        if ($DrawInventory -and ($Frames -gt 2 -or $Pixels -or $Patches)) { throw 'Ownership draw inventory requires one or two frames without pixel capture.' }
        if ($Timing -and !$DrawInventory) { throw 'Ownership timing joins GPU times to the draw inventory; add -DrawInventory.' }
        $status = Send-Control @{ action = 'ownership'; frames = $Frames; label = $Label; budget_mib = $BudgetMiB; draw_inventory = $DrawInventory.IsPresent; snapshot_shaders = @($SnapshotShader); timing = $Timing.IsPresent }
    } elseif ($Action -eq 'PluginTiming') {
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 60 }
        if ($Frames -gt 600) { throw 'Plugin timing supports at most 600 frames.' }
        $status = Send-Control @{ action = 'plugin-timing'; frames = $Frames }
    } elseif ($Action -eq 'FrameTimeline') {
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 60 }
        $status = Send-Control @{ action = 'frame-timeline'; frames = $Frames }
    } elseif ($Action -eq 'SceneCensus') {
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 1 }
        $status = Send-Control @{ action = 'scene-census'; frames = $Frames; palettes = [bool]$Pixels }
    } elseif ($Action -eq 'CancelOwnership') {
        $status = Send-Control @{ action = 'cancel-ownership' }
    } elseif ($Action -in @('Stability', 'PresentWatch')) {
        if ($Action -eq 'Stability' -and $Frames -gt 600) { throw 'Stability supports at most 600 frames.' }
        if ($Action -eq 'PresentWatch' -and !$PSBoundParameters.ContainsKey('Frames')) { $Frames = 1800 }
        if ($Action -eq 'PresentWatch' -and ($Pixels -or $Patches -or $PatchRegion.Count -gt 0 -or $SnapshotShader.Count -gt 0)) { throw 'PresentWatch uses fixed small patches; do not combine it with pixel-burst selectors.' }
        if ($DrawInventory -and ($Action -ne 'Stability' -or $Frames -ne 1 -or $Pixels -or $Patches)) { throw 'Draw inventory requires Stability -Frames 1 without pixel capture.' }
        if ($Patches -and (!$Pixels -or $SnapshotShader.Count -eq 0)) { throw 'Stage patches require -Pixels and explicit -SnapshotShader selectors.' }
        if ($PSBoundParameters.ContainsKey('PatchRegion')) {
            if (!$Patches -or $PatchRegion.Count -ne 4) { throw 'PatchRegion requires -Patches and normalized left, top, right, bottom bounds.' }
            foreach ($bound in $PatchRegion) {
                if ([float]::IsNaN($bound) -or [float]::IsInfinity($bound) -or $bound -lt 0 -or $bound -gt 1) { throw 'PatchRegion bounds must be finite and between 0 and 1.' }
            }
            if ($PatchRegion[0] -ge $PatchRegion[2] -or $PatchRegion[1] -ge $PatchRegion[3]) { throw 'PatchRegion must have positive width and height.' }
        }
        if ($SnapshotShader.Count -gt 32) { throw 'Select at most 32 snapshot shaders.' }
        if ($Action -eq 'Stability' -and $Pixels -and !$PSBoundParameters.ContainsKey('Frames')) { $Frames = 4 }
        $game = Get-Process -Id $ProcessId
        $identities = @()
        foreach ($filename in @($game.Path, (Join-Path (Split-Path $game.Path) 'renodx-mgsv.addon64'), (Join-Path (Split-Path $game.Path) 'renodx-mgsv_lighting_probe.addon64'))) {
            if ($filename -and (Test-Path -LiteralPath $filename)) {
                $item = Get-Item -LiteralPath $filename
                $identities += @{ path = $item.FullName; bytes = $item.Length; sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $filename).Hash }
            }
        }
        $head = git -C $repoRoot rev-parse HEAD
        $operation = if ($Action -eq 'PresentWatch') { 'present-watch' } else { 'stability' }
        $request = @{ action = $operation; frames = $Frames; budget_mib = $BudgetMiB; label = $Label; pixels = $Pixels.IsPresent; patches = $Patches.IsPresent; draw_inventory = $DrawInventory.IsPresent; lean = $Lean.IsPresent; snapshot_shaders = @($SnapshotShader); provenance = @{ controller_utc = [DateTime]::UtcNow.ToString('o'); source_head = "$head"; files = $identities } }
        if ($PSBoundParameters.ContainsKey('PatchRegion')) { $request.patch_region = @($PatchRegion) }
        if ($SnapshotRole) { $request.snapshot_roles = @($SnapshotRole) }
        $status = Send-Control $request
    } elseif ($Action -eq 'CancelPresentWatch') {
        $status = Send-Control @{ action = 'cancel-present-watch' }
    } elseif ($Action -eq 'Mark') {
        $status = Send-Control @{ action = 'mark-stability'; label = $Label }
    } elseif ($Action -eq 'CancelStability') {
        $status = Send-Control @{ action = 'cancel-stability' }
    } elseif ($Action -eq 'Setting') {
        if ($Settings.Count -gt 0) {
            $map = Parse-SettingPairs $Settings
            $status = Send-Control @{ action = 'set-settings'; settings = $map }
        } else {
            if (!$Key) { throw 'Setting requires -Key and -Value, or -Settings.' }
            $status = Send-Control @{ action = 'set-setting'; key = $Key; value = $Value }
        }
    } elseif ($Action -eq 'LiveShaders') {
        if (!$Prebuilt) {
            $built = & cmake --build (Join-Path $repoRoot 'build') --config $BuildConfig --target mgsv-shaders 2>&1
            if ($LASTEXITCODE -ne 0) { throw ('Shader build failed: ' + (($built | Select-String 'error' | Select-Object -First 5 | ForEach-Object Line) -join ' | ')) }
        }
        $names = if ($Shader.Count -gt 0) { $Shader } else { @('gtvbgi_source', 'gtvbgi', 'gtvbgi_temporal', 'gtvbgi_nrd_output', 'gtvbgi_add', 'fog_volume', 'fog_visibility', 'fog_terrain_heights', 'fog_light_bins', 'fog_local_lights', 'fog_spot_shadow', 'fog_near_march', 'fog_near_temporal', 'cloud_shadow', 'sky_environment', 'sky_change', 'sky_transmittance', 'sky_multiple_scattering', 'sky_view', 'terrain_sweep', 'scene_pyramid', 'bloom_downsample', 'bloom_kernel', 'bloom_fft_h', 'bloom_fft_v', 'bloom_near_upsample', 'ocean_reflection_mips', 'ocean_deck_map', 'panorama', 'panorama_shadow', 'river_depth_mips') }
        $status = Send-Control @{ action = 'live-shaders'; shaders = $names }
    } elseif ($Action -eq 'Lua') {
        if (!$Code) { throw 'Lua requires -Code.' }
        $queued = Send-Control @{ action = 'lua'; code = $Code }
        $target = $queued.lua.queued
        $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 100
            $polled = Send-Control @{ action = 'status' }
        } while ($polled.lua.completed -lt $target -and [DateTime]::UtcNow -lt $deadline)
        if ($polled.lua.completed -lt $target) { throw 'The game did not run the Lua chunk in time; is a mission or the ACC loaded?' }
        $status = [ordered]@{ ok = $polled.lua.ok; result = $polled.lua.result }
    } elseif ($Action -eq 'Gamepad') {
        if (!$Code) { throw 'Gamepad requires -Code.' }
        $steps = @($Code | ConvertFrom-Json | ForEach-Object { $_ })
        $status = Send-Control @{ action = 'gamepad'; steps = $steps }
    } elseif ($Action -eq 'Screenshot') {
        $directory = if ($OutputDirectory) { $OutputDirectory } else { Join-Path $repoRoot 'build/analysis/mgsv/mgsv-screenshots' }
        $path = Join-Path ([IO.Path]::GetFullPath($directory)) $Label
        $msg = Capture-SingleScreenshot $path $PreTonemap.IsPresent $KeepRaw.IsPresent $PreTonemap.IsPresent $Layers.IsPresent
        $status = [ordered]@{ ok = $true; png = "$path.png"; pre_tonemap = $PreTonemap.IsPresent; layers = $Layers.IsPresent; message = $msg }
    } elseif ($Action -eq 'Compare') {
        if ($Presets.Count -lt 2) { throw "Compare requires at least two -Presets entries: 'Name=K1=V1,K2=V2'." }
        $directory = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $repoRoot ("build/analysis/mgsv/mgsv-compare/{0}_{1}" -f $Label, [DateTime]::UtcNow.ToString('yyyyMMdd_HHmmss')) }
        [void](New-Item -ItemType Directory -Force -Path $directory)
        $origSettings = @{}
        $parsedPresets = @()
        foreach ($spec in $Presets) {
            $eqIdx = $spec.IndexOf('=')
            if ($eqIdx -lt 1) { throw "Invalid preset '$spec'; expected Name=K1=V1,K2=V2." }
            $name = $spec.Substring(0, $eqIdx).Trim()
            $pairsText = $spec.Substring($eqIdx + 1).Trim()
            $map = if ($pairsText) { Parse-SettingPairs ($pairsText -split ',') } else { [ordered]@{} }
            foreach ($k in $map.Keys) {
                if (!$origSettings.ContainsKey($k)) { $origSettings[$k] = [float]$status.lighting.settings.$k }
            }
            $parsedPresets += [ordered]@{ name = $name; settings = $map }
        }
        $captured = @()
        try {
            if ($FreezeClock) {
                [void](Send-Control @{ action = 'lua'; code = 'TppClock.Stop()' })
            }
            foreach ($preset in $parsedPresets) {
                if ($preset.settings.Count -gt 0) {
                    [void](Send-Control @{ action = 'set-settings'; settings = $preset.settings })
                }
                if ($WarmupSeconds -gt 0) { Start-Sleep -Seconds $WarmupSeconds }
                $shotPath = Join-Path $directory $preset.name
                [void](Capture-SingleScreenshot $shotPath $PreTonemap.IsPresent $KeepRaw.IsPresent $true)
                $es = (Send-Control @{ action = 'engine-state' }).message | ConvertFrom-Json
                [IO.File]::WriteAllText("$shotPath.state.json", ($es | ConvertTo-Json -Depth 10))
                $captured += "$($preset.name)=$shotPath"
            }
        } finally {
            if ($origSettings.Count -gt 0) {
                [void](Send-Control @{ action = 'set-settings'; settings = $origSettings })
            }
        }
        $compareOut = (& python -I (Join-Path $PSScriptRoot 'compare_captures.py') --out $directory @captured 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "compare_captures.py failed: $compareOut" }
        $status = [ordered]@{ ok = $true; directory = $directory; summary = $compareOut; comparison = (Join-Path $directory 'comparison.json') }
    } elseif ($Action -eq 'D3D12Timing') {
        [void](Send-Control @{ action = 'd3d12-timing'; frames = $Frames })
        if ($NoWait) {
            $status = (Send-Control @{ action = 'status' }).lighting.d3d12_timing
        } else {
            $deadline = [DateTime]::UtcNow.AddSeconds([Math]::Max($TimeoutSeconds, [int]($Frames / 2) + 15))
            do {
                Start-Sleep -Milliseconds 250
                $d12 = (Send-Control @{ action = 'status' }).lighting.d3d12_timing
                $reconDone = ($d12.reconstruction.remaining -eq 0 -or ($d12.reconstruction.submissions -eq 0 -and $d12.diffuse.submissions -gt 0 -and $d12.diffuse.remaining -eq 0))
                $diffuseDone = ($d12.diffuse.remaining -eq 0 -or ($d12.diffuse.submissions -eq 0 -and $d12.reconstruction.submissions -gt 0 -and $d12.reconstruction.remaining -eq 0))
                if ($reconDone -and $diffuseDone) { break }
            } while ([DateTime]::UtcNow -lt $deadline)
            $status = $d12
        }
    } elseif ($Action -eq 'CpuTiming') {
        [void](Send-Control @{ action = 'cpu-timing'; frames = $Frames })
        if ($NoWait) {
            $status = (Send-Control @{ action = 'status' }).lighting.cpu_timing
        } else {
            $deadline = [DateTime]::UtcNow.AddSeconds([Math]::Max($TimeoutSeconds, [int]($Frames / 2) + 15))
            do {
                Start-Sleep -Milliseconds 200
                $cpu = (Send-Control @{ action = 'status' }).lighting.cpu_timing
                if ($cpu.remaining -eq 0) { break }
            } while ([DateTime]::UtcNow -lt $deadline)
            $status = $cpu
        }
    } elseif ($Action -eq 'Measure') {
        if (!$status.lighting.settings.available) { throw 'The installed addon has no probe settings interface. Install the matching addon and probe.' }
        if ($Configurations.Count -eq 0) { throw "Measure requires -Configurations, for example 'EE','EV','EE' or 'Base=K1=V1','Test=K1=V2','Base'." }
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 300 }
        if ($Frames -gt 600) { throw 'Measure supports at most 600 frames per configuration.' }

        $namedDefs = @{}
        $held = [ordered]@{}
        $restoreSettings = [ordered]@{}
        foreach ($override in $Overrides) {
            $name, $text = $override -split '=', 2
            $held[$name] = [float]::Parse($text, [Globalization.CultureInfo]::InvariantCulture)
            if ($null -ne $status.lighting.settings.$name) { $restoreSettings[$name] = [float]$status.lighting.settings.$name }
        }
        $plan = @()
        $modeKeys = @('DirectLightingShadowsMode', 'IndirectLightingMode')
        foreach ($entry in $Configurations) {
            if ($entry -match '^[EV]{2}$') {
                $map = [ordered]@{}
                for ($i = 0; $i -lt $modeKeys.Count; $i++) {
                    $k = $modeKeys[$i]
                    $map[$k] = [float]($entry[$i] -eq 'E')
                    if (!$restoreSettings.Contains($k) -and $null -ne $status.lighting.settings.$k) { $restoreSettings[$k] = [float]$status.lighting.settings.$k }
                }
                $plan += [ordered]@{ name = $entry; settings = $map }
            } elseif ($entry.Contains('=')) {
                $eqIdx = $entry.IndexOf('=')
                $name = $entry.Substring(0, $eqIdx).Trim()
                $map = Parse-SettingPairs ($entry.Substring($eqIdx + 1).Trim() -split ',')
                foreach ($k in $map.Keys) {
                    if (!$restoreSettings.Contains($k) -and $null -ne $status.lighting.settings.$k) { $restoreSettings[$k] = [float]$status.lighting.settings.$k }
                }
                $namedDefs[$name] = $map
                $plan += [ordered]@{ name = $name; settings = $map }
            } elseif ($namedDefs.ContainsKey($entry)) {
                $plan += [ordered]@{ name = $entry; settings = $namedDefs[$entry] }
            } else {
                throw "Unknown configuration '$entry'. Use EE/EV/VV or define 'Name=Key=Val,...' first."
            }
        }
        $wait = {
            param([scriptblock]$Done, [int]$Seconds, [bool]$Required)
            $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
            do {
                Start-Sleep -Milliseconds 400
                $polled = Send-Control @{ action = 'status' }
                if (& $Done $polled) { return $polled }
            } while ([DateTime]::UtcNow -lt $deadline)
            if ($Required) { throw 'A measurement step did not finish in time.' }
            return $polled
        }
        $runs = @()
        $runTimeline = $IncludeTimeline.IsPresent -or $Frames -ge 60
        try {
            if ($held.Count -gt 0) { [void](Send-Control @{ action = 'set-settings'; settings = $held }) }
            foreach ($step in $plan) {
                if ($step.settings.Count -gt 0) {
                    [void](Send-Control @{ action = 'set-settings'; settings = $step.settings })
                }
                Start-Sleep -Seconds $WarmupSeconds
                $previous = (Send-Control @{ action = 'status' }).ownership.plugin_timing.path
                [void](Send-Control @{ action = 'plugin-timing'; frames = $Frames })
                $current = & $wait { param($s) !$s.ownership.plugin_timing.active -and $s.ownership.plugin_timing.path -and $s.ownership.plugin_timing.path -ne $previous } 120 $true
                $run = [ordered]@{ configuration = $step.name; settings = $current.lighting.settings; plugin_timing = $current.ownership.plugin_timing.path }
                if ($runTimeline) {
                    $prevTl = (Send-Control @{ action = 'status' }).frame_timeline.path
                    [void](Send-Control @{ action = 'frame-timeline'; frames = 60 })
                    $tlDone = & $wait { param($s) !$s.frame_timeline.active -and $s.frame_timeline.path -and $s.frame_timeline.path -ne $prevTl } 60 $false
                    $run.frame_timeline = $tlDone.frame_timeline.path
                }
                [void](Send-Control @{ action = 'cpu-timing'; frames = $Frames })
                $cpuDone = & $wait { param($s) $s.lighting.cpu_timing.remaining -eq 0 } 60 $false
                $run.cpu_timing = $cpuDone.lighting.cpu_timing
                [void](Send-Control @{ action = 'd3d12-timing'; frames = 120 })
                $current = & $wait {
                    param($s)
                    $r = $s.lighting.d3d12_timing.reconstruction
                    $d = $s.lighting.d3d12_timing.diffuse
                    $reconDone = ($r.remaining -eq 0 -or ($r.submissions -eq 0 -and $d.submissions -gt 0 -and $d.remaining -eq 0))
                    $diffuseDone = ($d.remaining -eq 0 -or ($d.submissions -eq 0 -and $r.submissions -gt 0 -and $r.remaining -eq 0))
                    $reconDone -and $diffuseDone
                } 45 $false
                Start-Sleep -Milliseconds 300
                $run.d3d12_timing = (Send-Control @{ action = 'status' }).lighting.d3d12_timing
                $run.captures = @()
                for ($taken = 0; $taken -lt $Captures; $taken++) {
                    $previous = (Send-Control @{ action = 'status' }).ownership.path
                    [void](Send-Control @{ action = 'ownership'; frames = 1; label = "$Label $($step.name) $taken"; budget_mib = $BudgetMiB; draw_inventory = $true; snapshot_shaders = @(); timing = $true })
                    $current = & $wait { param($s) !$s.ownership.active -and !$s.stability.active -and $s.ownership.path -and $s.ownership.path -ne $previous } 90 $true
                    $run.captures += $current.stability.path
                }
                $runs += $run
            }
        } finally {
            if ($restoreSettings.Count -gt 0) {
                [void](Send-Control @{ action = 'set-settings'; settings = $restoreSettings })
            }
        }
        $summaryDirectory = Join-Path $repoRoot 'build/analysis/mgsv/mgsv-lighting-measurements'
        [void](New-Item -ItemType Directory -Force -Path $summaryDirectory)
        $summaryPath = Join-Path $summaryDirectory ('measure_{0}_{1}.json' -f $ProcessId, [DateTime]::UtcNow.ToString('yyyyMMdd_HHmmss'))
        [IO.File]::WriteAllText($summaryPath, ([ordered]@{ label = $Label; process = $ProcessId; frames = $Frames; overrides = $Overrides; runs = $runs } | ConvertTo-Json -Depth 16))
        $table = (& python -I (Join-Path $PSScriptRoot 'summarize_measure.py') $summaryPath 2>&1 | Out-String).Trim()
        $status = [ordered]@{ ok = $true; message = 'Measurement complete; settings restored'; measurement = $summaryPath; configurations = @($plan | ForEach-Object { $_.name }); summary = $table }
    } elseif ($Action -eq 'Profile') {
        $status = Send-Control @{ action = 'profile-shadows' }
    } elseif ($Action -eq 'Restore') {
        $operation = switch ($Feature) { 'Bend' { 'restore-bend' } 'ShadowPixels' { 'restore-pixels' } 'ReflectionPixels' { 'restore-pixels' } 'MaterialPixels' { 'restore-pixels' } 'Pixels' { 'restore-pixels' } 'Reconstruction' { 'restore-reconstruction' } default { 'restore-dx12-reflections' } }
        $expectedRevision = switch ($Feature) { 'Bend' { $status.bend_revision } 'ShadowPixels' { $status.pixel_revision } 'ReflectionPixels' { $status.pixel_revision } 'MaterialPixels' { $status.pixel_revision } 'Pixels' { $status.pixel_revision } 'Reconstruction' { $status.reconstruction.revision } default { $status.dx12_reflections.revision } }
        $status = Send-Control @{ action = $operation; expected_revision = $expectedRevision }
    }

    if ($Action -eq 'Status' -and $status.stability -and !$status.stability.active -and $status.stability.path) {
        $savedManifest = Join-Path $status.stability.path 'manifest.json'
        if (Test-Path -LiteralPath $savedManifest) {
            $log = Join-Path (Split-Path (Get-Process -Id $ProcessId).Path) 'ReShade.log'
            $copy = Join-Path $status.stability.path 'ReShade-after.log'
            if ((Test-Path -LiteralPath $log) -and !(Test-Path -LiteralPath $copy)) { Copy-Item -LiteralPath $log -Destination $copy }
        }
    }
    if ($Action -eq 'Status' -and $status.present_watch -and !$status.present_watch.active -and $status.present_watch.path) {
        $savedManifest = Join-Path $status.present_watch.path 'manifest.json'
        $log = Join-Path (Split-Path (Get-Process -Id $ProcessId).Path) 'ReShade.log'
        $copy = Join-Path $status.present_watch.path 'ReShade-after.log'
        if ((Test-Path -LiteralPath $savedManifest) -and (Test-Path -LiteralPath $log) -and !(Test-Path -LiteralPath $copy)) { Copy-Item -LiteralPath $log -Destination $copy }
    }
    $status | ConvertTo-Json -Depth 16
    exit 0
} catch {
    [ordered]@{ ok = $false; message = $_.Exception.Message; compilation_directory = $OutputDirectory } | ConvertTo-Json -Depth 10
    exit 1
} finally {
    if ($completionEvent) { $completionEvent.Dispose() }
    if ($commandEvent) { $commandEvent.Dispose() }
    if ($lockOwned) { $clientLock.ReleaseMutex() }
    if ($clientLock) { $clientLock.Dispose() }
}
