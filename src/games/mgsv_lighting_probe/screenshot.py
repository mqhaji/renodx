"""Converts probe screenshots (<path>.bin + <path>.json) or D3D12 captures
(--d3d12-manifest <manifest.json>) to viewable PNGs and optional linear float32 .npy:

  python -I screenshot.py <path> [--full] [--keep-raw] [--npy] [--exposure <ev>]
  python -I screenshot.py --d3d12-manifest <manifest.json> [--full] [--npy] [--exposure <ev>]

HDR back buffers (scRGB float, HDR10 PQ) scale 203 nits to 1.0, apply x / sqrt(1 + x^2),
and sRGB-encode. Pre-tonemap captures (`pre_tonemap: true`, `t0` at `Tonemap_0xE04D1471` /
`Tonemap_1DLUT_0xC0C26E46`) are extended sRGB-encoded and are decoded to linear BT.709 before
`.npy` export, stats, and preview tonemapping. D3D12 compute intermediates remain linear.
Frames wider than 2560 are halved unless --full is given.
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

PAPER_WHITE_NITS = 203.0
BT2020_TO_BT709 = np.array(
    [[1.6605, -0.5876, -0.0728], [-0.1246, 1.1329, -0.0083], [-0.0182, -0.1006, 1.1187]],
    np.float32,
)


def srgb_encode(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * linear ** (1.0 / 2.4) - 0.055)


def srgb_decode_safe(encoded):
    x = encoded.astype(np.float32, copy=False)
    a = np.abs(x)
    high = np.power(np.maximum((a + 0.055) / 1.055, 0.0), 2.4)
    lin = np.where(a <= 0.04045, a / 12.92, high)
    return (np.sign(x) * lin).astype(np.float32)


def pq_to_nits(encoded):
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    p = encoded ** (1.0 / m2)
    return 10000.0 * (np.maximum(p - c1, 0.0) / (c2 - c3 * p)) ** (1.0 / m1)


def decode_r11g11b10_float(packed):
    def decode_f(bits, exp_bits, mant_bits):
        max_exp = (1 << exp_bits) - 1
        bias = (1 << (exp_bits - 1)) - 1
        exp = (bits >> mant_bits) & max_exp
        mant = bits & ((1 << mant_bits) - 1)
        out = np.zeros(bits.shape, dtype=np.float32)
        sub = (exp == 0) & (mant != 0)
        norm = (exp > 0) & (exp < max_exp)
        inf_nan = exp == max_exp
        out[sub] = (mant[sub].astype(np.float32) / float(1 << mant_bits)) * (2.0 ** (1 - bias))
        out[norm] = (1.0 + mant[norm].astype(np.float32) / float(1 << mant_bits)) * (
            2.0 ** (exp[norm].astype(np.int32) - bias)
        )
        out[inf_nan] = np.where(mant[inf_nan] == 0, np.inf, np.nan)
        return out

    r = decode_f(packed & 0x7FF, 5, 6)
    g = decode_f((packed >> 11) & 0x7FF, 5, 6)
    b = decode_f((packed >> 22) & 0x3FF, 5, 5)
    return np.stack([r, g, b], axis=-1)


def decode_linear_rgb(raw, width, height, fmt):
    """Returns (linear_rgb_float32, already_display_encoded_bool)."""
    if fmt in (28, 29, 87, 91):  # R8G8B8A8 / B8G8R8A8 UNORM / sRGB
        image = raw[: width * height * 4].reshape(height, width, 4)
        rgb = image[..., [2, 1, 0]] if fmt in (87, 91) else image[..., :3]
        return rgb.astype(np.float32) / 255.0, True
    if fmt == 10:  # R16G16B16A16_FLOAT
        return raw.view(np.float16)[: width * height * 4].reshape(height, width, 4)[..., :3].astype(np.float32), False
    if fmt == 2:  # R32G32B32A32_FLOAT
        return raw.view(np.float32)[: width * height * 4].reshape(height, width, 4)[..., :3].copy(), False
    if fmt == 26:  # R11G11B10_FLOAT
        packed = raw.view(np.uint32)[: width * height].reshape(height, width)
        return decode_r11g11b10_float(packed), False
    if fmt == 34:  # R16G16_FLOAT
        rg = raw.view(np.float16)[: width * height * 2].reshape(height, width, 2).astype(np.float32)
        return np.concatenate([rg, np.zeros((height, width, 1), dtype=np.float32)], axis=-1), False
    if fmt == 41:  # R32_FLOAT
        r = raw.view(np.float32)[: width * height].reshape(height, width, 1).copy()
        return np.repeat(r, 3, axis=-1), False
    if fmt == 24:  # R10G10B10A2_UNORM
        packed = raw.view(np.uint32)[: width * height].reshape(height, width)
        return np.stack([(packed >> shift) & 0x3FF for shift in (0, 10, 20)], axis=-1).astype(np.float32) / 1023.0, False
    raise ValueError(f"unsupported texture format {fmt}")


def tonemap_to_u8(linear, exposure_ev=0.0):
    gain = float(2.0 ** exposure_ev)
    x = np.maximum(np.nan_to_num(linear * gain, nan=0.0, posinf=65504.0, neginf=0.0), 0.0)
    return (srgb_encode(x / np.sqrt(1.0 + x * x)) * 255.0 + 0.5).astype(np.uint8)


def print_stats(label, rgb):
    finite = rgb[np.isfinite(rgb)]
    nan_count = int(np.isnan(rgb).sum())
    inf_count = int(np.isinf(rgb).sum())
    if finite.size == 0:
        print(f"{label}: no finite pixels (nan={nan_count}, inf={inf_count})")
        return
    p99 = float(np.percentile(finite, 99))
    print(
        f"{label}: min={float(finite.min()):.5g} mean={float(finite.mean()):.5g} "
        f"p99={p99:.5g} max={float(finite.max()):.5g} nan={nan_count} inf={inf_count}"
    )


def save_png(rgb_u8, out_path, full=False):
    image = Image.fromarray(np.ascontiguousarray(rgb_u8))
    if image.width > 2560 and not full:
        image = image.resize((image.width // 2, image.height // 2), Image.Resampling.BOX)
    image.save(out_path)


def convert_screenshot(path, full=False, save_npy=False, exposure_ev=0.0):
    meta = json.loads(path.with_suffix(".json").read_text(encoding="utf8"))
    raw = np.fromfile(path.with_suffix(".bin"), np.uint8)
    width, height, fmt, space = meta["width"], meta["height"], meta["format"], meta.get("color_space", 0)
    pre_tonemap = bool(meta.get("pre_tonemap", False))
    source = meta.get("source")
    source_tag = f" [{source}]" if source else ""

    if pre_tonemap:
        encoded, is_u8_like = decode_linear_rgb(raw, width, height, fmt)
        linear = srgb_decode_safe(encoded)
        if save_npy:
            np.save(path.with_suffix(".npy"), linear)
        rgb_u8 = (np.clip(encoded, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8) if is_u8_like else tonemap_to_u8(linear, exposure_ev)
        save_png(rgb_u8, path.with_suffix(".png"), full=full)
        print_stats(f"{path.name} (pre-tonemap {width}x{height} fmt={fmt}){source_tag}", linear)
        return

    if fmt in (28, 29, 87, 91):
        image = raw[: width * height * 4].reshape(height, width, 4)
        rgb_u8 = image[..., [2, 1, 0]] if fmt in (87, 91) else image[..., :3]
        if save_npy:
            np.save(path.with_suffix(".npy"), rgb_u8.astype(np.float32) / 255.0)
        save_png(rgb_u8, path.with_suffix(".png"), full=full)
        print(f"{width}x{height} format {fmt} color space {space}{source_tag} -> {path.with_suffix('.png')}")
        return

    if fmt == 10:  # scRGB float: linear BT.709, 1.0 = 80 nits
        nits = raw.view(np.float16)[: width * height * 4].reshape(height, width, 4)[..., :3].astype(np.float32) * 80.0
        linear = nits / PAPER_WHITE_NITS
    elif fmt == 24:  # R10G10B10A2_UNORM
        packed = raw.view(np.uint32)[: width * height].reshape(height, width)
        encoded = np.stack([(packed >> shift) & 0x3FF for shift in (0, 10, 20)], -1).astype(np.float32) / 1023.0
        if space != 3:
            rgb_u8 = (encoded * 255.0 + 0.5).astype(np.uint8)
            if save_npy:
                np.save(path.with_suffix(".npy"), encoded)
            save_png(rgb_u8, path.with_suffix(".png"), full=full)
            print(f"{width}x{height} format {fmt} color space {space}{source_tag} -> {path.with_suffix('.png')}")
            return
        linear = (pq_to_nits(encoded) @ BT2020_TO_BT709.T) / PAPER_WHITE_NITS
    else:
        raise SystemExit(f"unsupported back buffer format {fmt}")

    if save_npy:
        np.save(path.with_suffix(".npy"), linear)
    save_png(tonemap_to_u8(linear, exposure_ev), path.with_suffix(".png"), full=full)
    print(f"{width}x{height} format {fmt} color space {space}{source_tag} -> {path.with_suffix('.png')}")


def convert_d3d12_manifest(manifest_path, full=False, save_npy=False, exposure_ev=0.0):
    manifest = json.loads(manifest_path.read_text(encoding="utf8"))
    base_dir = manifest_path.parent
    for entry in manifest.get("resources", []):
        bin_path = base_dir / entry["file"]
        if not bin_path.exists():
            print(f"missing {bin_path}")
            continue
        if entry.get("dimension") != 3:  # D3D12_RESOURCE_DIMENSION_TEXTURE2D
            print(f"{entry['name']}: buffer ({entry.get('byte_size', 0)} bytes) -> {bin_path}")
            continue
        width = int(entry["width"])
        height = int(entry["height"])
        fmt = int(entry["format"])
        raw = np.fromfile(bin_path, np.uint8)
        try:
            linear, is_u8_like = decode_linear_rgb(raw, width, height, fmt)
        except ValueError as err:
            print(f"{entry['name']}: skipped ({err})")
            continue
        if save_npy:
            np.save(bin_path.with_suffix(".npy"), linear)
        if fmt == 34:  # Motion vector RG16F: map [-0.05, 0.05] to [0, 1] for viewing
            vis = np.clip(np.nan_to_num(linear) * 10.0 + 0.5, 0.0, 1.0)
            rgb_u8 = (vis * 255.0 + 0.5).astype(np.uint8)
        elif fmt == 41:  # Depth R32F: normalize finite range
            finite = linear[np.isfinite(linear)]
            if finite.size > 0 and float(finite.max() - finite.min()) > 1e-8:
                vis = np.clip((np.nan_to_num(linear) - float(finite.min())) / float(finite.max() - finite.min()), 0.0, 1.0)
            else:
                vis = np.zeros_like(linear)
            rgb_u8 = (vis * 255.0 + 0.5).astype(np.uint8)
        elif is_u8_like:
            rgb_u8 = (np.clip(linear, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
        else:
            rgb_u8 = tonemap_to_u8(linear, exposure_ev)
        out_png = bin_path.with_suffix(".png")
        save_png(rgb_u8, out_png, full=full)
        print_stats(f"{entry['name']} ({width}x{height} fmt={fmt} -> {out_png.name})", linear)


def main():
    parser = argparse.ArgumentParser(description="Convert MGSV probe screenshots or D3D12 captures to PNG/NPY.")
    parser.add_argument("path", nargs="?", help="Capture path without extension (.bin/.json)")
    parser.add_argument("--d3d12-manifest", help="Path to a D3D12 capture manifest.json")
    parser.add_argument("--full", action="store_true", help="Do not downscale images wider than 2560px")
    parser.add_argument("--keep-raw", action="store_true", help="Retain raw .bin/.json files (used by caller)")
    parser.add_argument("--npy", action="store_true", help="Also write float32 RGB array as .npy")
    parser.add_argument("--exposure", type=float, default=0.0, help="Exposure offset in EV for linear preview")
    args = parser.parse_args()

    if args.d3d12_manifest:
        convert_d3d12_manifest(Path(args.d3d12_manifest), full=args.full, save_npy=args.npy, exposure_ev=args.exposure)
        return
    if not args.path:
        parser.error("Provide <path> or --d3d12-manifest <manifest.json>")
    convert_screenshot(Path(args.path), full=args.full, save_npy=args.npy, exposure_ev=args.exposure)


if __name__ == "__main__":
    main()
