// Local-only, dependency-free analysis. Never connects to the game.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import {fileURLToPath} from 'node:url';

const directory = path.resolve(process.argv[2] ?? '');
if (!process.argv[2]) throw Error('Usage: node analyze_stability.mjs <completed capture directory>');
const manifest = JSON.parse(fs.readFileSync(path.join(directory, 'manifest.json'), 'utf8'));
if (manifest.version !== 1 || !manifest.gpu_complete) throw Error('Capture lacks the supported schema or GPU completion');
const recordings = new Map(manifest.recordings.map(record => [record.serial, record]));
const frames = new Map();
const unknownExecutions = [];
const warnings = [];
const resource = id => manifest.resources[String(id)];
const passName = shader => shader.reference || `crc:${Number(shader.crc32 ?? 0).toString(16).padStart(8, '0')}`;
for (const entry of manifest.timeline) {
  if (!frames.has(entry.frame)) frames.set(entry.frame, {frame: entry.frame, stages: [], mutations: [], markers: []});
  const frame = frames.get(entry.frame);
  if (entry.kind === 'marker') frame.markers.push(entry.label);
  if (entry.kind === 'present') frame.tick_ms = entry.tick_ms;
  let events = [];
  if (entry.kind === 'immediate') events = [recordings.get(entry.recording)?.events[entry.event]].filter(Boolean);
  if (entry.kind === 'execute') {
    if (!entry.contents_observed) unknownExecutions.push(entry);
    events = recordings.get(entry.recording)?.events ?? [];
  }
  for (const event of events) {
    if (event.shader) {
      const bindings = (event.bindings ?? []).map(view => ({...view, allocation: resource(view.resource)}));
      const outputs = (event.outputs ?? []).map(view => ({...view, allocation: resource(view.resource)}));
      frame.stages.push({name: passName(event.shader), reference_aliases: event.shader.reference_aliases, operation: event.operation, recording: entry.recording,
        event: recordings.get(entry.recording)?.events.indexOf(event), execution: entry.execution ?? 0,
        recorded_frame: event.recorded_frame, arguments: event.arguments, viewports: event.viewports,
        scissors: event.scissors, scissor_enabled: event.scissor_enabled, depth_state: event.depth_state,
        blend: event.blend, output_merger: event.output_merger, stream_output: event.stream_output, shader: event.shader, bindings, outputs});
    } else if (event.destination || event.operation === 'FinishCommandList') frame.mutations.push(event);
  }
}

function half(bits) {
  const sign = bits & 0x8000 ? -1 : 1, exponent = (bits >>> 10) & 31, mantissa = bits & 1023;
  if (exponent === 31) return mantissa ? NaN : sign * Infinity;
  return sign * (exponent === 0 ? mantissa * 2 ** -24 : (1 + mantissa / 1024) * 2 ** (exponent - 15));
}
function stats(bytes, metadata) {
  const format = metadata.storage_format;
  let stride, channels, read;
  if (format === 10) { stride = 8; channels = 4; read = (offset, channel) => half(bytes.readUInt16LE(offset + 2 * channel)); }
  else if (format === 34) { stride = 4; channels = 2; read = (offset, channel) => half(bytes.readUInt16LE(offset + 2 * channel)); }
  else if (format === 2) { stride = 16; channels = 4; read = (offset, channel) => bytes.readFloatLE(offset + 4 * channel); }
  else if ([16, 41].includes(format)) { channels = format === 16 ? 2 : 1; stride = 4 * channels; read = (offset, channel) => bytes.readFloatLE(offset + 4 * channel); }
  else if ([28, 29, 87, 90, 91].includes(format)) { stride = 4; channels = 4; read = (offset, channel) => bytes[offset + (format >= 87 && channel < 3 ? 2 - channel : channel)] / 255; }
  else if (format === 54) { stride = 2; channels = 1; read = offset => half(bytes.readUInt16LE(offset)); }
  else if ([61, 62].includes(format)) { stride = 1; channels = 1; read = offset => bytes[offset] / (format === 61 ? 255 : 1); }
  else return {decoded: false, reason: 'Packed/typeless/depth storage retained raw; no guessed decode'};
  const count = bytes.length / stride;
  const minimum = Array(channels).fill(Infinity), maximum = Array(channels).fill(-Infinity), sum = Array(channels).fill(0);
  let nonfinite = 0, black = 0, alphaZero = 0;
  const step = Math.max(1, Math.floor(count / 262144));
  let samples = 0;
  for (let pixel = 0; pixel < count; pixel += step) {
    let zero = true;
    for (let channel = 0; channel < channels; ++channel) {
      const value = read(pixel * stride, channel);
      if (!Number.isFinite(value)) { ++nonfinite; zero = false; continue; }
      minimum[channel] = Math.min(minimum[channel], value); maximum[channel] = Math.max(maximum[channel], value); sum[channel] += value;
      if (channel < 3 && Math.abs(value) > 1e-7) zero = false;
      if (channel === 3 && value === 0) ++alphaZero;
    }
    if (zero) ++black;
    ++samples;
  }
  return {decoded: true, domain: 'Raw stored/view-domain numbers, not assumed linear luminance', stride, channels,
    sampled_pixels: samples, sampling_step: step, nonfinite_components: nonfinite, minimum, maximum,
    mean: sum.map(value => value / samples), black_fraction: black / samples, alpha_zero_fraction: channels === 4 ? alphaZero / samples : undefined};
}
const shared = fs.readFileSync(path.join(path.dirname(fileURLToPath(import.meta.url)), '../mgsv/shared.h'), 'utf8');
const fields = [...shared.match(/struct ShaderInjectData\s*\{([\s\S]*?)\};/)[1].matchAll(/^\s*float\s+(\w+)\s*(?:=[^;]*)?;/gm)].map(match => match[1]);
const snapshots = [];
const previous = new Map();
for (const metadata of manifest.readbacks) {
  if (path.basename(metadata.file) !== metadata.file) throw Error('Invalid snapshot filename');
  const bytes = fs.readFileSync(path.join(directory, metadata.file));
  const expected = metadata.kind === 'texture' ? metadata.row_bytes * metadata.height : metadata.byte_width;
  if (bytes.length !== expected) throw Error(`Truncated snapshot ${metadata.file}`);
  const record = recordings.get(metadata.recording), event = record?.events[metadata.event];
  const name = passName(event?.shader ?? {});
  const result = {...metadata, shader: name, sha256: crypto.createHash('sha256').update(bytes).digest('hex')};
  if (metadata.kind === 'texture') result.statistics = stats(bytes, metadata);
  else {
    const offset = (metadata.first_constant ?? 0) * 16;
    const bound = metadata.ranged_api ? metadata.constant_count * 16 : bytes.length;
    result.range_valid = offset < bytes.length && bound > 0;
    result.bound_range_exceeds_allocation = metadata.ranged_api && offset + bound > bytes.length;
    result.range_note = 'Read only the intersection with the actual allocation. A default/full D3D11.1 binding can declare more constants than the allocation; this alone is not an invalid binding.';
    if (result.range_valid) {
      const words = Math.min(Math.floor((bytes.length - offset) / 4), Math.floor(bound / 4), 160);
      result.float_words = Array.from({length: words}, (_, index) => bytes.readFloatLE(offset + 4 * index));
      result.uint_words = Array.from({length: words}, (_, index) => bytes.readUInt32LE(offset + 4 * index));
      if (metadata.role.endsWith('_b13') && words >= fields.length) result.settings = Object.fromEntries(fields.map((field, index) => [field, result.float_words[index]]));
      if (metadata.role === 'cs_b0' && /^(fsr3|dlss)_prepare_game_inputs$/.test(name) && words >= 24) {
        result.prepare = {jitter_uv: result.float_words.slice(0, 2), velocity_jitter_scale: result.float_words[2],
          camera_reprojection_valid: result.float_words[3], render_size: result.uint_words.slice(4, 6),
          current_to_previous_clip: result.float_words.slice(8, 24)};
      }
      if (metadata.role === 'ps_b2' && words >= 120) result.native_scene = {viewport: result.float_words.slice(88, 92), exposure: result.float_words.slice(92, 96)};
    }
    // Keep decoded words in reports, but not every full buffer binary twice.
  }
  const key = `${name}/${metadata.role}/${metadata.source}/${metadata.mip ?? 0}/${metadata.slice ?? 0}`;
  const before = previous.get(key);
  if (before) {
    result.previous_file = before.file;
    result.content_changed = result.sha256 !== before.sha256;
    if (result.statistics?.decoded && before.statistics?.decoded) result.mean_delta = result.statistics.mean.map((value, index) => value - before.statistics.mean[index]);
  }
  previous.set(key, result);
  snapshots.push(result);
}
const orderedFrames = [...frames.values()].sort((a, b) => a.frame - b.frame);
const routing = [];
for (const frame of orderedFrames) {
  for (const stage of frame.stages) {
    const om = stage.output_merger;
    if (om?.no_color_target) {
      stage.no_rtv_class = om.pixel_uav_mask ? 'pixel_uav_without_rtv' : om.depth_bound ? 'depth_stencil_without_rtv' : stage.stream_output?.length ? 'stream_output_without_rtv' : 'no_observed_om_output';
      if (om.signature_missing_targets) warnings.push({frame: frame.frame, shader: stage.name, category: 'shader_color_output_without_target', missing_mask: om.signature_missing_targets,
        classification: stage.no_rtv_class, note: 'Can be intentional depth/stencil/query work. Correlate shader role, write masks, native state and pixels; DevKit empty tracked RTV warning is not a D3D11 validation error.'});
    } else if (om?.signature_missing_targets) warnings.push({frame: frame.frame, shader: stage.name, category: 'partial_shader_color_targets', missing_mask: om.signature_missing_targets, note: 'Unused optional MRT outputs can be intentional'});
    for (const binding of [...stage.bindings, ...stage.outputs]) {
      const upgrade = binding.upgrade;
      const owner = upgrade?.allocation;
      if (!upgrade?.tracked && !binding.allocation_upgrade?.allocation?.tracked) continue;
      const actual = binding.allocation?.pointer;
      const expected = owner?.clone_resource;
      const route = {frame: frame.frame, shader: stage.name, recording: stage.recording, event: stage.event, execution: stage.execution,
        role: binding.role, resource: binding.resource, actual_resource: actual, original_resource: upgrade?.original_resource,
        view_is_clone: upgrade?.is_clone, owner_clone_enabled: owner?.clone_enabled, expected_clone: expected,
        view_clone_enabled: upgrade?.clone_enabled, clone_target: upgrade?.clone_target, owner_clone_target: owner?.clone_target};
      if (upgrade?.tracked && owner?.tracked && !upgrade.destroyed && !owner.destroyed && !owner.is_clone && owner.clone_enabled && expected) {
        route.selection = actual === expected ? 'bound_clone' : actual === upgrade.original_resource ? 'bound_original_while_clone_enabled' : 'other_allocation';
        if (route.selection === 'bound_original_while_clone_enabled') warnings.push({...route, category: 'original_bound_with_enabled_clone', note: 'Recording-time candidate only: intentional native access or custom routing may use original. No pixel-validity or SDK-failure conclusion.'});
      } else route.selection = 'inactive_unqualified_or_untracked_owner';
      routing.push(route);
    }
    const dimensions = stage.outputs.filter(view => /^(rt\d|depth_stencil)$/.test(view.role) && view.allocation?.kind === 'texture2d')
      .map(view => ({role: view.role, resource: view.resource, width: Math.max(1, view.allocation.width >> (view.mip ?? 0)), height: Math.max(1, view.allocation.height >> (view.mip ?? 0)), samples: view.allocation.samples}));
    if (dimensions.length > 1 && dimensions.some(view => view.width !== dimensions[0].width || view.height !== dimensions[0].height || view.samples !== dimensions[0].samples)) {
      warnings.push({frame: frame.frame, shader: stage.name, category: 'output_extent_or_sample_difference', outputs: dimensions, note: 'Check native validation and intended view dimensions; not a root-cause claim'});
    }
  }
  const names = frame.stages.map(stage => stage.name);
  const prepares = names.filter(name => /^(fsr3|dlss)_prepare_game_inputs$/.test(name)).length;
  const encodes = names.filter(name => /^(fsr3|dlss)_encode_game_output$/.test(name)).length;
  if (prepares !== encodes) warnings.push({frame: frame.frame, category: 'boundary_count_mismatch', prepares, encodes, note: 'Can be failure, crossing interval, or incomplete observation; not a diagnosed SDK error'});
  if (prepares > 1) warnings.push({frame: frame.frame, category: 'multiple_reconstruction_candidates', count: prepares});
  const display = frame.stages.filter(stage => stage.name === '0x1FF96E86');
  for (const stage of display) {
    const input = stage.bindings.find(view => view.role === 'ps_t0')?.allocation;
    const output = stage.outputs.find(view => view.role === 'rt0')?.allocation;
    if (input && output && (input.width !== output.width || input.height !== output.height)) warnings.push({frame: frame.frame, category: 'display_extent_difference', input, output, note: 'Dimension difference alone does not establish an error'});
  }
  frame.stage_counts = Object.fromEntries([...new Set(names)].map(name => [name, names.filter(value => value === name).length]));
  frame.no_rtv_counts = {};
  for (const stage of frame.stages.filter(item => item.no_rtv_class)) frame.no_rtv_counts[stage.no_rtv_class] = (frame.no_rtv_counts[stage.no_rtv_class] ?? 0) + 1;
  frame.clone_copy_candidates = frame.mutations.filter(event => /Copy/.test(event.operation) && event.source_upgrade?.allocation?.clone_enabled && event.destination_upgrade?.allocation?.clone_enabled)
    .map(event => ({operation: event.operation, source: event.source, destination: event.destination,
      source_clone: event.source_upgrade.allocation.clone_resource, destination_clone: event.destination_upgrade.allocation.clone_resource,
      note: 'Original-resource copy with active clones; inspect the observed companion copies or shader transfers before inferring stale clone contents'}));
}
if (unknownExecutions.length) warnings.push({category: 'unknown_cached_lists', count: unknownExecutions.length});
const partial = manifest.recordings.filter(record => record.deferred && !record.recording_start_known && record.executions > 0);
if (partial.length) warnings.push({category: 'partial_first_recording', recordings: partial.map(record => record.serial)});
if (manifest.dropped_events) warnings.push({category: 'event_limit', count: manifest.dropped_events});
if (Object.keys(manifest.omitted).length) warnings.push({category: 'snapshot_omissions', counts: manifest.omitted});
if (!snapshots.length && manifest.pixels_requested) warnings.push({category: 'no_frozen_pixels'});
if (manifest.upgrade_registry_available === false) warnings.push({category: 'upgrade_registry_unavailable', note: 'No existing matching cross-addon resource registry was observed; clone activation and lineage are unknown, not disabled'});
const logPath = path.join(directory, 'ReShade-after.log');
const log = fs.existsSync(logPath) ? fs.readFileSync(logPath) : null;
const logText = log ? (log[0] === 0xff && log[1] === 0xfe ? log.subarray(2).toString('utf16le') : log.toString('utf8')) : '';
const runtimeMessages = logText.split(/\r?\n/).filter(line => /(?:Mgsv|MGSV).*(?:reset|fail|recover|fallback|resolution|render=|insertion=|history|accumulat|missing|suspend|resum|RTV)|Draw with no RTVs|(?:resource::|clone|NGX|DLSS).*(?:fail|error|warn|destroy|invalid)/i.test(line));
const report = {version: 1, capture: directory, label: manifest.label, provenance: manifest.provenance, warnings, unknown_executions: unknownExecutions,
  upgrade_registry_available: manifest.upgrade_registry_available ?? false, clone_routes: routing, debug_layer: manifest.debug_layer ?? {available: false},
  runtime_messages: runtimeMessages, runtime_log_note: 'Whole saved log, not automatically limited to the capture interval. Use its timestamps and label; absence of a message is not success telemetry.',
  frames: orderedFrames, snapshots, interpretation: 'Candidates and stage-local statistics, not an automatic root-cause diagnosis. CPU recording order is expanded through observed immediate executions. Unknown cached lists and mid-recording starts remain gaps. Pixel burst copies perturb timing and may consume their budget before every frame/stage. No shader read mask, SDK success flag, camera sample/reset identity, or physical color domain is inferred from bindings.'};
fs.writeFileSync(path.join(directory, 'stability-analysis.json'), JSON.stringify(report, null, 2));
const rows = ['frame\tstages\tprepare\tencode\tdisplay\tno_rtv\tmarkers'];
for (const frame of orderedFrames) rows.push([frame.frame, frame.stages.length,
  frame.stages.filter(stage => /^(fsr3|dlss)_prepare_game_inputs$/.test(stage.name)).length,
  frame.stages.filter(stage => /^(fsr3|dlss)_encode_game_output$/.test(stage.name)).length,
  frame.stage_counts['0x1FF96E86'] ?? 0, frame.stages.filter(stage => stage.no_rtv_class).length, frame.markers.join(';').replace(/[\r\n\t]/g, ' ')].join('\t'));
fs.writeFileSync(path.join(directory, 'frames.tsv'), `${rows.join('\n')}\n`);
console.log(JSON.stringify({capture: directory, frames: orderedFrames.length, snapshots: snapshots.length, warnings}, null, 2));