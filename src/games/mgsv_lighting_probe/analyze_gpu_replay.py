"""Measure the exact complete-shader GPU replay of a completed pixel capture."""

import argparse
import json
from pathlib import Path

import numpy as np

from analyze_deferred_transfer import decode_srgb
from analyze_reflections import luminance, read_texture, summarize


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    directory = parser.parse_args().capture
    manifest = json.loads((directory / 'manifest.json').read_text())
    replay = json.loads((directory / 'gpu_replay_report.json').read_text())
    if replay['exact_RGB_replay_fraction'] != 1:
        raise ValueError('This report requires exact GPU reproduction of the frozen covered pixels')
    records = {record['role']: record for record in manifest['readbacks']}
    shape = records['target_after']['height'], records['target_after']['width'], 4
    enhanced = np.fromfile(directory / 'gpu_replay_enhanced.f32', '<f4').reshape(shape)
    base = np.fromfile(directory / 'gpu_replay_without_reflection.f32', '<f4').reshape(shape)
    environment = read_texture(directory, records['bound_ps16'])
    reflection = read_texture(directory, records['bound_ps18'])
    valid = environment[..., 3] >= .5
    hits = valid & (reflection[..., 3] > 0)
    unchanged = (enhanced[..., :3] == base[..., :3]).all(-1)
    linear_base = decode_srgb(base[..., :3])
    linear_enhanced = decode_srgb(enhanced[..., :3])
    change = linear_enhanced - linear_base
    relative = np.max(abs(change), -1) / np.maximum(np.max(abs(linear_base), -1), 1e-4)
    report = {**replay,
              'scope': 'New reflection correction at the captured deferred draw; not a whole-frame comparison against the old late SSR chain',
              'hit_support_fraction_of_covered': float(hits[valid].mean()),
              'RGB_unchanged_among_positive_confidence_pixels': float(unchanged[hits].mean()),
              'relative_decoded_scene_change': summarize(relative, valid),
              'changed_more_than_1pct_fraction': float((relative[valid] > .01).mean()),
              'changed_more_than_0_1pct_fraction': float((relative[valid] > .001).mean()),
              'mean_absolute_decoded_luminance_change': float(abs(luminance(change))[valid].mean()),
              'mean_decoded_scene_luminance': float(luminance(linear_base)[valid].mean())}
    (directory / 'gpu_replay_analysis.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
