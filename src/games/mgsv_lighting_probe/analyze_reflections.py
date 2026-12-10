"""Measure a frozen reflection resolve or deferred-composition probe capture."""

import argparse
import json
import struct
from pathlib import Path

import numpy as np


def summarize(value, mask=None):
    value = np.asarray(value)
    if mask is not None:
        value = value[mask]
    value = value[np.isfinite(value)]
    if not value.size:
        return {"count": 0}
    return {"count": int(value.size), "mean": float(value.mean()),
            "p0_p10_p50_p90_p99_p100": np.quantile(value, [0, .1, .5, .9, .99, 1]).tolist()}


def read_texture(directory, record):
    raw = (directory / record["file"]).read_bytes()
    width, height = record["width"], record["height"]
    fmt = record["storage_format"]
    if fmt in (9, 10):
        return np.frombuffer(raw, '<f2').reshape(height, width, 4).astype(np.float32)
    if fmt == 54:
        return np.frombuffer(raw, '<f2').reshape(height, width, 1).astype(np.float32)
    if fmt == 34:
        return np.frombuffer(raw, '<f2').reshape(height, width, 2).astype(np.float32)
    if fmt == 16:
        return np.frombuffer(raw, '<f4').reshape(height, width, 2).copy()
    if fmt == 3:
        return np.frombuffer(raw, '<u4').reshape(height, width, 4).copy()
    if fmt in (19, 39, 41):
        return np.ndarray((height, width, 1), '<f4', raw,
                          strides=(record["row_bytes"], record["row_bytes"] // width, 4)).copy()
    if fmt in (60, 61):
        return np.frombuffer(raw, np.uint8).reshape(height, width, 1).astype(np.float32) / 255
    if fmt in (27, 28, 29, 87, 90, 91):
        value = np.frombuffer(raw, np.uint8).reshape(height, width, 4).astype(np.float32) / 255
        return value[..., [2, 1, 0, 3]] if fmt in (87, 90, 91) else value
    raise ValueError(f"Unsupported format {fmt} in {record['role']}")


def luminance(value):
    return value[..., :3] @ np.array([.2126, .7152, .0722], np.float32)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    args = parser.parse_args()
    directory = args.capture
    manifest = json.loads((directory / 'manifest.json').read_text())
    if not manifest.get('gpu_complete'):
        raise ValueError('No completed GPU-copy proof')
    records = {r['role']: r for r in manifest['readbacks']}
    pixel = manifest.get('capture_type') == 'pixel_draw'
    settings_role = 'ps_b13' if pixel else 'settings'
    settings_record = records[settings_role]
    settings_bytes = (directory / settings_record['file']).read_bytes()
    settings_base = settings_record['first_constant'] * 16
    settings = {key: struct.unpack_from('<f', settings_bytes, settings_base + offset)[0]
                for key, offset in manifest['settings_offsets'].items()}
    report = {'capture': str(directory), 'capture_type': manifest.get('capture_type'),
              'gpu_complete': True, 'settings': settings}
    material_role = 'bound_ps3' if pixel else 'material'
    material = read_texture(directory, records[material_role]) if material_role in records else None
    specular = read_texture(directory, records['bound_ps10' if pixel else 'specular'])
    environment = read_texture(directory, records['bound_ps16' if pixel else 'environment'])
    visibility = read_texture(directory, records['bound_ps17' if pixel else 'specular_visibility'])
    resolved = read_texture(directory, records['bound_ps18' if pixel else 'resolved_reflection'])
    ao = read_texture(directory, records['bound_ps13' if pixel else 'native_ao'])[..., 0]
    rounding = np.maximum(abs(environment[..., :3]), abs(specular[..., :3])) * (2 / 1024) + 1.2e-7
    valid = ((environment[..., 3] >= .5) & np.isfinite(environment).all(-1)
             & np.isfinite(specular).all(-1) & (environment[..., :3] <= specular[..., :3] + rounding).all(-1))
    report['environment_coverage_fraction'] = float((environment[..., 3] >= .5).mean())
    report['qualified_environment_fraction'] = float(valid.mean())
    report['over_specular_fraction'] = float((environment[..., :3] > specular[..., :3] + rounding).any(-1).mean())
    report['confidence'] = summarize(resolved[..., 3], valid)
    report['positive_confidence_fraction'] = float((valid & (resolved[..., 3] > 0)).mean())
    if 'history_geometry' in records:
        geometry = read_texture(directory, records['history_geometry'])[:records['filtered_reflection']['height']]
        geometry_valid = geometry[..., 0] != 0
        accepted = np.ascontiguousarray((geometry[..., 3] >> 16).astype('<u2')).view('<f2').astype(np.float32)
        deviation = np.ascontiguousarray((geometry[..., 2] >> 16).astype('<u2')).view('<f2').astype(np.float32)
        report['history'] = {'accepted_fraction': float((accepted[geometry_valid] > 0).mean()) if geometry_valid.any() else 0.0,
                             'accepted_weight': summarize(accepted, geometry_valid),
                             'effective_samples': summarize(geometry[..., 3] & 65535, geometry_valid),
                             'luminance_deviation': summarize(deviation, geometry_valid)}
    gt = settings['gt_enabled'] >= .5
    blend = (np.clip(visibility[..., 1], 0, 1) * settings['specular_occlusion_strength']) if gt else 0
    fallback = environment[..., :3] * (ao + blend * (np.clip(visibility[..., 0], 0, 1) - ao))[..., None]
    confidence = np.clip(resolved[..., 3], 0, 1) * valid
    report['environment_fallback_y'] = summarize(luminance(fallback), valid)
    report['resolved_rgb_y'] = summarize(luminance(resolved), valid)
    if settings['reflections_debug_view'] == 0:
        contribution = resolved[..., :3] * confidence[..., None]
        replacement = (resolved[..., :3] - fallback) * confidence[..., None]
        report['applied_reflection_y'] = summarize(luminance(contribution), valid)
        report['replacement_change_y'] = summarize(luminance(replacement), valid)
        report['negative_replacement_fraction'] = float((valid & (luminance(replacement) < -1e-6)).mean())
        report['positive_replacement_fraction'] = float((valid & (luminance(replacement) > 1e-6)).mean())
    else:
        report['normal_rendering_measurement'] = 'Unavailable: resolved RGB contains a debug view; repeat with debug Off.'
    if material is not None:
        roughness = material[..., 0]
        rate = material[..., 1]
        report['roughness'] = summarize(roughness, valid)
        report['specular_rate'] = summarize(rate, valid)
        report['roughness_fade'] = summarize((1 - np.clip(roughness, 0, 1)) ** 4, valid)
        report['roughness_bins'] = []
        for low, high in zip([0, .2, .4, .6, .8], [.2, .4, .6, .8, 1.00001]):
            mask = valid & (roughness >= low) & (roughness < high)
            report['roughness_bins'].append({'range': [low, min(high, 1)], 'fraction': float(mask.mean()),
                                             'confidence': summarize(resolved[..., 3], mask),
                                             'resolved_rgb_y': summarize(luminance(resolved), mask)})
    if not pixel:
        raw = read_texture(directory, records['raw_reflection'])
        # Older probe builds called reconstructed t8 "raw_reflection". Only
        # captures with separate filtered input have actual raw rays at t19.
        prefix = 'raw' if 'filtered_reflection' in records else 'reconstructed'
        report[f'{prefix}_confidence'] = summarize(raw[..., 3])
        report[f'{prefix}_hit_fraction'] = float((raw[..., 3] > 0).mean())
        report[f'{prefix}_hit_radiance_y'] = summarize(luminance(raw), raw[..., 3] > 0)
        palette = read_texture(directory, records['palette'])
        indices = np.rint(material[..., 2] * 255).astype(np.int32)
        report['palette_f0'] = summarize(palette[1, indices, 0], valid)
        report['palette_tint'] = [summarize(palette[0, indices, channel], valid) for channel in range(3)]
    output = directory / 'reflection_analysis.json'
    output.write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
