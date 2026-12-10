// Local-only analysis; never connects to the game.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';

if (!process.argv[2]) throw Error('Usage: node analyze_present_watch.mjs <capture directory> [--pq]');
const directory = path.resolve(process.argv[2]);
const manifest = JSON.parse(fs.readFileSync(path.join(directory, 'manifest.json')));
if (manifest.version !== 1 || manifest.capture_type !== 'present_patches' || !manifest.gpu_complete) {
  throw Error('Missing completed Present-patch manifest');
}
const pq = process.argv.slice(3).includes('--pq');
if (pq && manifest.storage_format !== 24) throw Error('--pq requires the explicitly established RGB10A2/PQ output');
const bytes = fs.readFileSync(path.join(directory, 'patches.bin'));
const patchBytes = manifest.patch_size ** 2 * manifest.stride;
const sampleBytes = patchBytes * manifest.boxes.length;
if (bytes.length !== manifest.bytes || bytes.length !== manifest.samples.length * sampleBytes) throw Error('Truncated or inconsistent patch data');
const half = bits => {
  const sign = bits & 32768 ? -1 : 1, exponent = bits >>> 10 & 31, mantissa = bits & 1023;
  return exponent === 31 ? (mantissa ? NaN : sign * Infinity) : sign * (exponent === 0 ? mantissa * 2 ** -24 : (1 + mantissa / 1024) * 2 ** (exponent - 15));
};
const decodePq = value => {
  const p = Math.max(value, 0) ** (1 / 78.84375);
  return 10000 * (Math.max(p - .8359375, 0) / (18.8515625 - 18.6875 * p)) ** (1 / .1593017578125);
};
function read(offset, channel) {
  let value;
  switch (manifest.storage_format) {
    case 24: value = ((bytes.readUInt32LE(offset) >>> (channel * 10)) & 1023) / 1023; break;
    case 10: value = half(bytes.readUInt16LE(offset + channel * 2)); break;
    case 28:
    case 29: value = bytes[offset + channel] / 255; break;
    case 87:
    case 91: value = bytes[offset + 2 - channel] / 255; break;
    default: throw Error(`Unsupported patch format ${manifest.storage_format}`);
  }
  return pq ? decodePq(value) : value;
}
const samples = [...manifest.samples].sort((a, b) => a.frame - b.frame);
const frames = [], changes = [], missing = [];
let previous;
for (const sample of samples) {
  if (!Number.isSafeInteger(sample.offset) || sample.offset < 0 || sample.offset + sampleBytes > bytes.length || sample.offset % sampleBytes) {
    throw Error('Invalid patch offset');
  }
  const patches = [];
  if (previous && sample.frame !== previous.frame + 1) missing.push({after: previous.frame, before: sample.frame});
  for (let patch = 0; patch < manifest.boxes.length; ++patch) {
    const start = sample.offset + patch * patchBytes;
    let mean = 0, min = Infinity, max = -Infinity, finite = 0, nonfinite = 0, mae = 0;
    for (let pixel = 0; pixel < manifest.patch_size ** 2; ++pixel) {
      const offset = start + pixel * manifest.stride;
      for (let channel = 0; channel < 3; ++channel) {
        const value = read(offset, channel);
        if (!Number.isFinite(value)) { ++nonfinite; continue; }
        ++finite; mean += value; min = Math.min(min, value); max = Math.max(max, value);
        if (previous) {
          const old = read(previous.offset + patch * patchBytes + pixel * manifest.stride, channel);
          if (Number.isFinite(old)) mae += Math.abs(value - old);
        }
      }
    }
    mean /= finite;
    const result = {patch, box: manifest.boxes[patch], mean, min, max, nonfinite,
      sha256: crypto.createHash('sha256').update(bytes.subarray(start, start + patchBytes)).digest('hex')};
    if (previous) {
      const old = frames.at(-1).patches[patch];
      result.mean_delta = mean - old.mean;
      result.mean_ratio = old.mean > 0 ? mean / old.mean : null;
      result.mae = mae / finite;
      changes.push({frame: sample.frame, previous_frame: previous.frame, patch, mean, previous_mean: old.mean, mean_delta: result.mean_delta, mean_ratio: result.mean_ratio, mae: result.mae});
    }
    patches.push(result);
  }
  frames.push({...sample, patches});
  previous = sample;
}
const result = {version: 1, capture: directory, label: manifest.label, domain: pq ? 'BT2020 channel statistics in PQ-decoded nits; not luminance' : 'Raw stored RGB channel numbers; transfer not assumed',
  observed: manifest.observed, saved: samples.length, dropped: manifest.dropped, missing, frames,
  predicated_samples: samples.filter(sample => sample.predicate).map(sample => sample.frame),
  largest_brightness_changes: changes.sort((a, b) => Math.abs(b.mean_delta) - Math.abs(a.mean_delta)).slice(0, 60),
  interpretation: 'Patch-local evidence, not a root-cause diagnosis. Small patches can miss localized flashes; captured at the probe Present event, not guaranteed physical presentation. Gaps can miss events and disturb temporal comparisons. Predicated samples may have skipped their copies and require qualification.'};
fs.writeFileSync(path.join(directory, 'present-analysis.json'), JSON.stringify(result, null, 2));
const rows = ['frame\ttick_ms\tpatch\tmean\tminimum\tmaximum\tmean_delta\tmae'];
for (const frame of frames) for (const patch of frame.patches) rows.push([frame.frame, frame.tick_ms, patch.patch, patch.mean, patch.min, patch.max, patch.mean_delta ?? '', patch.mae ?? ''].join('\t'));
fs.writeFileSync(path.join(directory, 'present-patches.tsv'), rows.join('\n') + '\n');
console.log(JSON.stringify({capture: directory, saved: samples.length, dropped: manifest.dropped, largest_changes: result.largest_brightness_changes.slice(0, 12)}, null, 2));