#!/usr/bin/env python3
"""Build labeled multi-column comparison sheets (e.g., Off / Enhanced, or Off / Enhanced before / Enhanced now)."""

import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


def parse_tile_size(value: str) -> tuple[int, int]:
  parts = value.lower().split("x")
  if len(parts) != 2:
    raise argparse.ArgumentTypeError(f"Expected WxH tile size, got: {value}")
  w, h = int(parts[0]), int(parts[1])
  if w <= 0 or h <= 0:
    raise argparse.ArgumentTypeError(f"Tile size must be positive, got: {value}")
  return w, h


def load_font(size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
  for name in ("arial.ttf", "DejaVuSans.ttf"):
    try:
      return ImageFont.truetype(name, size)
    except OSError:
      continue
  return ImageFont.load_default()


def main() -> None:
  parser = argparse.ArgumentParser(
      description="Create a labeled multi-column comparison sheet JPEG."
  )
  parser.add_argument("--out", required=True, help="Output JPEG path.")
  parser.add_argument(
      "--labels",
      nargs="+",
      default=["Off", "Enhanced before", "Enhanced now"],
      help="Column labels (2 or more, matching the number of images per --row).",
  )
  parser.add_argument(
      "--tile-size",
      type=parse_tile_size,
      default=(1280, 720),
      help="Per-tile dimensions as WxH (default: 1280x720).",
  )
  parser.add_argument(
      "--quality",
      type=int,
      default=92,
      help="JPEG quality (default: 92).",
  )
  parser.add_argument(
      "--row",
      action="append",
      required=True,
      help='Row spec: "Row Title|img1.png|img2.png[|img3.png...]".',
  )
  args = parser.parse_args()

  num_cols = len(args.labels)
  if num_cols < 2:
    raise SystemExit("Expected at least 2 column labels.")
  expected_fields = num_cols + 1

  tile_w, tile_h = args.tile_size
  font = load_font(28)

  rows: list[tuple[str, list[Path]]] = []
  for spec in args.row:
    parts = spec.split("|")
    if len(parts) != expected_fields:
      raise SystemExit(
          f"Invalid --row (expected {expected_fields} '|' fields for {num_cols} columns): {spec}"
      )
    title = parts[0].strip()
    paths = [Path(p.strip()) for p in parts[1:]]
    for p in paths:
      if not p.is_file():
        raise SystemExit(f"Missing image: {p}")
    rows.append((title, paths))

  sheet = Image.new("RGB", (tile_w * num_cols, tile_h * len(rows)))
  for y, (title, paths) in enumerate(rows):
    for x, (path, col_label) in enumerate(zip(paths, args.labels)):
      with Image.open(path) as raw:
        im = raw.convert("RGB").resize((tile_w, tile_h), Image.Resampling.LANCZOS)
      draw = ImageDraw.Draw(im)
      banner = f"{title} — {col_label}" if title else col_label
      text_w = draw.textlength(banner, font=font)
      draw.rectangle((0, 0, int(text_w) + 18, 42), fill=(0, 0, 0))
      draw.text((9, 5), banner, fill=(255, 255, 255), font=font)
      sheet.paste(im, (x * tile_w, y * tile_h))

  out_path = Path(args.out)
  out_path.parent.mkdir(parents=True, exist_ok=True)
  sheet.save(out_path, quality=args.quality)
  print(f"Saved {out_path} ({sheet.width}x{sheet.height}, {len(rows)} rows)")


if __name__ == "__main__":
  main()
