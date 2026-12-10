"""Turns a probe screenshot (<path>.bin and <path>.json, the raw back buffer) into <path>.png for viewing:
python -I screenshot.py <path> [--full]. HDR back buffers (scRGB float, HDR10 PQ) are scaled so 203 nits is 1.0,
given a neutral per-channel curve (x / sqrt(1 + x^2)) and sRGB-encoded. Frames wider than 2560 are halved unless
--full is given. Prints the size, format and the PNG path."""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

PAPER_WHITE_NITS = 203.0
BT2020_TO_BT709 = np.array([[1.6605, -0.5876, -0.0728], [-0.1246, 1.1329, -0.0083], [-0.0182, -0.1006, 1.1187]], np.float32)


def srgb_encode(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * linear ** (1.0 / 2.4) - 0.055)


def pq_to_nits(encoded):
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    p = encoded ** (1.0 / m2)
    return 10000.0 * (np.maximum(p - c1, 0.0) / (c2 - c3 * p)) ** (1.0 / m1)


def to_display(raw, meta):
    width, height, fmt, space = meta["width"], meta["height"], meta["format"], meta["color_space"]
    if fmt in (28, 29, 87, 91):  # RGBA8 / BGRA8, UNORM or sRGB
        image = raw[: width * height * 4].reshape(height, width, 4)
        return image[..., [2, 1, 0]] if fmt in (87, 91) else image[..., :3]
    if fmt == 10:  # R16G16B16A16_FLOAT, scRGB: linear BT.709, 1.0 = 80 nits
        nits = raw.view(np.float16)[: width * height * 4].reshape(height, width, 4)[..., :3].astype(np.float32) * 80.0
    elif fmt == 24:  # R10G10B10A2_UNORM
        packed = raw.view(np.uint32)[: width * height].reshape(height, width)
        encoded = np.stack([(packed >> shift) & 0x3FF for shift in (0, 10, 20)], -1).astype(np.float32) / 1023.0
        if space != 3:  # not HDR10: treat as sRGB-encoded SDR
            return (encoded * 255.0 + 0.5).astype(np.uint8)
        nits = pq_to_nits(encoded) @ BT2020_TO_BT709.T
    else:
        raise SystemExit(f"unsupported back buffer format {fmt}")
    x = np.maximum(np.nan_to_num(nits / PAPER_WHITE_NITS), 0.0)
    return (srgb_encode(x / np.sqrt(1.0 + x * x)) * 255.0 + 0.5).astype(np.uint8)


def main():
    path = Path(sys.argv[1])
    meta = json.loads(path.with_suffix(".json").read_text(encoding="utf8"))
    image = Image.fromarray(np.ascontiguousarray(to_display(np.fromfile(path.with_suffix(".bin"), np.uint8), meta)))
    if image.width > 2560 and "--full" not in sys.argv:
        image = image.resize((image.width // 2, image.height // 2), Image.Resampling.BOX)
    image.save(path.with_suffix(".png"))
    print(f"{meta['width']}x{meta['height']} format {meta['format']} color space {meta['color_space']} -> {path.with_suffix('.png')}")


if __name__ == "__main__":
    main()
