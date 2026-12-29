"""Compares two or more MGSV probe captures (.npy linear HDR or .png) and emits
comparison.json plus amplified RGB diff and luminance heatmap PNGs.

Usage:
  python -I compare_captures.py --out <dir> <labelA>=<pathA> <labelB>=<pathB> [...]
  python -I compare_captures.py --out <dir> <pathA> <pathB>
"""
import argparse
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image


def load_image(raw_path):
    path = Path(raw_path)
    npy_path = path.with_suffix(".npy")
    if path.suffix.lower() == ".npy" and path.exists():
        return np.load(path).astype(np.float32), str(path)
    if npy_path.exists():
        return np.load(npy_path).astype(np.float32), str(npy_path)
    png_path = path if path.suffix.lower() == ".png" else path.with_suffix(".png")
    if not png_path.exists():
        raise FileNotFoundError(f"Capture not found: {raw_path}")
    return np.asarray(Image.open(png_path).convert("RGB"), dtype=np.float32) / 255.0, str(png_path)


def luma(rgb):
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def heatmap_rgb(delta, scale):
    norm = np.clip(delta / max(scale, 1e-6), 0.0, 1.0)
    r = np.clip(norm * 2.0, 0.0, 1.0)
    g = np.clip(1.0 - np.abs(norm - 0.5) * 2.0, 0.0, 1.0)
    b = np.clip(1.0 - norm * 2.0, 0.0, 1.0)
    return (np.stack([r, g, b], axis=-1) * 255.0 + 0.5).astype(np.uint8)


def compare_pair(label_a, img_a, label_b, img_b, out_dir):
    if img_a.shape != img_b.shape:
        raise ValueError(f"Shape mismatch: {label_a} {img_a.shape} vs {label_b} {img_b.shape}")
    nan_a, inf_a, neg_a = int(np.isnan(img_a).sum()), int(np.isinf(img_a).sum()), int((img_a < 0).sum())
    nan_b, inf_b, neg_b = int(np.isnan(img_b).sum()), int(np.isinf(img_b).sum()), int((img_b < 0).sum())
    a = np.nan_to_num(img_a, nan=0.0, posinf=0.0, neginf=0.0)
    b = np.nan_to_num(img_b, nan=0.0, posinf=0.0, neginf=0.0)
    diff = np.abs(b - a)
    la, lb = luma(a), luma(b)
    dl = np.abs(lb - la)
    mse = float(np.mean((b - a) ** 2))
    rmse = math.sqrt(mse)
    peak = max(float(np.max(a)), float(np.max(b)), 1.0)
    psnr = float("inf") if mse == 0.0 else 20.0 * math.log10(peak / rmse)
    mean_la, mean_lb = float(np.mean(la)), float(np.mean(lb))

    p99_abs = float(np.percentile(diff, 99))
    diff_png = out_dir / f"diff_{label_a}_vs_{label_b}.png"
    heat_png = out_dir / f"heat_{label_a}_vs_{label_b}.png"
    Image.fromarray((np.clip(diff * 4.0, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)).save(diff_png)
    Image.fromarray(heatmap_rgb(dl, max(float(np.percentile(dl, 99)), 1e-4))).save(heat_png)

    return {
        "a": label_a,
        "b": label_b,
        "mean_abs_diff": float(np.mean(diff)),
        "p50_abs_diff": float(np.percentile(diff, 50)),
        "p95_abs_diff": float(np.percentile(diff, 95)),
        "p99_abs_diff": p99_abs,
        "max_abs_diff": float(np.max(diff)),
        "rmse": rmse,
        "psnr_db": psnr if math.isfinite(psnr) else None,
        "mean_luma_a": mean_la,
        "mean_luma_b": mean_lb,
        "luma_ratio_b_over_a": (mean_lb / mean_la) if abs(mean_la) > 1e-9 else None,
        "p99_luma_a": float(np.percentile(la, 99)),
        "p99_luma_b": float(np.percentile(lb, 99)),
        "nan_count_a": nan_a,
        "nan_count_b": nan_b,
        "inf_count_a": inf_a,
        "inf_count_b": inf_b,
        "negative_count_a": neg_a,
        "negative_count_b": neg_b,
        "diff_png": str(diff_png),
        "heat_png": str(heat_png),
    }


def main():
    parser = argparse.ArgumentParser(description="Compare MGSV probe captures.")
    parser.add_argument("--out", required=True, help="Output directory")
    parser.add_argument("captures", nargs="+", help="Capture specs: <label>=<path> or <path>")
    args = parser.parse_args()
    if len(args.captures) < 2:
        parser.error("Provide at least two captures to compare")

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    loaded = []
    for item in args.captures:
        if "=" in item:
            label, raw_path = item.split("=", 1)
        else:
            raw_path = item
            label = Path(raw_path).stem
        img, resolved = load_image(raw_path)
        loaded.append((label, img, resolved))

    base_label, base_img, base_path = loaded[0]
    results = []
    for label, img, resolved in loaded[1:]:
        entry = compare_pair(base_label, base_img, label, img, out_dir)
        entry["path_a"] = base_path
        entry["path_b"] = resolved
        results.append(entry)

    report_path = out_dir / "comparison.json"
    report_path.write_text(json.dumps({"baseline": base_label, "pairs": results}, indent=2), encoding="utf8")

    print(f"Baseline: {base_label} ({base_path})")
    print(f"{'Pair':<28} {'MeanAbs':>10} {'P99Abs':>10} {'MaxAbs':>10} {'RMSE':>10} {'PSNR':>8} {'LumaRatio':>10}")
    for entry in results:
        psnr = f"{entry['psnr_db']:.2f}" if entry["psnr_db"] is not None else "inf"
        ratio = f"{entry['luma_ratio_b_over_a']:.4f}" if entry["luma_ratio_b_over_a"] is not None else "n/a"
        pair = f"{entry['a']} vs {entry['b']}"
        print(
            f"{pair:<28} {entry['mean_abs_diff']:>10.5f} {entry['p99_abs_diff']:>10.5f} "
            f"{entry['max_abs_diff']:>10.5f} {entry['rmse']:>10.5f} {psnr:>8} {ratio:>10}"
        )
    print(f"Saved: {report_path}")


if __name__ == "__main__":
    main()
