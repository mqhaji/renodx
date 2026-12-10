"""Reconstruct the captured TPP deferred draw and measure its reflection change."""

import argparse
import json
import struct
from pathlib import Path

import numpy as np

from analyze_reflections import luminance, read_texture, summarize


def decode_srgb(value):
    return np.where(value <= .04045, value / 12.92, ((value + .055) / 1.055) ** 2.4)


def encode_srgb(value):
    value = np.maximum(value, 0)
    return np.where(value <= .0031308, value * 12.92, 1.055 * value ** (1 / 2.4) - .055)


def sample(image, u, v, wrap=False):
    height, width = image.shape[:2]
    x = u * width - .5
    y = v * height - .5
    ix, iy = np.floor(x).astype(np.int32), np.floor(y).astype(np.int32)
    fx, fy = np.rint((x - ix) * 256) / 256, np.rint((y - iy) * 256) / 256
    index_x = lambda value: value % width if wrap else np.clip(value, 0, width - 1)
    index_y = lambda value: value % height if wrap else np.clip(value, 0, height - 1)
    a, b = image[index_y(iy), index_x(ix)], image[index_y(iy), index_x(ix + 1)]
    c, d = image[index_y(iy + 1), index_x(ix)], image[index_y(iy + 1), index_x(ix + 1)]
    return (a * (1 - fx[..., None]) + b * fx[..., None]) * (1 - fy[..., None]) + (c * (1 - fx[..., None]) + d * fx[..., None]) * fy[..., None]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    directory = parser.parse_args().capture
    manifest = json.loads((directory / 'manifest.json').read_text())
    if not manifest.get('gpu_complete') or manifest['stages'][0]['shader_hash'] != 0x2EA8F13F:
        raise ValueError('Requires the completed TPP volumetric-fog deferred draw')
    records = {record['role']: record for record in manifest['readbacks']}
    read = lambda role: read_texture(directory, records[role])
    buffer = lambda role: np.frombuffer((directory / records[role]['file']).read_bytes(), '<f4')[records[role]['first_constant'] * 4:]
    settings, scene, system = buffer('ps_b13'), buffer('ps_b2'), buffer('ps_b0')
    offsets = manifest['settings_offsets']
    setting = lambda name: float(settings[offsets[name] // 4])
    if settings[0] != 1 or setting('reflections_type') != 1 or setting('reflections_debug_view') != 0:
        raise ValueError('Needs Enhanced, debug Off, and RenoDX TPP early-curve bypass')
    actual = read('target_after')[..., :3]
    height, width = actual.shape[:2]
    y, x = np.mgrid[:height, :width].astype(np.float32)
    u, v = (x + .49609375) * system[10], (y + .49609375) * system[11]
    albedo = sample(decode_srgb(read('bound_ps8')[..., :3]), u, v, True)
    diffuse, specular = read('bound_ps9')[..., :3], read('bound_ps10')[..., :3]
    ao = sample(read('bound_ps13'), u, v, True)[..., 0]
    environment, visibility, reflection = read('bound_ps16'), read('bound_ps17'), read('bound_ps18')
    rounding = np.maximum(abs(environment[..., :3]), abs(specular)) * (2 / 1024) + 1.2e-7
    valid = ((environment[..., 3] >= .5) & np.isfinite(environment).all(-1) & np.isfinite(specular).all(-1)
             & (environment[..., :3] <= specular + rounding).all(-1))
    environment_visibility = ao.copy()
    strength = setting('specular_occlusion_strength')
    gt = setting('gt_enabled') >= .5
    if gt:
        valid_visibility = np.isfinite(visibility).all(-1) & (visibility[..., 1] > 0)
        environment_visibility = np.where(valid_visibility, ao + (np.clip(visibility[..., 0], 0, 1) - ao) * np.clip(visibility[..., 1], 0, 1) * strength, ao)
    base = albedo * diffuse * (1 if gt else ao[..., None]) + specular * ao[..., None]
    if gt:
        specular_correction = (1 - ao[..., None]) * np.maximum(specular - environment[..., :3], 0)
        specular_correction += (environment_visibility - ao)[..., None] * environment[..., :3]
        base += np.where(valid[..., None], specular_correction, 0)
    correction = (reflection[..., :3] - environment[..., :3] * environment_visibility[..., None]) * np.clip(reflection[..., 3:4], 0, 1)
    correction = np.where(valid[..., None], correction, 0)
    depth = read('bound_ps11')[..., 0]
    z = scene[86] / (depth - scene[87])
    layer = np.clip(np.log2(z) * scene[100], 0, 1) * 127
    low, high = np.floor(layer), np.minimum(np.floor(layer) + 1, 127)
    ndc_x, ndc_y = (x + .5) / width * 2 - 1, 1 - (y + .5) / height * 2
    fog = read('bound_ps12')
    samples = []
    for index in (low, high):
        fog_u = ndc_x * .0146484375 + .015625 + (index % 32) * .03125
        fog_v = ndc_y * .123046875 + .125 + np.floor(index / 32) * .25
        samples.append(sample(fog, fog_u, fog_v))
    fraction = (layer - low)[..., None]
    resolved_fog = samples[0] * (1 - fraction) + samples[1] * fraction
    fog_color, transmittance = resolved_fog[..., :3] * scene[101], resolved_fog[..., 3:4]
    enhanced_linear = (base + correction) * transmittance + fog_color
    base_linear = base * transmittance + fog_color
    enhanced_output = encode_srgb(enhanced_linear).astype(np.float16).astype(np.float32)
    base_output = encode_srgb(base_linear).astype(np.float16).astype(np.float32)
    relative_change = np.max(abs(enhanced_linear - base_linear), axis=-1) / np.maximum(np.max(abs(base_linear), axis=-1), 1e-4)
    mismatch = abs(enhanced_output - actual)
    report = {'capture': str(directory), 'model': 'CPU replay of captured 2EA8F13F source, fog, early-curve bypass, sRGB encoding, and FP16 output; not a whole-frame Native SSR comparison',
              'qualified_pixels': int(valid.sum()), 'fog_transmittance': summarize(transmittance[..., 0], valid),
              'encoded_replay_error': summarize(mismatch, valid),
              'encoded_replay_max_channel_error_below_0_001_fraction': float((np.max(mismatch, axis=-1)[valid] < .001).mean()),
              'linear_scene_y': summarize(luminance(base_linear), valid),
              'linear_reflection_change_y': summarize(luminance(correction * transmittance), valid),
              'relative_max_channel_change': summarize(relative_change, valid),
              'relative_change_above_1pct_fraction': float((relative_change[valid] > .01).mean()),
              'relative_change_above_0_1pct_fraction': float((relative_change[valid] > .001).mean()),
              'encoded_FP16_RGB_identical_fraction': float((enhanced_output == base_output).all(-1)[valid].mean())}
    (directory / 'deferred_transfer_analysis.json').write_text(json.dumps(report, indent=2))
    np.save(directory / 'reconstructed_base_linear.npy', base_linear.astype(np.float32))
    np.save(directory / 'reflection_change_linear.npy', (correction * transmittance).astype(np.float32))
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
