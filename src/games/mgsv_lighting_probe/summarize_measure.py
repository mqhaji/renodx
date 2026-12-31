"""Summarizes a control.ps1 -Action Measure JSON file into a delta table
(summary.json + summary.md) comparing each configuration against the first.

Supports both the current plugin_scope.hpp `marks` JSON format and legacy
summary dicts, plus FrameTimeline GPU bubbles/handoffs, D3D12Timing GPU/CPU
spans, and opt-in CpuTiming lock/state/hook reports.

Usage:
  python -I summarize_measure.py <measure_*.json>
"""
import json
import math
import statistics
import sys
from collections import defaultdict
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


def percentile(values, p):
    if not values:
        return None
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    rank = (p / 100.0) * (len(ordered) - 1)
    lo = int(math.floor(rank))
    hi = int(math.ceil(rank))
    if lo == hi:
        return ordered[lo]
    frac = rank - lo
    return ordered[lo] * (1.0 - frac) + ordered[hi] * frac


def summarize_stats(values):
    if not values:
        return None
    return {
        "count": len(values),
        "mean": statistics.fmean(values),
        "median": statistics.median(values),
        "p95": percentile(values, 95.0),
        "p99": percentile(values, 99.0),
        "max": max(values),
    }


def summarize_plugin_timing(path_str):
    data = load_json(path_str)
    if not data:
        return None

    marks = data.get("marks")
    if isinstance(marks, list) and marks:
        present_times = []
        stacks = defaultdict(list)
        inclusive = defaultdict(list)
        exclusive = defaultdict(list)
        active_workers = {}
        worker_us = defaultdict(list)

        for mark in marks:
            kind = mark.get("kind")
            t = float(mark.get("time_us", 0.0))
            tid = mark.get("thread", 0)
            name = mark.get("name") or "?"

            if kind == "present":
                present_times.append(t)
                continue

            if kind == "enter":
                stacks[tid].append([name, t, 0.0])
            elif kind == "exit":
                stack = stacks[tid]
                # Match innermost open frame with the same name.
                for idx in range(len(stack) - 1, -1, -1):
                    if stack[idx][0] == name:
                        entry_name, start_t, child_us = stack[idx]
                        del stack[idx:]
                        dur = max(0.0, t - start_t)
                        inclusive[entry_name].append(dur)
                        exclusive[entry_name].append(max(0.0, dur - child_us))
                        if stack:
                            stack[-1][2] += dur
                        break
            elif kind == "worker":
                subject = mark.get("subject", 0)
                active_workers[(tid, subject)] = (name, t)
            elif kind == "end_worker":
                subject = mark.get("subject", 0)
                started = active_workers.pop((tid, subject), None)
                if started is not None:
                    worker_name, start_t = started
                    worker_us[worker_name or "?"].append(max(0.0, t - start_t))

        frame_ms = [
            (present_times[i] - present_times[i - 1]) / 1000.0
            for i in range(1, len(present_times))
            if present_times[i] >= present_times[i - 1]
        ]
        n_frames = len(frame_ms) if frame_ms else max(int(data.get("frames", 0)), 1)

        plugins = {}
        for name, samples in inclusive.items():
            excl = exclusive.get(name, [])
            plugins[name] = {
                "calls": len(samples),
                "mean_us": statistics.fmean(samples),
                "p95_us": percentile(samples, 95.0),
                "max_us": max(samples),
                "excl_mean_us": statistics.fmean(excl) if excl else 0.0,
                "excl_per_frame_us": sum(excl) / n_frames,
            }

        workers = {
            name: {
                "calls": len(samples),
                "mean_us": statistics.fmean(samples),
                "max_us": max(samples),
                "per_frame_us": sum(samples) / n_frames,
            }
            for name, samples in worker_us.items()
        }

        cpu_build_ms = sum(p["excl_per_frame_us"] for p in plugins.values()) / 1000.0
        worker_ms = sum(w["per_frame_us"] for w in workers.values()) / 1000.0
        fstats = summarize_stats(frame_ms)
        return {
            "frames": len(frame_ms),
            "mean_ms": fstats["mean"] if fstats else None,
            "median_ms": fstats["median"] if fstats else None,
            "p95_ms": fstats["p95"] if fstats else None,
            "p99_ms": fstats["p99"] if fstats else None,
            "max_ms": fstats["max"] if fstats else None,
            "cpu_build_ms": cpu_build_ms,
            "worker_cpu_ms": worker_ms,
            "plugins": plugins,
            "workers": workers,
        }

    # Legacy fallback for older pre-summarized JSON formats.
    frames = data.get("frames") or []
    frame_ms = [float(f["ms"]) for f in frames if isinstance(f, dict) and "ms" in f]
    fstats = summarize_stats(frame_ms)
    plugins = {}
    for key, val in (data.get("plugins") or {}).items():
        if isinstance(val, dict) and "mean_ms" in val:
            plugins[key] = {"mean_us": float(val["mean_ms"]) * 1000.0, "excl_per_frame_us": float(val["mean_ms"]) * 1000.0}
        elif isinstance(val, (int, float)):
            plugins[key] = {"mean_us": float(val) * 1000.0, "excl_per_frame_us": float(val) * 1000.0}
    total_cpu = sum(p["excl_per_frame_us"] for p in plugins.values()) / 1000.0 if plugins else (float(data["build_mean_ms"]) if "build_mean_ms" in data else None)
    return {
        "frames": len(frame_ms),
        "mean_ms": fstats["mean"] if fstats else data.get("mean_ms"),
        "median_ms": fstats["median"] if fstats else data.get("median_ms"),
        "p95_ms": fstats["p95"] if fstats else None,
        "p99_ms": fstats["p99"] if fstats else None,
        "max_ms": fstats["max"] if fstats else None,
        "cpu_build_ms": total_cpu,
        "worker_cpu_ms": None,
        "plugins": plugins,
        "workers": {},
    }


def summarize_timeline(path_str):
    data = load_json(path_str)
    if not data:
        return None
    frames = data.get("frames") or []
    gpu_ms = []
    cpu_ms = []
    list_sum_ms = []
    gap_sum_ms = []
    handoff_waits = defaultdict(list)
    handoff_returns = defaultdict(list)

    for frame in frames:
        if not isinstance(frame, dict):
            continue
        if "ms" in frame:
            gpu_ms.append(float(frame["ms"]))
        if "cpu_ms" in frame and float(frame["cpu_ms"]) > 0.0:
            cpu_ms.append(float(frame["cpu_ms"]))
        lists = frame.get("lists") or []
        if lists:
            intervals = sorted(
                ((float(item[0]), float(item[0]) + float(item[1]), float(item[1])) for item in lists if isinstance(item, list) and len(item) >= 2),
                key=lambda x: x[0],
            )
            list_sum_ms.append(sum(item[2] for item in intervals))
            gaps = 0.0
            cursor = intervals[0][1]
            for start, end, _ in intervals[1:]:
                if start > cursor:
                    gaps += start - cursor
                if end > cursor:
                    cursor = end
            gap_sum_ms.append(gaps)
        for handoff in frame.get("handoffs") or []:
            stream = handoff.get("stream", "unknown")
            handoff_waits[stream].append(float(handoff.get("wait_ms", 0.0)))
            handoff_returns[stream].append(float(handoff.get("return_copy_ms", 0.0)))

    gstats = summarize_stats(gpu_ms)
    cstats = summarize_stats(cpu_ms)
    return {
        "frames": len(gpu_ms),
        "mean_ms": gstats["mean"] if gstats else None,
        "median_ms": gstats["median"] if gstats else None,
        "p95_ms": gstats["p95"] if gstats else None,
        "max_ms": gstats["max"] if gstats else None,
        "cpu_mean_ms": cstats["mean"] if cstats else None,
        "list_sum_ms": statistics.fmean(list_sum_ms) if list_sum_ms else None,
        "gap_sum_ms": statistics.fmean(gap_sum_ms) if gap_sum_ms else None,
        "handoff_wait_ms": {k: statistics.fmean(v) for k, v in handoff_waits.items() if v},
        "handoff_return_ms": {k: statistics.fmean(v) for k, v in handoff_returns.items() if v},
    }


def summarize_cpu_timing(cpu_data):
    if not isinstance(cpu_data, dict) or not cpu_data.get("available"):
        return None
    frames = max(int(cpu_data.get("frames", 0)), 1)
    buckets = []
    for item in cpu_data.get("buckets") or []:
        calls = int(item.get("calls", 0))
        if calls == 0:
            continue
        buckets.append(
            {
                "name": item.get("name", "?"),
                "calls": calls,
                "calls_per_frame": calls / frames,
                "contended_calls": int(item.get("contended_calls", 0)),
                "sum_per_frame_us": float(item.get("sum_us", 0.0)) / frames,
                "mean_us": float(item.get("mean_us", 0.0)),
                "max_us": float(item.get("max_us", 0.0)),
            }
        )
    return {
        "frames": int(cpu_data.get("frames", 0)),
        "redundant_state_captures": int(cpu_data.get("redundant_state_captures", 0)),
        "buckets": buckets,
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
        cpu_t = summarize_cpu_timing(run.get("cpu_timing"))
        recon = d12.get("reconstruction") or {}
        diffuse = d12.get("diffuse") or {}
        recon_total = (recon.get("total") or {}).get("mean_ms") if recon.get("submissions", 0) > 0 else None
        diffuse_total = (diffuse.get("total") or {}).get("mean_ms") if diffuse.get("submissions", 0) > 0 else None
        spans = {}
        cpu_parts = {}
        for stream_name, stream in (("recon", recon), ("diffuse", diffuse)):
            if stream.get("submissions", 0) > 0:
                for span in stream.get("spans") or []:
                    spans[f"{stream_name}.{span['name']}"] = float(span["mean_ms"])
            if stream.get("cpu_submissions", 0) > 0:
                for part in stream.get("cpu_parts") or []:
                    cpu_parts[f"{stream_name}.{part['name']}"] = float(part["mean_ms"])

        top_plugins = []
        if pt and pt["plugins"]:
            ordered = sorted(pt["plugins"].items(), key=lambda kv: kv[1].get("excl_per_frame_us", 0.0), reverse=True)
            top_plugins = [{"name": k, **v} for k, v in ordered[:8]]

        rows.append(
            {
                "configuration": run.get("configuration", "?"),
                "frame_mean_ms": (tl["mean_ms"] if tl and tl["mean_ms"] is not None else (pt["mean_ms"] if pt else None)),
                "frame_median_ms": (tl["median_ms"] if tl and tl["median_ms"] is not None else (pt["median_ms"] if pt else None)),
                "frame_p95_ms": (pt["p95_ms"] if pt and pt["p95_ms"] is not None else (tl["p95_ms"] if tl else None)),
                "frame_p99_ms": pt["p99_ms"] if pt else None,
                "frame_max_ms": (pt["max_ms"] if pt and pt["max_ms"] is not None else (tl["max_ms"] if tl else None)),
                "cpu_frame_mean_ms": (pt["mean_ms"] if pt and pt["mean_ms"] is not None else (tl["cpu_mean_ms"] if tl else None)),
                "cpu_build_ms": pt["cpu_build_ms"] if pt else None,
                "worker_cpu_ms": pt["worker_cpu_ms"] if pt else None,
                "d3d11_list_sum_ms": tl["list_sum_ms"] if tl else None,
                "gpu_gap_sum_ms": tl["gap_sum_ms"] if tl else None,
                "d3d12_recon_ms": float(recon_total) if recon_total is not None else None,
                "d3d12_diffuse_ms": float(diffuse_total) if diffuse_total is not None else None,
                "handoff_wait_ms": tl["handoff_wait_ms"] if tl else {},
                "handoff_return_ms": tl["handoff_return_ms"] if tl else {},
                "spans": spans,
                "d3d12_cpu_parts": cpu_parts,
                "top_plugins": top_plugins,
                "cpu_timing": cpu_t,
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
        "| Config | Frame ms | P95 / P99 / Max | Delta | D3D11 Sum | GPU Gaps | CPU Build | Recon D12 | Diffuse D12 | Handoff Wait ms |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---|",
    ]
    for row in rows:
        waits = ", ".join(f"{k}={v:.3f}" for k, v in sorted(row["handoff_wait_ms"].items())) or "n/a"
        tail = f"{fmt_val(row['frame_p95_ms'])} / {fmt_val(row['frame_p99_ms'])} / {fmt_val(row['frame_max_ms'])}"
        lines.append(
            f"| {row['configuration']} | {fmt_val(row['frame_mean_ms'])} | {tail} | {fmt_val(row['delta_frame_mean_ms'], delta=True)} | "
            f"{fmt_val(row['d3d11_list_sum_ms'])} | {fmt_val(row['gpu_gap_sum_ms'])} | {fmt_val(row['cpu_build_ms'])} | "
            f"{fmt_val(row['d3d12_recon_ms'])} | {fmt_val(row['d3d12_diffuse_ms'])} | {waits} |"
        )
    if len(rows) >= 3 and rows[-1]["configuration"] == base["configuration"]:
        drift = rows[-1]["delta_frame_mean_ms"]
        lines.append("")
        lines.append(f"A/B/A drift ({base['configuration']} end - start): {fmt_val(drift, delta=True)} ms")

    for row in rows:
        if row["top_plugins"]:
            lines.append("")
            lines.append(f"## Top plugins ({row['configuration']})")
            lines.append("")
            lines.append("| Plugin | Calls | Incl Mean us | Incl P95 us | Incl Max us | Excl/Frame us |")
            lines.append("|---|---:|---:|---:|---:|---:|")
            for p in row["top_plugins"]:
                lines.append(
                    f"| `{p['name']}` | {p.get('calls', 0)} | {p.get('mean_us', 0.0):.1f} | "
                    f"{fmt_val(p.get('p95_us'))} | {fmt_val(p.get('max_us'))} | {p.get('excl_per_frame_us', 0.0):.1f} |"
                )
        if row["d3d12_cpu_parts"]:
            lines.append("")
            lines.append(f"## D3D12 submission CPU ({row['configuration']})")
            lines.append("")
            lines.append("| Part | Mean ms |")
            lines.append("|---|---:|")
            for part_key, val in row["d3d12_cpu_parts"].items():
                lines.append(f"| `{part_key}` | {val:.3f} |")
        if row["cpu_timing"] and row["cpu_timing"]["buckets"]:
            lines.append("")
            lines.append(f"## CPU contention & state ({row['configuration']}, redundant captures: {row['cpu_timing']['redundant_state_captures']})")
            lines.append("")
            lines.append("| Bucket | Calls/f | Contended | Sum/f us | Mean us | Max us |")
            lines.append("|---|---:|---:|---:|---:|---:|")
            for b in row["cpu_timing"]["buckets"]:
                lines.append(
                    f"| `{b['name']}` | {b['calls_per_frame']:.2f} | {b['contended_calls']} | "
                    f"{b['sum_per_frame_us']:.1f} | {b['mean_us']:.2f} | {b['max_us']:.1f} |"
                )

    summary_json = measure_path.with_name(measure_path.stem + "_summary.json")
    summary_md = measure_path.with_name(measure_path.stem + "_summary.md")
    summary_json.write_text(json.dumps({"source": str(measure_path), "baseline": base["configuration"], "rows": rows}, indent=2), encoding="utf8")
    summary_md.write_text("\n".join(lines) + "\n", encoding="utf8")
    print("\n".join(lines))
    print(f"\nSaved: {summary_md}")


if __name__ == "__main__":
    main()
