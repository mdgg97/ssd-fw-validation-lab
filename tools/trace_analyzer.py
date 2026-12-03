#!/usr/bin/env python3
"""Analyse a command/event trace written by the simulated SSD.

Usage:
    trace_analyzer.py TRACE.log [--json OUT.json] [--fail-on-error]
                      [--max-p99-us N]

Reports the command mix, NVMe status distribution, latency percentiles
per opcode, firmware events (GC, wear leveling, bad blocks, power loss,
ECC) and a down-sampled write latency timeline for plotting. With
--fail-on-error / --max-p99-us it acts as a pass/fail gate in CI.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

LINE_RE = re.compile(r"^T=(\d+) (CMD|EVT) (.*)$")

STATUS_NAMES = {
    0x0000: "SUCCESS", 0x0001: "INVALID_OPCODE", 0x0002: "INVALID_FIELD",
    0x0005: "ABORT_POWER_LOSS", 0x0006: "INTERNAL", 0x000B: "INVALID_NS",
    0x0020: "NS_WRITE_PROTECTED", 0x0080: "LBA_OUT_OF_RANGE",
    0x0081: "CAPACITY_EXCEEDED", 0x0082: "NS_NOT_READY",
    0x0280: "WRITE_FAULT", 0x0281: "UNRECOVERED_READ",
}


def parse_line(line: str) -> dict | None:
    m = LINE_RE.match(line.strip())
    if not m:
        return None
    rec = {"t": int(m.group(1)), "kind": m.group(2)}
    for item in m.group(3).split():
        k, _, v = item.partition("=")
        rec[k] = v
    return rec


def percentile(sorted_vals: list[int], p: float) -> int:
    """Nearest-rank percentile."""
    if not sorted_vals:
        return 0
    k = max(0, min(len(sorted_vals) - 1, int(round(p / 100 * len(sorted_vals) + 0.5)) - 1))
    return sorted_vals[k]


def downsample_max(points: list[tuple[int, int]], buckets: int = 300) -> list[tuple[int, int]]:
    """Keep the worst latency per bucket so GC spikes stay visible."""
    if len(points) <= buckets:
        return points
    size = len(points) / buckets
    out = []
    for b in range(buckets):
        chunk = points[int(b * size):int((b + 1) * size)]
        if chunk:
            out.append(max(chunk, key=lambda p: p[1]))
    return out


def analyze(lines) -> dict:
    cmds = Counter()
    statuses = Counter()
    events = Counter()
    lat = defaultdict(list)
    errors = []
    timeline = []
    gc_valid = Counter()
    malformed = 0
    t_end = 0

    for raw in lines:
        rec = parse_line(raw)
        if rec is None:
            malformed += bool(raw.strip())
            continue
        t_end = rec["t"]
        if rec["kind"] == "EVT":
            etype = rec.get("type", "?")
            events[etype] += 1
            if etype in ("GC", "WEAR_LEVEL") and "valid" in rec:
                gc_valid[int(rec["valid"])] += 1
            continue
        op = f'{rec.get("q", "?")}:{rec.get("op", "?")}'
        status = int(rec.get("status", "0"), 16)
        latency = int(rec.get("lat_us", "0"))
        cmds[op] += 1
        statuses[STATUS_NAMES.get(status, f"0x{status:04X}")] += 1
        lat[op].append(latency)
        if op == "IO:WRITE" and status == 0:
            timeline.append((rec["t"], latency))
        if status != 0 and len(errors) < 50:
            errors.append({"t": rec["t"], "op": op, "cid": int(rec.get("cid", 0)),
                           "slba": int(rec.get("slba", 0)),
                           "status": STATUS_NAMES.get(status, hex(status))})

    latency = {}
    for op, vals in lat.items():
        vals.sort()
        latency[op] = {
            "count": len(vals),
            "mean_us": round(sum(vals) / len(vals), 1),
            "p50_us": percentile(vals, 50),
            "p95_us": percentile(vals, 95),
            "p99_us": percentile(vals, 99),
            "max_us": vals[-1],
        }

    return {
        "duration_us": t_end,
        "commands": dict(cmds),
        "total_commands": sum(cmds.values()),
        "status": dict(statuses),
        "error_commands": sum(v for k, v in statuses.items() if k != "SUCCESS"),
        "errors": errors,
        "latency": latency,
        "events": dict(events),
        "gc_victim_valid_pages": dict(sorted(gc_valid.items())),
        "write_latency_timeline": downsample_max(timeline),
        "malformed_lines": malformed,
    }


def render_text(r: dict) -> str:
    out = [f"duration: {r['duration_us'] / 1e6:.3f} s simulated, "
           f"{r['total_commands']} commands, {r['error_commands']} with error status"]
    out.append("\nlatency (us)       count     mean    p50    p95    p99     max")
    for op, s in sorted(r["latency"].items()):
        out.append(f"  {op:<16}{s['count']:>7}{s['mean_us']:>9}{s['p50_us']:>7}"
                   f"{s['p95_us']:>7}{s['p99_us']:>7}{s['max_us']:>8}")
    out.append("\nstatus: " + ", ".join(f"{k}={v}" for k, v in sorted(r["status"].items())))
    out.append("events: " + (", ".join(f"{k}={v}" for k, v in sorted(r["events"].items())) or "none"))
    for e in r["errors"][:10]:
        out.append(f"  ! t={e['t']} {e['op']} cid={e['cid']} slba={e['slba']} -> {e['status']}")
    if r["malformed_lines"]:
        out.append(f"WARNING: {r['malformed_lines']} malformed lines")
    return "\n".join(out)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", type=Path)
    ap.add_argument("--json", type=Path, help="write the full report as JSON")
    ap.add_argument("--fail-on-error", action="store_true",
                    help="exit 1 if any command completed with a non-success status")
    ap.add_argument("--max-p99-us", type=int, help="exit 1 if write p99 latency exceeds this")
    args = ap.parse_args(argv)

    with args.trace.open() as fh:
        report = analyze(fh)
    print(render_text(report))
    if args.json:
        args.json.write_text(json.dumps(report, indent=2))

    rc = 0
    if args.fail_on_error and report["error_commands"]:
        print("GATE FAILED: commands with error status found", file=sys.stderr)
        rc = 1
    p99 = report["latency"].get("IO:WRITE", {}).get("p99_us", 0)
    if args.max_p99_us is not None and p99 > args.max_p99_us:
        print(f"GATE FAILED: write p99 {p99} us > {args.max_p99_us} us", file=sys.stderr)
        rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
