"""Analyze a completed local probe capture; never opens or changes the game."""

import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np
from PIL import Image


def normalize(value):
    length = np.sqrt(np.sum(value * value, axis=-1, keepdims=True))
    return value / np.maximum(length, np.float32(1e-20))


def decode_normal(encoded):
    xy = encoded[..., :2] * np.float32(2) - np.float32(1)
    z = np.float32(2) * encoded[..., 2] ** 2 - np.float32(1)
    w = np.float32(1) - z * z
    tangent = xy * (w / np.sqrt(w * np.sum(xy * xy, axis=-1) + np.float32(1e-7)))[..., None]
    return normalize(np.concatenate((tangent, z[..., None]), axis=-1))


def smoothstep(lower, upper, value):
    t = np.clip((value - lower) / np.maximum(upper - lower, np.float32(1e-20)), 0, 1)
    return t * t * (3 - 2 * t)


def valid_masses(value):
    return (np.isfinite(value).all(axis=-1) & (value[..., 3] >= 0) & (value[..., 3] <= 1)
            & (value[..., 0] >= 0) & (value[..., 1] >= value[..., 0])
            & (value[..., 2] >= 0) & (value[..., 2] <= 1))


def lobe_parameters(roughness):
    height = np.maximum(1 - np.exp2(np.float32(-3.321928094887362) * roughness ** 4), np.float32(1 - np.cos(.05)))
    half_cosine = np.sqrt(1 - .5 * height)
    quarter_cosine = np.sqrt(.5 + .5 * half_cosine)
    return (2 * half_cosine - 1) * quarter_cosine, quarter_cosine, np.log2(height)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', nargs='?', type=Path, help='Capture directory; defaults to the latest completed local capture.')
    parser.add_argument('--surface-sides', action='store_true', help='Analyze shaders with the November 6 specular-facing correction; omit for earlier captures.')
    args = parser.parse_args()
    base = Path(__file__).resolve().parents[3] / 'build/analysis/mgsv/mgsv-specular-probe'
    manifests = list(base.glob('capture_*/manifest.json'))
    if args.capture is None and not manifests:
        parser.error('No completed probe capture exists yet.')
    directory = args.capture or max(manifests, key=lambda item: item.stat().st_mtime).parent
    manifest = json.loads((directory / 'manifest.json').read_text())
    if not manifest.get('gpu_complete') or not manifest.get('immediate_context'):
        raise ValueError('Capture has no immediate-context GPU completion proof.')
    stages = manifest['stages']
    if not stages or stages[0]['name'] != 'trace' or stages[-1]['name'] != 'apply':
        raise ValueError('Capture does not contain a complete trace-to-application chain.')
    records = {(item['stage'], item['role']): item for item in manifest['readbacks']}
    report = {'capture': str(directory), 'gpu_complete': True, 'stages': [], 'interpretation': 'Facing checks and resolve are CPU approximations of captured shader inputs. Counts near floating-point thresholds may differ from GPU arithmetic.'}
    report['specular_surface_sides'] = args.surface_sides
    arrays = {}

    def read(stage, role):
        key = stage, role
        if key in arrays:
            return arrays[key]
        meta = records[key]
        raw = (directory / meta['file']).read_bytes()
        if meta['kind'] == 'buffer':
            arrays[key] = raw
            return raw
        width, height = meta['width'], meta['height']
        fmt = meta['storage_format']
        if fmt in (9, 10):
            value = np.frombuffer(raw, '<f2').reshape(height, width, 4).astype(np.float32)
        elif fmt == 34:
            value = np.frombuffer(raw, '<f2').reshape(height, width, 2).astype(np.float32)
        elif fmt in (19, 39, 41):
            stride = meta['row_bytes'] // width
            value = np.ndarray((height, width, 1), '<f4', raw, strides=(meta['row_bytes'], stride, 4)).copy()
        elif fmt in (27, 28, 87, 90):
            value = np.frombuffer(raw, np.uint8).reshape(height, width, 4).astype(np.float32) / np.float32(255)
            if fmt in (87, 90):
                value = value[..., [2, 1, 0, 3]]
        else:
            raise ValueError(f'Unsupported format {fmt} in {meta["name"]}')
        arrays[key] = value
        return value

    def settings(stage):
        meta = records[stage, 'settings']
        raw = read(stage, 'settings')
        offset = meta['first_constant'] * 16
        return {key: struct.unpack_from('<f', raw, offset + position)[0]
                for key, position in manifest['settings_offsets'].items()}

    def geometry(stage):
        meta = records[stage, 'geometry']
        raw = read(stage, 'geometry')
        offset = meta['first_constant'] * 16
        width, height = struct.unpack_from('<II', raw, offset)
        camera = np.array(struct.unpack_from('<2f', raw, offset + 24), np.float32)
        projection = np.array(struct.unpack_from('<4f', raw, offset + 32), np.float32)
        return width, height, camera, projection

    def position(pixel, depth, contract):
        width, height, camera, projection = contract
        z = projection[2] / np.maximum(depth - projection[3], np.float32(1e-6))
        ndc = pixel / np.array((width, height), np.float32) * 2 - 1
        xy = (ndc * np.array((1, -1), np.float32) - camera) * projection[:2] * z[..., None]
        return np.concatenate((xy, z[..., None]), axis=-1)

    def save(name, value):
        value = np.nan_to_num(value, nan=0, posinf=1, neginf=0)
        Image.fromarray(np.uint8(np.clip(value, 0, 1) * 255)).save(directory / (name + '.png'))

    for index, stage in enumerate(stages):
        output = read(index, 'specular')
        if output.shape[-1] == 4:
            valid = valid_masses(output)
            positive = valid & (output[..., 1] > 1e-7)
            visibility = np.divide(output[..., 0], output[..., 1], out=np.zeros_like(output[..., 0]), where=positive)
            support = output[..., 3]
        else:
            valid = np.isfinite(output).all(axis=-1)
            visibility, support = output[..., 0], output[..., 1]
        preview = np.repeat(visibility[..., None], 3, axis=-1)
        preview[~valid] = (1, 0, 1)
        save(f'{index}_{stage["name"]}_visibility', preview)
        save(f'{index}_{stage["name"]}_support', np.repeat(np.clip(support, 0, 1)[..., None], 3, axis=-1))
        report['stages'].append({'index': index, 'name': stage['name'], 'settings': settings(index),
                                 'pixels': int(valid.size), 'valid_pixels': int(valid.sum()),
                                 'positive_support_pixels': int((valid & (support > 0)).sum()),
                                 'specular_edge_matches': stage.get('specular_edge_matches')})

    contract = geometry(0)
    width, height, _, _ = contract
    config = settings(0)
    raw = read(0, 'specular')
    scale = max(config['gt_resolution_divisor'], 1)
    y, x = np.indices(raw.shape[:2], dtype=np.float32)
    pixels = np.floor((np.stack((x, y), -1) + .5) * scale).astype(np.int32)
    pixels = np.minimum(pixels, (width - 1, height - 1))
    source_depth = read(0, 'depth')[..., 0]
    source_normal = read(0, 'normal')
    source_material = read(0, 'material')
    source_environment = read(0, 'environment')
    report['trace_settings'] = config
    matching = all(value.shape[:2] == (height, width) for value in (source_depth, source_normal, source_material, source_environment))
    report['full_resolution_inputs_match'] = matching
    if matching:
        qx, qy = pixels[..., 0], pixels[..., 1]
        depth = source_depth[qy, qx]
        normal = decode_normal(source_normal[qy, qx, :3])
        environment = source_environment[qy, qx]
        roughness = source_material[qy, qx, 0]
        surface = position(pixels.astype(np.float32), depth, contract)
        view = normalize(-surface)
        dot_view = np.sum(normal * view, axis=-1)
        folded = normal - 2 * np.minimum(dot_view, 0)[..., None] * view
        offset = np.minimum(max(config['gt_surface_offset'], 0), .5 * np.maximum(np.sum(folded * -surface, axis=-1), 0))
        biased_view = normalize(-(surface + folded * offset[..., None]))
        native_view = normalize(-position(pixels.astype(np.float32) + .5, depth, contract))
        geometry_valid = (depth > 0) & (surface[..., 2] > 0) & (surface[..., 2] < 1e6) & np.isfinite(normal).all(axis=-1)
        flags = {'invalid_geometry': ~geometry_valid,
                 'missing_environment': (environment[..., 3] <= .5) | ~np.isfinite(environment).all(axis=-1),
                 'invalid_roughness': ~np.isfinite(roughness) | (roughness < 0) | (roughness > 1),
                 'native_normal_backfacing': np.sum(normal * native_view, axis=-1) <= 0,
                 'native_normal_behind_biased_view': np.sum(normal * biased_view, axis=-1) <= 0,
                 'diffuse_normal_was_folded': np.sum(normal * folded, axis=-1) <= .99999}
        if args.surface_sides:
            side = np.where(np.sum(normal * native_view, axis=-1) < 0, -1, 1)
            flags['native_normal_backfacing'] = np.zeros_like(geometry_valid)
            flags['native_normal_behind_biased_view'] = np.sum(normal * side[..., None] * biased_view, axis=-1) <= 0
            flags['diffuse_normal_was_folded'] = np.zeros_like(geometry_valid)
        reasons = np.zeros(depth.shape, np.uint8)
        palette = np.array(((0, 1, 0), (1, 1, 0), (1, 0, 1), (1, .5, 0), (0, .25, 1), (0, 1, 1), (.6, 0, .8), (1, 0, 0)), np.float32)
        for code, flag in enumerate(flags.values(), 1):
            reasons[(reasons == 0) & flag] = code
        reasons[(reasons == 0) & ~valid_masses(raw)] = 7
        save('trace_rejection_reasons', palette[reasons])
        report['trace_rejections_overlapping'] = {key: int(value.sum()) for key, value in flags.items()}
        predicted_missing = np.logical_or.reduce(list(flags.values()))
        report['trace_rejection_comparison'] = {'predicted_missing': int(predicted_missing.sum()), 'actual_missing': int((~valid_masses(raw)).sum()), 'mismatched_pixels': int((predicted_missing != ~valid_masses(raw)).sum())}
        report['trace_reason_legend'] = ['accepted inputs', *flags, 'raw missing despite accepted inputs']
        report['trace_reasons_exclusive'] = {name: int((reasons == code).sum()) for code, name in enumerate(report['trace_reason_legend'])}
        env_rgb = np.maximum(source_environment[..., :3], 0)
        save('environment_preview', env_rgb / (1 + env_rgb))
        save('environment_capture_validity', np.repeat((source_environment[..., 3] > .5)[..., None], 3, axis=-1))
        save('native_roughness', np.repeat(source_material[..., :1], 3, axis=-1))
        report['environment_rgb_grayscale_fraction'] = float((np.max(env_rgb, axis=-1) - np.min(env_rgb, axis=-1) < 1e-5).mean())

    app = len(stages) - 1
    app_contract = geometry(app)
    app_config = settings(app)
    app_depth = read(app, 'depth')[..., 0]
    app_encoded_normal = read(app, 'normal')[..., :3]
    app_environment = read(app, 'environment')
    app_material = read(app, 'material')
    if app_config['gt_specular_active'] >= .5 and app_depth.shape == app_environment.shape[:2]:
        y, x = np.indices(app_depth.shape, dtype=np.float32)
        pixel = np.stack((x, y), -1)
        center_position = position(pixel + .5, app_depth, app_contract)
        center_z = center_position[..., 2]
        center_view = normalize(-center_position)
        center_normal = decode_normal(app_encoded_normal)
        center_roughness = app_material[..., 0]
        center_reflection = -center_view + 2 * np.sum(center_view * center_normal, -1)[..., None] * center_normal
        params = lobe_parameters(center_roughness)
        receiver = ((app_depth > 0) & (center_z > 0) & (center_z < 1e6)
                    & np.isfinite(center_normal).all(-1) & (app_environment[..., 3] > .5)
                    & np.isfinite(app_environment).all(-1) & np.isfinite(center_roughness)
                    & (center_roughness >= 0) & (center_roughness <= 1))
        center_side = np.where(np.sum(center_normal * center_view, -1) < 0, -1, 1)
        if not args.surface_sides:
            receiver &= np.sum(center_normal * center_view, -1) > 0
        debug = int(app_config['gt_debug_view'])
        sampled = read(app, 'raw_specular' if debug == 14 else 'temporal_specular' if debug == 15 else 'filtered_specular')
        scale = max(app_config['gt_resolution_divisor'], 1)
        reduced = (pixel + .5) / scale - .5
        grid = np.floor(reduced).astype(np.int32)
        fraction = reduced - grid
        mass_sum = np.zeros((*app_depth.shape, 2), np.float32)
        specular_weight = np.zeros_like(app_depth)
        support_sum = np.zeros_like(app_depth)
        visibility_weight = np.zeros_like(app_depth)
        valid_neighbors = np.zeros_like(app_depth, np.int32)
        for dy in range(2):
            for dx in range(2):
                q = np.clip(grid + (dx, dy), (0, 0), (sampled.shape[1] - 1, sampled.shape[0] - 1))
                full = np.minimum(np.floor((q + .5) * scale).astype(np.int32), (app_depth.shape[1] - 1, app_depth.shape[0] - 1))
                qx, qy = full[..., 0], full[..., 1]
                depth = app_depth[qy, qx]
                point = position(full.astype(np.float32) + .5, depth, app_contract)
                qz = point[..., 2]
                bilinear = (fraction[..., 0] if dx else 1 - fraction[..., 0]) * (fraction[..., 1] if dy else 1 - fraction[..., 1])
                weight = bilinear * np.where(qz > 0, 1 / (1 + 32 * np.abs(qz - center_z) / np.maximum(center_z, 1e-20)), 1)
                visibility_weight += weight
                value = sampled[q[..., 1], q[..., 0]]
                valid = valid_masses(value) & (depth > 0) & (qz > 0) & (qz < 1e6)
                valid_neighbors += valid.astype(np.int32)
                normal = decode_normal(app_encoded_normal[qy, qx])
                view = normalize(-point)
                if args.surface_sides:
                    valid &= np.where(np.sum(normal * view, -1) < 0, -1, 1) == center_side
                reflection = -view + 2 * np.sum(view * normal, -1)[..., None] * normal
                sample_params = lobe_parameters(value[..., 2])
                direction = smoothstep(np.maximum(params[0], sample_params[0]), np.maximum(params[1], sample_params[1]), np.clip(np.sum(center_reflection * reflection, -1), -1, 1))
                area = 1 - smoothstep(np.float32(.321928094887362), np.float32(1), np.abs(params[2] - sample_params[2]))
                weighted = np.where(valid & receiver, weight * np.clip(np.sum(center_normal * normal, -1), 0, 1) ** 16 * direction * area, 0)
                mass_sum += np.where((weighted > 0)[..., None], value[..., :2] * weighted[..., None], 0)
                support_sum += np.where(weighted > 0, value[..., 3] * weighted, 0)
                specular_weight += weighted
        masses = mass_sum / np.maximum(specular_weight[..., None], 1e-4)
        has_mass = masses[..., 1] > 1e-7
        support = np.clip(support_sum / np.maximum(specular_weight, 1e-4), 0, 1) * np.clip(specular_weight / np.maximum(visibility_weight, 1e-4), 0, 1)
        mass_support = 1 - smoothstep(np.float32(.35), np.float32(.75), np.abs(np.log2(np.maximum(masses[..., 1], 1e-20))))
        predicted = np.stack((np.where(has_mass, np.clip(masses[..., 0] / np.maximum(masses[..., 1], 1e-20), 0, 1), 0), np.where(has_mass, support * mass_support, 0)), -1)
        actual = read(app, 'specular')
        error = np.abs(predicted - actual)
        report['application_cpu_comparison'] = {'max_abs': float(np.max(error)), 'mean_abs': float(np.mean(error)), 'pixels_above_0_005': int((np.max(error, -1) > .005).sum())}
        masks = {'receiver_rejected': ~receiver,
                 'no_valid_neighbors': valid_neighbors == 0,
                 'neighbors_rejected_by_normal_or_reflection': specular_weight <= 1e-4,
                 'no_sampled_cone_area': ~has_mass,
                 'zero_sampling_support': support <= 0,
                 'open_area_estimate_rejected': mass_support <= 0}
        reasons = np.zeros(app_depth.shape, np.uint8)
        for code, flag in enumerate(masks.values(), 1):
            reasons[(reasons == 0) & flag] = code
        palette = np.array(((0, 1, 0), (0, .25, 1), (1, 0, 1), (1, .5, 0), (0, 1, 1), (.5, .5, .5), (1, 0, 0)), np.float32)
        save('application_support_reasons', palette[reasons])
        report['application_support_reasons_exclusive'] = {name: int((reasons == code).sum()) for code, name in enumerate(['supported', *masks])}

    # Verify that stage copies froze their contents before later ping-pong writes.
    comparisons = []
    for role in ('raw_specular', 'temporal_specular', 'filtered_specular'):
        target = records[app, role]
        matches = [item for item in manifest['readbacks'] if item['stage'] < app and item['role'] == 'specular' and item['source'] == target['source']]
        if matches:
            producer = matches[-1]
            first = hashlib.sha256((directory / producer['file']).read_bytes()).hexdigest()
            second = hashlib.sha256((directory / target['file']).read_bytes()).hexdigest()
            comparisons.append({'application_role': role, 'producer_stage': producer['stage'], 'sha256_matches': first == second})
    report['producer_application_content_comparisons'] = comparisons
    (directory / 'analysis.json').write_text(json.dumps(report, indent=2))
    print(json.dumps({'capture': str(directory), 'stages': report['stages'], 'trace_reasons': report.get('trace_reasons_exclusive'), 'content_comparisons': comparisons}, indent=2))


if __name__ == '__main__':
    main()
