param(
    [ValidateSet('Status', 'Compile', 'Reload', 'Restore', 'ConfigureDenoiser', 'ReflectionCamera', 'Capture', 'Profile', 'Stability', 'Mark', 'CancelStability', 'PresentWatch', 'CancelPresentWatch', 'Ownership', 'CancelOwnership', 'PluginTiming', 'Setting', 'D3D12Timing', 'Measure', 'Lua', 'Gamepad', 'LiveShaders', 'Screenshot', 'FrameTimeline', 'SceneCensus')]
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
    [uint32]$Generation = 1,
    [switch]$Capture,
    [ValidateRange(0, 600)]
    [int]$WarmupPresents = 64,
    [ValidateRange(1, 6000)]
    [int]$Frames = 120,
    [ValidateRange(16, 2048)]
    [int]$BudgetMiB = 512,
    [ValidateLength(0, 160)]
    [string]$Label = 'unlabeled',
    [switch]$Pixels,
    # Stability: leave the per-event lists out of the manifest.
    [switch]$Lean,
    [switch]$Patches,
    [float[]]$PatchRegion,
    [switch]$DrawInventory,
    [switch]$Timing,
    # LiveShaders: send the compiled files as they are, without building (the build regenerates a file swapped in by hand).
    [switch]$Prebuilt,
    [string[]]$SnapshotShader = @(),
    [string[]]$SnapshotRole = @(),
    [string]$Key,
    [string]$Code,
    [float]$Value = 0,
    [string[]]$Configurations = @(),
    [string[]]$Overrides = @(),
    [ValidateRange(0, 16)]
    [int]$Captures = 3,
    [ValidateRange(0, 60)]
    [int]$WarmupSeconds = 3,
    [ValidateRange(1, 60)]
    [int]$TimeoutSeconds = 25,
    # Reload against a running build older than the working tree: the settings size that build has.
    [int]$RunningSettingsBytes = 0
)

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$shaderRoot = Join-Path $repoRoot 'src/games/mgsv/lighting/reflections'
if ($Feature -eq 'Bend') { $shaderRoot = Join-Path $repoRoot 'src/games/mgsv/lighting/shadows/contact' }
if ($Feature -eq 'ShadowPixels') { $shaderRoot = Join-Path $repoRoot 'src/games/mgsv/lighting/native' }
if ($Feature -eq 'ReflectionPixels') { $shaderRoot = Join-Path $repoRoot 'src/games/mgsv' }
if ($Feature -in @('MaterialPixels', 'Pixels')) { $shaderRoot = Join-Path $repoRoot 'src/games/mgsv' }
$pixelFeatures = @('ShadowPixels', 'ReflectionPixels', 'MaterialPixels', 'Pixels')
if ($Feature -eq 'Reconstruction') { $shaderRoot = Join-Path $repoRoot 'src/games/mgsv/reconstruction' }
if (!$SourceDirectory) { $SourceDirectory = $shaderRoot }
$requestId = [Guid]::NewGuid().ToString('N')
$clientLock = $null
$commandEvent = $null
$completionEvent = $null
$lockOwned = $false

# CRC is an identity check between the compiler output and the bytes loaded by
# the probe. SHA256 is also saved for comparisons outside the running process.
if ($Action -in @('Compile', 'Reload') -and $null -eq ('MgsvProbe.Bytecode' -as [type])) {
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
        if ($Action -eq 'Reload') {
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
            if ($Feature -eq 'ReflectionPixels' -and !$status.reflection_pixel_reload_supported) {
                throw 'The loaded probe cannot reload reflection compositors. Install the updated probe during a later game exit.'
            }
            if ($Feature -eq 'MaterialPixels' -and !$status.material_pixel_reload_supported) {
                throw 'The loaded probe cannot reload material composition and ambient shaders. Install the updated probe during a later game exit.'
            }
        }
    }

    if ($Action -in @('Compile', 'Reload')) {
        $SourceDirectory = (Resolve-Path -LiteralPath $SourceDirectory).Path
        if (!$Generation) { throw 'A live shader generation must be nonzero.' }
        if (!$OutputDirectory) {
            $owner = if ($Action -eq 'Compile') { 'offline' } else { "$ProcessId" }
            $OutputDirectory = Join-Path $repoRoot "build/analysis/mgsv/mgsv-probe-control/$owner/compiled/$requestId"
        }
        $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
        [void](New-Item -ItemType Directory -Path $OutputDirectory)
        $declaration = [regex]::Match([IO.File]::ReadAllText((Join-Path $repoRoot 'src/games/mgsv/shared.h')), '(?s)struct ShaderInjectData\s*\{(.*?)\};')
        if (!$declaration.Success) { throw 'Cannot find the shared settings declaration.' }
        $settingsBytes = 4 * [regex]::Matches($declaration.Groups[1].Value, '(?m)^\s*float\s+\w+\s*;').Count
        if ($RunningSettingsBytes -gt 0) { $settingsBytes = $RunningSettingsBytes }
        $records = @()
        $passes = @('record_reflection_scene', 'reflection_mips', 'sssr_trace', 'sssr_resolve')
        if ($Feature -eq 'Reconstruction') { $passes = @('prepare_reconstruction') }
        if ($Feature -eq 'Bend') { $passes = @('bend_setup', 'bend_clear', 'bend_trace') }
        if ($Feature -eq 'ShadowPixels') {
            $passes = @(Get-ChildItem -LiteralPath $shaderRoot -Filter '*_0x*.ps_5_0.hlsl' | Where-Object { [IO.File]::ReadAllText($_.FullName).Contains('ReadBendShadow') } | ForEach-Object { [regex]::Match($_.Name, '0x[0-9A-F]{8}').Value })
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) {
                    if ($hash -notin $passes) { throw "Unknown direct-light shader: $hash" }
                }
                $passes = $selected
            }
        }
        if ($Feature -eq 'ReflectionPixels') {
            $passes = @('0xDC3A84C3', '0x93B69040')
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) {
                    if ($hash -notin $passes) { throw "Unknown reflection compositor: $hash" }
                }
                $passes = $selected
            }
        }
        if ($Feature -eq 'MaterialPixels') {
            # Use the same producer registry that the host and probe read. Rain
            # has a different MRT layout; SH and late composition remain separate.
            $registry = [IO.File]::ReadAllText((Join-Path $shaderRoot 'materials/native/material_shaders.h'))
            # The header also has a separate terrain vertex table. Pixel reload
            # must not interpret those entries as pixel shader identities.
            $pixelRegistry = [regex]::Match($registry, '(?s)\bMATERIAL_SHADERS\s*=\s*std::to_array<MaterialShader>\(\{(?<entries>.*?)\}\);')
            if (!$pixelRegistry.Success) { throw 'The material pixel producer table was not found.' }
            $passes = @([regex]::Matches($pixelRegistry.Groups['entries'].Value, '\.hash\s*=\s*(0x[0-9A-F]{8})') | ForEach-Object { $_.Groups[1].Value })
            if ($passes.Count -eq 0 -or @($passes | Sort-Object -Unique).Count -ne $passes.Count) { throw 'The material producer registry is empty or contains duplicates.' }
            $passes += @('0x2C230875', '0xC3538951', '0x4FBDBB39', '0x410AE8C5', '0xC973024D', '0xBDE1F4CD', '0x6E29F0AB', '0x2EA8F13F', '0x59B44963', '0x844CE327')
            if ($PixelShader) {
                $selected = @($PixelShader | ForEach-Object { '0x' + $_.Substring(2).ToUpperInvariant() })
                foreach ($hash in $selected) {
                    if ($hash -notin $passes) { throw "Unknown registered material or lighting shader: $hash" }
                }
                $passes = $selected
            }
        }
        if ($Feature -eq 'Pixels') {
            # Any pixel shader the mod embeds, by the hash of the game's shader it replaces.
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
                # This variant needs the environment-capture signature. Honor
                # the diagnostic source directory just like the other lights.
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
                # The source and phase words need the light position in main's scope;
                # a setup that computes it in a helper keeps the other diagnostics.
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
    } elseif ($Action -eq 'ReflectionCamera') {
        if (!$status.dx12_reflections.available -or $null -eq $status.dx12_reflections.camera_revision) {
            throw 'Restart with the matching addon and probe to enable reflection camera snapshots.'
        }
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 4 }
        if ($Frames -gt 4) { throw 'Reflection camera snapshots support at most four submissions.' }
        if ($SnapshotShader.Count -eq 0) { $SnapshotShader = @('record_reflection_scene') }
        if ($SnapshotRole.Count -eq 0) { $SnapshotRole = @('cs_b0', 'cs_b1') }
        $status = Send-Control @{ action = 'capture-reflection-camera'; frames = $Frames; pixels = $Pixels.IsPresent; budget_mib = $BudgetMiB; label = $Label; snapshot_shaders = @($SnapshotShader); snapshot_roles = @($SnapshotRole) }
    } elseif ($Action -eq 'ConfigureDenoiser') {
        if (!$status.dx12_reflections.available -or $null -eq $status.dx12_reflections.denoiser_mode) {
            throw 'Restart with the matching addon and probe to enable live NRD settings.'
        }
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
        # Counts the engine's scene objects in the next -Frames built frames (default 1) and describes them in the first.
        # -Pixels also keeps the bones of every model that moves.
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 1 }
        $status = Send-Control @{ action = 'scene-census'; frames = $Frames; palettes = [bool]$Pixels }
    } elseif ($Action -eq 'CancelOwnership') {
        $status = Send-Control @{ action = 'cancel-ownership' }
    } elseif ($Action -in @('Stability', 'PresentWatch')) {
        if ($Action -eq 'Stability' -and $Frames -gt 600) { throw 'Stability supports at most 600 frames.' }
        if ($Action -eq 'PresentWatch' -and !$PSBoundParameters.ContainsKey('Frames')) { $Frames = 1800 }
        if ($Action -eq 'PresentWatch' -and ($Pixels -or $Patches -or $PatchRegion.Count -gt 0 -or $SnapshotShader.Count -gt 0)) { throw 'PresentWatch uses fixed small patches; do not combine it with pixel-burst selectors.' }
        if ($DrawInventory -and ($Action -ne 'Stability' -or $Frames -ne 1 -or $Pixels -or $Patches)) { throw 'Draw inventory requires Stability -Frames 1 without pixel capture.' }
        if ($DrawInventory -and !$status.stability.forward_draws_supported) { throw 'The loaded probe does not support forward draw inventory. Restart with the updated probe first.' }
        if ($Patches -and (!$Pixels -or $SnapshotShader.Count -eq 0)) { throw 'Stage patches require -Pixels and explicit -SnapshotShader selectors.' }
        if ($Patches -and !$status.stability.stage_patches_supported) { throw 'The loaded probe does not support stage patches. Install the updated probe with MGSV stopped and restart first.' }
        if ($Patches -and !$status.stability.forward_draws_supported) { throw 'The loaded probe predates explicit forward-draw selection and repeated patch capture. Install the updated probe with MGSV stopped and restart first.' }
        if ($PSBoundParameters.ContainsKey('PatchRegion')) {
            if (!$Patches -or $PatchRegion.Count -ne 4) { throw 'PatchRegion requires -Patches and normalized left, top, right, bottom bounds.' }
            foreach ($value in $PatchRegion) {
                if ([float]::IsNaN($value) -or [float]::IsInfinity($value) -or $value -lt 0 -or $value -gt 1) { throw 'PatchRegion bounds must be finite and between 0 and 1.' }
            }
            if ($PatchRegion[0] -ge $PatchRegion[2] -or $PatchRegion[1] -ge $PatchRegion[3]) { throw 'PatchRegion must have positive width and height.' }
            if (!$status.stability.patch_region_supported) { throw 'The loaded probe does not support custom patch regions. Restart with the updated probe first.' }
        }
        if ($SnapshotShader.Count -gt 32) { throw 'Select at most 32 snapshot shaders.' }
        if ($Action -eq 'Stability' -and $Pixels -and !$PSBoundParameters.ContainsKey('Frames')) { $Frames = 4 }
        $game = Get-Process -Id $ProcessId
        $identities = @()
        foreach ($filename in @($game.Path, (Join-Path (Split-Path $game.Path) 'renodx-mgsv.addon64'), (Join-Path (Split-Path $game.Path) 'renodx-mgsv_lighting_probe.addon64'), (Join-Path $repoRoot 'build/Release/renodx-mgsv_lighting_probe.addon64'))) {
            if ($filename -and (Test-Path -LiteralPath $filename)) {
                $item = Get-Item -LiteralPath $filename
                $identities += @{ path = $item.FullName; bytes = $item.Length; sha256 = (Get-FileHash -LiteralPath $filename -Algorithm SHA256).Hash }
            }
        }
        $head = git -C $repoRoot rev-parse HEAD
        $operation = if ($Action -eq 'PresentWatch') { 'present-watch' } else { 'stability' }
        $request = @{ action = $operation; frames = $Frames; budget_mib = $BudgetMiB; label = $Label; pixels = $Pixels.IsPresent; patches = $Patches.IsPresent; draw_inventory = $DrawInventory.IsPresent; lean = $Lean.IsPresent; snapshot_shaders = @($SnapshotShader); provenance = @{ controller_utc = [DateTime]::UtcNow.ToString('o'); source_head = "$head"; files = $identities; note = 'Disk identities are not proof that an already loaded module matches the file. Restart with the selected build.' } }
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
        # A lighting setting, FxTemporalReconstructionMode or FxUpscalingQuality by its saved key,
        # applied like a menu change and not saved.
        if (!$Key) { throw 'Setting requires -Key and -Value.' }
        $status = Send-Control @{ action = 'set-setting'; key = $Key; value = $Value }
    } elseif ($Action -eq 'LiveShaders') {
        # Compiles the game addon's shaders and replaces the diffuse gather's, the fog volume's, the cloud shadow's, the sky environment map's, the sky change map's and water's panorama shaders in the running game.
        # Binding or resource changes still need a full build and a restart.
        if (!$Prebuilt) {
            $built = & cmake --build (Join-Path $repoRoot 'build') --config Release --target mgsv-shaders 2>&1
            if ($LASTEXITCODE -ne 0) { throw ('Shader build failed: ' + (($built | Select-String 'error' | Select-Object -First 5 | ForEach-Object Line) -join ' | ')) }
        }
        $names = @('gtvbgi_source', 'gtvbgi', 'gtvbgi_temporal', 'gtvbgi_add', 'fog_volume', 'fog_visibility', 'fog_history', 'fog_terrain_heights', 'fog_terrain_shadow', 'fog_light_bins', 'fog_local_lights', 'fog_spot_shadow', 'cloud_shadow', 'sky_environment', 'sky_change', 'sky_transmittance', 'sky_multiple_scattering', 'sky_view', 'panorama', 'panorama_shadow')
        $status = Send-Control @{ action = 'live-shaders'; shaders = $names }
    } elseif ($Action -eq 'Lua') {
        # Runs -Code on the game's script state at its next Lua call and returns
        # the chunk's first result, for example -Code 'return vars.playerPosX'.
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
        # Plays -Code, a JSON list of controller steps, for example
        # -Code '[{"ms":800,"left_trigger":255},{"ms":80,"left_trigger":255,"right_trigger":255}]' to aim and fire once.
        if (!$Code) { throw 'Gamepad requires -Code.' }
        $steps = @($Code | ConvertFrom-Json | ForEach-Object { $_ })
        $status = Send-Control @{ action = 'gamepad'; steps = $steps }
    } elseif ($Action -eq 'Screenshot') {
        # Saves the next presented frame, HUD and menus included, without the game window in front:
        # -OutputDirectory (default build/analysis/mgsv/mgsv-screenshots) gets <Label>.png from the raw back buffer.
        $directory = if ($OutputDirectory) { $OutputDirectory } else { Join-Path $repoRoot 'build/analysis/mgsv/mgsv-screenshots' }
        $path = Join-Path ([IO.Path]::GetFullPath($directory)) $Label
        $target = (Send-Control @{ action = 'status' }).screenshot.taken + 1
        [void](Send-Control @{ action = 'screenshot'; path = $path })
        $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 100
            $polled = Send-Control @{ action = 'status' }
        } while ($polled.screenshot.taken -lt $target -and [DateTime]::UtcNow -lt $deadline)
        if ($polled.screenshot.taken -lt $target) { throw 'The game did not present a frame in time.' }
        if ($polled.screenshot.error) { throw $polled.screenshot.error }
        $converted = python -I (Join-Path $PSScriptRoot 'screenshot.py') $path 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) { throw "Converting the screenshot failed: $converted" }
        Remove-Item -LiteralPath "$path.bin", "$path.json"
        $status = [ordered]@{ ok = $true; png = "$path.png"; message = $converted.Trim() }
    } elseif ($Action -eq 'D3D12Timing') {
        $status = Send-Control @{ action = 'd3d12-timing'; frames = $Frames }
    } elseif ($Action -eq 'Measure') {
        # One fixed camera, several lighting configurations in the order given.
        # Each is two letters for Shadows and Global Illumination:
        # E = Enhanced, V = Vanilla. Repeat the first at the end for an A/B/A check.
        # A build from before the single Global Illumination mode takes three
        # letters instead: Shadows, Diffuse Lighting, Reflections.
        if (!$status.lighting.settings.available) { throw 'The installed addon has no probe settings interface. Install the matching addon and probe.' }
        if ($Configurations.Count -eq 0) { throw "Measure requires -Configurations, for example 'EE','EV','EE'." }
        $modeKeys = @('DirectLightingShadowsMode', 'IndirectLightingMode')
        if ($Configurations[0].Length -eq 3) { $modeKeys = @('DirectLightingShadowsMode', 'IndirectLightingDiffuseMode', 'IndirectLightingReflectionsMode') }
        foreach ($configuration in $Configurations) {
            if ($configuration -notmatch "^[EV]{$($modeKeys.Count)}$") { throw "Bad configuration '$configuration'; use $($modeKeys.Count) letters of E or V in every configuration." }
        }
        foreach ($key in $modeKeys) {
            if ($null -eq $status.lighting.settings.$key) { throw "The installed addon has no setting '$key'; use $(5 - $modeKeys.Count)-letter configurations for this build." }
        }
        if (!$PSBoundParameters.ContainsKey('Frames')) { $Frames = 300 }
        if ($Frames -gt 600) { throw 'Measure supports at most 600 frames per configuration.' }
        # -Overrides 'Key=Value' holds other settings at a value for the whole measurement, for example
        # 'FxTemporalReconstructionMode=0' (Off) or 'FxUpscalingQuality=1' (Native).
        $held = [ordered]@{}
        foreach ($override in $Overrides) {
            $name, $text = $override -split '=', 2
            if ($null -eq $status.lighting.settings.$name -or $name -in $modeKeys) { throw "Cannot override '$name': not a setting the installed addon reports, or a mode that -Configurations already sets." }
            $held[$name] = @{ value = [float]::Parse($text, [Globalization.CultureInfo]::InvariantCulture); original = [float]$status.lighting.settings.$name }
        }
        $original = @($modeKeys | ForEach-Object { [float]$status.lighting.settings.$_ })
        # Polls Status until the condition holds. Returns the last status either way.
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
        try {
            foreach ($name in $held.Keys) { [void](Send-Control @{ action = 'set-setting'; key = $name; value = $held[$name].value }) }
            foreach ($configuration in $Configurations) {
                for ($index = 0; $index -lt $modeKeys.Count; $index++) {
                    [void](Send-Control @{ action = 'set-setting'; key = $modeKeys[$index]; value = [float]($configuration[$index] -eq 'E') })
                }
                # Histories and the upscaler settle before anything is timed.
                Start-Sleep -Seconds $WarmupSeconds
                # 1. Frame time and recording CPU time, with no GPU queries running.
                $previous = (Send-Control @{ action = 'status' }).ownership.plugin_timing.path
                [void](Send-Control @{ action = 'plugin-timing'; frames = $Frames })
                $current = & $wait { param($s) !$s.ownership.plugin_timing.active -and $s.ownership.plugin_timing.path -and $s.ownership.plugin_timing.path -ne $previous } 120 $true
                $run = [ordered]@{ configuration = $configuration; settings = $current.lighting.settings; plugin_timing = $current.ownership.plugin_timing.path }
                # 2. D3D12 stage times. A stream with no work never counts down, so this wait is bounded.
                [void](Send-Control @{ action = 'd3d12-timing'; frames = 120 })
                $current = & $wait { param($s) $s.lighting.d3d12_timing.reconstruction.submissions -ge 120 -or $s.lighting.d3d12_timing.diffuse.submissions -ge 120 } 12 $false
                Start-Sleep -Milliseconds 500
                $run.d3d12_timing = (Send-Control @{ action = 'status' }).lighting.d3d12_timing
                [void](Send-Control @{ action = 'd3d12-timing'; frames = 1 })
                # 3. One-frame timed draw inventories. Single frames vary, so take several.
                $run.captures = @()
                for ($taken = 0; $taken -lt $Captures; $taken++) {
                    $previous = (Send-Control @{ action = 'status' }).ownership.path
                    [void](Send-Control @{ action = 'ownership'; frames = 1; label = "$Label $configuration $taken"; budget_mib = $BudgetMiB; draw_inventory = $true; snapshot_shaders = @(); timing = $true })
                    $current = & $wait { param($s) !$s.ownership.active -and !$s.stability.active -and $s.ownership.path -and $s.ownership.path -ne $previous } 90 $true
                    $run.captures += $current.stability.path
                }
                $runs += $run
            }
        } finally {
            for ($index = 0; $index -lt $modeKeys.Count; $index++) {
                [void](Send-Control @{ action = 'set-setting'; key = $modeKeys[$index]; value = $original[$index] })
            }
            foreach ($name in $held.Keys) { [void](Send-Control @{ action = 'set-setting'; key = $name; value = $held[$name].original }) }
        }
        $summaryDirectory = Join-Path $repoRoot 'build/analysis/mgsv/mgsv-lighting-measurements'
        [void](New-Item -ItemType Directory -Force -Path $summaryDirectory)
        $summaryPath = Join-Path $summaryDirectory ('measure_{0}_{1}.json' -f $ProcessId, [DateTime]::UtcNow.ToString('yyyyMMdd_HHmmss'))
        [IO.File]::WriteAllText($summaryPath, ([ordered]@{ label = $Label; process = $ProcessId; frames = $Frames; overrides = $Overrides; runs = $runs } | ConvertTo-Json -Depth 16))
        $status = [ordered]@{ ok = $true; message = 'Measurement complete; settings restored'; measurement = $summaryPath; configurations = $Configurations }
    } elseif ($Action -eq 'Profile') {
        $status = Send-Control @{ action = 'profile-shadows' }
    } elseif ($Action -eq 'Restore') {
        $operation = switch ($Feature) { 'Bend' { 'restore-bend' } 'ShadowPixels' { 'restore-pixels' } 'ReflectionPixels' { 'restore-pixels' } 'MaterialPixels' { 'restore-pixels' } 'Pixels' { 'restore-pixels' } 'Reconstruction' { 'restore-reconstruction' } default { 'restore-dx12-reflections' } }
        $expectedRevision = switch ($Feature) { 'Bend' { $status.bend_revision } 'ShadowPixels' { $status.pixel_revision } 'ReflectionPixels' { $status.pixel_revision } 'MaterialPixels' { $status.pixel_revision } 'Pixels' { $status.pixel_revision } 'Reconstruction' { $status.reconstruction.revision } default { $status.dx12_reflections.revision } }
        $status = Send-Control @{ action = $operation; expected_revision = $expectedRevision }
    }

    if ($Action -eq 'Capture' -or $Capture) {
        if ($Feature -eq 'Bend') { throw 'Use the directional pixel capture event to freeze the Bend mask and GPU setup generation.' }
        if ($Feature -eq 'Reflections') { throw 'Use Stability with record_reflection_scene or the native reflection compositor selected. Private DX12 passes do not use the legacy D3D11 capture.' }
        $status = Send-Control @{ action = 'capture'; warmup_presents = $WarmupPresents }
        $manifest = Get-Content -Raw -LiteralPath (Join-Path $status.capture_path 'manifest.json') | ConvertFrom-Json
        if (!$manifest.gpu_complete -or !$manifest.gpu_generation_verified -or $manifest.shader_generation -ne $status.active_generation) {
            throw 'The saved capture does not prove execution of the selected shader generation.'
        }
    }
    if ($Action -eq 'Status' -and $status.stability -and !$status.stability.active -and $status.stability.path) {
        $savedManifest = Join-Path $status.stability.path 'manifest.json'
        if (Test-Path -LiteralPath $savedManifest) {
            $log = Join-Path (Split-Path (Get-Process -Id $ProcessId).Path) 'ReShade.log'
            $copy = Join-Path $status.stability.path 'ReShade-after.log'
            if ((Test-Path -LiteralPath $log) -and !(Test-Path -LiteralPath $copy)) {
                Copy-Item -LiteralPath $log -Destination $copy
            }
        }
    }
    if ($Action -eq 'Status' -and $status.present_watch -and !$status.present_watch.active -and $status.present_watch.path) {
        $savedManifest = Join-Path $status.present_watch.path 'manifest.json'
        $log = Join-Path (Split-Path (Get-Process -Id $ProcessId).Path) 'ReShade.log'
        $copy = Join-Path $status.present_watch.path 'ReShade-after.log'
        if ((Test-Path -LiteralPath $savedManifest) -and (Test-Path -LiteralPath $log) -and !(Test-Path -LiteralPath $copy)) {
            Copy-Item -LiteralPath $log -Destination $copy
        }
    }
    $status | ConvertTo-Json -Depth 16
} catch {
    [ordered]@{ ok = $false; message = $_.Exception.Message; compilation_directory = $OutputDirectory } | ConvertTo-Json -Depth 10
    exit 1
} finally {
    if ($completionEvent) { $completionEvent.Dispose() }
    if ($commandEvent) { $commandEvent.Dispose() }
    if ($lockOwned) { $clientLock.ReleaseMutex() }
    if ($clientLock) { $clientLock.Dispose() }
}
