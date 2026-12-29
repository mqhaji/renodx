"""Summarizes a control.ps1 -Action Measure JSON file into a delta table
(summary.json + summary.md) comparing each configuration against the first.

Usage:
  python -I summarize_measure.py <measure_*.json>
"""
import json
import statistics
import sys
from pathlib import Path


def load_json(path_str):
    if not path_str:
        return None
    path = Path(path_str)
    if not path.exists():
        return None
    try:
        return json.loads(path.read_text(encoding="utf8"))
    except Exception:
        return None


def summarize_plugin_timing(path_str):
    data = load_json(path_str)
    if not data:
        return None
    frames = data.get("frames") or []
    frame_ms = [float(f["ms"]) for f in frames if isinstance(f, dict) and "ms" in f]
    plugins = {}
    for key, val in (data.get("plugins") or {}).items():
        if isinstance(val, dict) and "mean_ms" in val:
            plugins[key] = float(val["mean_ms"])
        elif isinstance(val, (int, float)):
            plugins[key] = float(val)
    total_cpu = sum(plugins.values()) if plugins else (float(data["build_mean_ms"]) if "build_mean_ms" in data else None)
    return {
        "mean_ms": statistics.fmean(frame_ms) if frame_ms else data.get("mean_ms"),
        "median_ms": statistics.median(frame_ms) if frame_ms else data.get("median_ms"),
        "cpu_build_ms": total_cpu,
        "plugins": plugins,
    }


def summarize_timeline(path_str):
    data = load_json(path_str)
    if not data:
        return None
    frames = data.get("frames") or []
    frame_ms = [float(f["ms"]) for f in frames if isinstance(f, dict) and "ms" in f]
    handoff_waits = {}
    for frame in frames:
        for handoff in frame.get("handoffs") or []:
            stream = handoff.get("stream", "unknown")
            handoff_waits.setdefault(stream, []).append(float(handoff.get("wait_ms", 0.0)))
    return {
        "mean_ms": statistics.fmean(frame_ms) if frame_ms else None,
        "median_ms": statistics.median(frame_ms) if frame_ms else None,
        "handoff_wait_ms": {k: statistics.fmean(v) for k, v in handoff_waits.items() if v},
    }


def fmt_val(val, delta=False):
    if val is None:
        return "n/a"
    return f"{val:+.3f}" if delta else f"{val:.3f}"


def main():
    if len(sys.argv) < 2:
        raise SystemExit("Usage: python -I summarize_measure.py <measure_*.json>")
    measure_path = Path(sys.argv[1])
    data = json.loads(measure_path.read_text(encoding="utf8"))
    runs = data.get("runs") or []
    if not runs:
        raise SystemExit("No runs found in measurement JSON")

    rows = []
    for run in runs:
        pt = summarize_plugin_timing(run.get("plugin_timing"))
        tl = summarize_timeline(run.get("frame_timeline"))
        d12 = run.get("d3d12_timing") or {}
        recon = d12.get("reconstruction") or {}
        diffuse = d12.get("diffuse") or {}
        recon_total = (recon.get("total") or {}).get("mean_ms") if recon.get("submissions", 0) > 0 else None
        diffuse_total = (diffuse.get("total") or {}).get("mean_ms") if diffuse.get("submissions", 0) > 0 else None
        spans = {}
        for stream_name, stream in (("recon", recon), ("diffuse", diffuse)):
            if stream.get("submissions", 0) > 0:
                for span in stream.get("spans") or []:
                    spans[f"{stream_name}.{span['name']}"] = float(span["mean_ms"])
        rows.append(
            {
                "configuration": run.get("configuration", "?"),
                "frame_mean_ms": (tl["mean_ms"] if tl and tl["mean_ms"] is not None else (pt["mean_ms"] if pt else None)),
                "frame_median_ms": (tl["median_ms"] if tl and tl["median_ms"] is not None else (pt["median_ms"] if pt else None)),
                "cpu_build_ms": pt["cpu_build_ms"] if pt else None,
                "d3d12_recon_ms": float(recon_total) if recon_total is not None else None,
                "d3d12_diffuse_ms": float(diffuse_total) if diffuse_total is not None else None,
                "handoff_wait_ms": tl["handoff_wait_ms"] if tl else {},
                "spans": spans,
                "plugins": pt["plugins"] if pt else {},
            }
        )

    base = rows[0]
    for row in rows:
        def delta(field):
            if row[field] is None or base[field] is None:
                return None
            return row[field] - base[field]

        row["delta_frame_mean_ms"] = delta("frame_mean_ms")
        row["delta_cpu_build_ms"] = delta("cpu_build_ms")
        row["delta_d3d12_recon_ms"] = delta("d3d12_recon_ms")
        row["delta_d3d12_diffuse_ms"] = delta("d3d12_diffuse_ms")
        row["top_span_deltas"] = {}
        for span_key in sorted(set(base["spans"]) | set(row["spans"])):
            d = row["spans"].get(span_key, 0.0) - base["spans"].get(span_key, 0.0)
            if abs(d) >= 0.01:
                row["top_span_deltas"][span_key] = d

    lines = [
        f"# Measurement Summary: {data.get('label', 'unlabeled')}",
        "",
        "| Config | Frame ms | Delta Frame | CPU Build ms | Recon D3D12 ms | Diffuse D3D12 ms | Handoff Wait ms |",
        "|---|---:|---:|---:|---:|---:|---|",
    ]
    for row in rows:
        waits = ", ".join(f"{k}={v:.3f}" for k, v in sorted(row["handoff_wait_ms"].items())) or "n/a"
        lines.append(
            f"| {row['configuration']} | {fmt_val(row['frame_mean_ms'])} | {fmt_val(row['delta_frame_mean_ms'], delta=True)} | "
            f"{fmt_val(row['cpu_build_ms'])} | {fmt_val(row['d3d12_recon_ms'])} | {fmt_val(row['d3d12_diffuse_ms'])} | {waits} |"
        )
    if len(rows) >= 3 and rows[-1]["configuration"] == base["configuration"]:
        drift = rows[-1]["delta_frame_mean_ms"]
        lines.append("")
        lines.append(f"A/B/A drift ({base['configuration']} end - start): {fmt_val(drift, delta=True)} ms")

    summary_json = measure_path.with_name(measure_path.stem + "_summary.json")
    summary_md = measure_path.with_name(measure_path.stem + "_summary.md")
    summary_json.write_text(json.dumps({"source": str(measure_path), "baseline": base["configuration"], "rows": rows}, indent=2), encoding="utf8")
    summary_md.write_text("\n".join(lines) + "\n", encoding="utf8")
    print("\n".join(lines))
    print(f"\nSaved: {summary_md}")


if __name__ == "__main__":
    main()
