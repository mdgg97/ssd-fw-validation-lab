#!/usr/bin/env python3
"""Build a self-contained HTML test dashboard.

Inputs (all optional except campaign.json):
    <results>/campaign.json   from tools/run_campaign.py
    <results>/junit.xml       from pytest --junitxml
    <results>/unit.txt        output of build/unit_tests

The page has no external dependencies (inline CSS + SVG), so it can be
uploaded as a CI artifact or served by GitHub Pages as-is.
"""
from __future__ import annotations

import argparse
import html
import json
import re
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict
from pathlib import Path

E = html.escape

CSS = """
:root{--bg:#f6f7f9;--surface:#fff;--text:#191919;--muted:#666;--grid:#e3e5e8;--border:#dde0e4;
--series:#257de0;--good:#0a7d22;--good-bg:#e5f4e8;--bad:#c62828;--bad-bg:#fdeaea;--warn:#a15c00;--warn-bg:#fff2dc}
@media (prefers-color-scheme:dark){:root:not([data-theme="light"]){--bg:#111214;--surface:#191919;--text:#efefef;
--muted:#9c9c9c;--grid:#2c2e31;--border:#2f3236;--series:#338ced;--good:#4cc865;--good-bg:#12301a;--bad:#ff7b7b;
--bad-bg:#3a1414;--warn:#f0b450;--warn-bg:#3a2a0c}}
:root[data-theme="dark"]{--bg:#111214;--surface:#191919;--text:#efefef;--muted:#9c9c9c;--grid:#2c2e31;--border:#2f3236;
--series:#338ced;--good:#4cc865;--good-bg:#12301a;--bad:#ff7b7b;--bad-bg:#3a1414;--warn:#f0b450;--warn-bg:#3a2a0c}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);
font:14px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
main{max-width:1180px;margin:0 auto;padding:24px 16px 48px}
h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:32px 0 12px}h3{font-size:15px;margin:0}
.sub{color:var(--muted);font-size:13px}
.tiles{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:12px;margin-top:20px}
.tile,.card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:14px 16px}
.tile .v{font-size:26px;font-weight:650;font-variant-numeric:tabular-nums}.tile .l{color:var(--muted);font-size:12px}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}
th,td{text-align:left;padding:7px 10px;border-bottom:1px solid var(--grid);vertical-align:top}
th{color:var(--muted);font-weight:600;font-size:12px}td.n,th.n{text-align:right}
.wrap{overflow-x:auto;background:var(--surface);border:1px solid var(--border);border-radius:10px}
.pill{display:inline-block;padding:1px 8px;border-radius:99px;font-size:12px;font-weight:600;white-space:nowrap}
.pass{color:var(--good);background:var(--good-bg)}.fail{color:var(--bad);background:var(--bad-bg)}
.skip{color:var(--warn);background:var(--warn-bg)}
.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(340px,1fr));gap:12px}
.card p{margin:4px 0 10px;color:var(--muted);font-size:13px}
.kv{display:flex;flex-wrap:wrap;gap:4px 16px;font-size:12px;color:var(--muted);margin-bottom:8px}
.kv b{color:var(--text);font-weight:600}
svg{display:block;width:100%;height:auto}svg text{fill:var(--muted);font-size:10px}
.cap{font-size:12px;color:var(--muted);margin:10px 0 2px}
details summary{cursor:pointer;color:var(--muted);font-size:13px;margin:8px 0}
code{font-size:12px}.err{color:var(--bad);font-size:12px;white-space:pre-wrap}
"""


def pill(ok: bool | None, text: str | None = None) -> str:
    if ok is None:
        return f'<span class="pill skip">{E(text or "SKIP")}</span>'
    return f'<span class="pill {"pass" if ok else "fail"}">{E(text or ("PASS" if ok else "FAIL"))}</span>'


# --------------------------------------------------------------------------
# input parsing
# --------------------------------------------------------------------------

def load_junit(path: Path) -> list[dict]:
    if not path.exists():
        return []
    cases = []
    for tc in ET.parse(path).getroot().iter("testcase"):
        outcome = "pass"
        msg = ""
        for tag in ("failure", "error"):
            el = tc.find(tag)
            if el is not None:
                outcome, msg = "fail", (el.get("message") or "")[:300]
        if tc.find("skipped") is not None:
            outcome = "skip"
        cases.append({"module": tc.get("classname", "").split(".")[-1], "name": tc.get("name", ""),
                      "time": float(tc.get("time", 0)), "outcome": outcome, "message": msg})
    return cases


def load_unit(path: Path) -> list[dict]:
    if not path.exists():
        return []
    out = []
    for line in path.read_text().splitlines():
        m = re.match(r"\[( OK |FAIL)\] (\S+)", line)
        if m:
            out.append({"module": "unit (C)", "name": m.group(2), "time": 0.0,
                        "outcome": "pass" if m.group(1) == " OK " else "fail", "message": ""})
    return out


# --------------------------------------------------------------------------
# charts (inline SVG, single series, native <title> tooltips)
# --------------------------------------------------------------------------

def nice_max(v: float) -> float:
    if v <= 0:
        return 1
    mag = 10 ** (len(str(int(v))) - 1)
    for m in (1, 2, 2.5, 5, 10):
        if v <= m * mag:
            return m * mag
    return 10 * mag


def histogram_svg(values: list[int], title: str) -> str:
    """Erase count distribution: blocks per erase-count bucket."""
    if not values:
        return ""
    lo, hi = min(values), max(values)
    nb = min(16, hi - lo + 1)
    width = max(1, -(-(hi - lo + 1) // nb))
    counts = Counter((v - lo) // width for v in values)
    W, H, L, B, T = 340, 150, 28, 22, 8
    ymax = nice_max(max(counts.values()))
    bw = (W - L - 4) / nb
    parts = [f'<svg viewBox="0 0 {W} {H}" role="img" aria-label="{E(title)}">']
    for frac in (0, 0.5, 1):
        y = H - B - frac * (H - B - T)
        parts.append(f'<line x1="{L}" x2="{W}" y1="{y:.1f}" y2="{y:.1f}" stroke="var(--grid)"/>'
                     f'<text x="{L - 4}" y="{y + 3:.1f}" text-anchor="end">{ymax * frac:g}</text>')
    for i in range(nb):
        c = counts.get(i, 0)
        a, b = lo + i * width, lo + (i + 1) * width - 1
        label = f"{a}" if a == b else f"{a}–{b}"
        h = (H - B - T) * c / ymax
        x = L + i * bw + 1
        if c:
            parts.append(f'<path d="M{x:.1f},{H - B} v{-h + 4:.1f} q0,-4 4,-4 h{bw - 10:.1f} q4,0 4,4 '
                         f'v{h - 4:.1f} z" fill="var(--series)"><title>erase count {label}: {c} blocks</title></path>')
        if i in (0, nb - 1) or nb <= 8:
            parts.append(f'<text x="{x + (bw - 2) / 2:.1f}" y="{H - 8}" text-anchor="middle">{label}</text>')
    parts.append("</svg>")
    return "".join(parts)


def timeline_svg(points: list[list[int]], title: str) -> str:
    """Write latency over simulated time (worst per bucket)."""
    if len(points) < 2:
        return ""
    W, H, L, B, T = 340, 150, 44, 22, 8
    t0, t1 = points[0][0], points[-1][0]
    ymax = nice_max(max(p[1] for p in points))
    sx = lambda t: L + (W - L - 4) * (t - t0) / max(1, t1 - t0)  # noqa: E731
    sy = lambda v: H - B - (H - B - T) * v / ymax  # noqa: E731
    parts = [f'<svg viewBox="0 0 {W} {H}" role="img" aria-label="{E(title)}">']
    for frac in (0, 0.5, 1):
        y = sy(ymax * frac)
        lab = f"{ymax * frac / 1000:g} ms"
        parts.append(f'<line x1="{L}" x2="{W}" y1="{y:.1f}" y2="{y:.1f}" stroke="var(--grid)"/>'
                     f'<text x="{L - 4}" y="{y + 3:.1f}" text-anchor="end">{lab}</text>')
    d = " ".join(f"{'M' if i == 0 else 'L'}{sx(t):.1f},{sy(v):.1f}" for i, (t, v) in enumerate(points))
    parts.append(f'<path d="{d}" fill="none" stroke="var(--series)" stroke-width="1.5" '
                 f'stroke-linejoin="round"/>')
    for t, v in points:  # invisible hit targets for hover
        parts.append(f'<circle cx="{sx(t):.1f}" cy="{sy(v):.1f}" r="5" fill="transparent">'
                     f'<title>t={t / 1e6:.3f} s: {v} µs</title></circle>')
    parts.append(f'<text x="{L}" y="{H - 6}">{t0 / 1e6:.2f} s</text>'
                 f'<text x="{W - 4}" y="{H - 6}" text-anchor="end">{t1 / 1e6:.2f} s (simulated)</text></svg>')
    return "".join(parts)


# --------------------------------------------------------------------------
# page
# --------------------------------------------------------------------------

def build(results: Path) -> str:
    camp = json.loads((results / "campaign.json").read_text())
    wls = camp["workloads"]
    cases = load_unit(results / "unit.txt") + load_junit(results / "junit.xml")

    n_pass = sum(c["outcome"] == "pass" for c in cases)
    n_fail = sum(c["outcome"] == "fail" for c in cases)
    wl_pass = sum(w["passed"] for w in wls)
    spo = sum(w["smart"].get("unsafe_shutdowns", 0) for w in wls)
    cmds = sum(w["trace"]["total_commands"] for w in wls)
    overall = n_fail == 0 and wl_pass == len(wls)

    h = [f"""<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SSD Validation Dashboard</title><style>{CSS}</style></head><body><main>
<h1>SSD firmware validation dashboard {pill(overall, "ALL GREEN" if overall else "FAILURES")}</h1>
<div class="sub">commit <code>{E(camp['git_sha'])}</code> · generated {E(camp['generated'])}
 · Python {E(camp['python'])}</div>
<div class="tiles">
<div class="tile"><div class="v">{n_pass}/{len(cases)}</div><div class="l">test cases passed (C unit + pytest)</div></div>
<div class="tile"><div class="v">{wl_pass}/{len(wls)}</div><div class="l">campaign workloads passed</div></div>
<div class="tile"><div class="v">{cmds:,}</div><div class="l">NVMe commands traced</div></div>
<div class="tile"><div class="v">{spo}</div><div class="l">sudden power losses survived</div></div>
</div>"""]

    # workload overview table
    h.append('<h2>Campaign workloads</h2><div class="wrap"><table><tr><th>Workload</th><th>Result</th>'
             '<th class="n">Commands</th><th class="n">WAF</th><th class="n">Write p50 µs</th>'
             '<th class="n">Write p99 µs</th><th class="n">Write max µs</th><th class="n">GC runs</th>'
             '<th class="n">WL runs</th><th class="n">Bad blocks</th><th class="n">EC spread</th></tr>')
    for w in wls:
        s, lat = w["smart"], w["trace"]["latency"].get("IO:WRITE", {})
        ec = w["erase_counts"] or [0]
        h.append(f"<tr><td><b>{E(w['name'])}</b><br><span class='sub'>{E(w['description'])}</span></td>"
                 f"<td>{pill(w['passed'])}</td><td class='n'>{w['trace']['total_commands']:,}</td>"
                 f"<td class='n'>{s.get('write_amplification', '–')}</td><td class='n'>{lat.get('p50_us', '–')}</td>"
                 f"<td class='n'>{lat.get('p99_us', '–')}</td><td class='n'>{lat.get('max_us', '–')}</td>"
                 f"<td class='n'>{s.get('gc_runs', '–')}</td><td class='n'>{s.get('wl_runs', '–')}</td>"
                 f"<td class='n'>{s.get('bad_blocks_total', '–')}</td><td class='n'>{max(ec) - min(ec)}</td></tr>")
        if w["error"]:
            h.append(f"<tr><td colspan='11' class='err'>{E(w['error'])}</td></tr>")
    h.append("</table></div>")

    # per workload charts
    h.append("<h2>Wear and latency per workload</h2><div class='cards'>")
    for w in wls:
        s = w["smart"]
        ev = w["trace"]["events"]
        kv = " ".join(f"<span>{k} <b>{v}</b></span>" for k, v in [
            ("power cycles", s.get("power_cycles")), ("unsafe", s.get("unsafe_shutdowns")),
            ("ECC bits fixed", s.get("ecc_corrected_bits")), ("reclaims", s.get("read_reclaims")),
            ("media errors", s.get("media_errors")), ("% used", s.get("percentage_used")),
            ("spare %", s.get("available_spare")), ("events", sum(ev.values()))])
        h.append(f"<div class='card'><h3>{E(w['name'])} {pill(w['passed'])}</h3><p>{E(w['description'])}</p>"
                 f"<div class='kv'>{kv}</div>"
                 f"<div class='cap'>Erase count distribution (blocks per P/E bucket)</div>"
                 f"{histogram_svg(w['erase_counts'], 'erase count histogram ' + w['name'])}"
                 f"<div class='cap'>Write latency over time (worst per interval)</div>"
                 f"{timeline_svg(w['trace']['write_latency_timeline'], 'write latency ' + w['name'])}</div>")
    h.append("</div>")

    # test case table grouped by module
    if cases:
        by_mod = defaultdict(list)
        for c in cases:
            by_mod[c["module"]].append(c)
        h.append('<h2>Test cases</h2><div class="wrap"><table><tr><th>Module</th><th class="n">Passed</th>'
                 '<th class="n">Failed</th><th class="n">Time s</th><th>Details</th></tr>')
        for mod, cs in by_mod.items():
            p = sum(c["outcome"] == "pass" for c in cs)
            f = sum(c["outcome"] == "fail" for c in cs)
            rows = "".join(f"<tr><td>{pill(c['outcome'] == 'pass' if c['outcome'] != 'skip' else None)}</td>"
                           f"<td><code>{E(c['name'])}</code>"
                           f"{'<div class=err>' + E(c['message']) + '</div>' if c['message'] else ''}</td>"
                           f"<td class='n'>{c['time']:.2f}</td></tr>" for c in cs)
            h.append(f"<tr><td><b>{E(mod)}</b></td><td class='n'>{p}</td><td class='n'>{f}</td>"
                     f"<td class='n'>{sum(c['time'] for c in cs):.2f}</td><td><details><summary>{len(cs)} cases"
                     f"</summary><table>{rows}</table></details></td></tr>")
        h.append("</table></div>")

    h.append("<p class='sub' style='margin-top:24px'>Generated by tools/dashboard.py · ssd-fw-validation-lab</p>"
             "</main></body></html>")
    return "\n".join(h)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--results", type=Path, default=Path("results"))
    ap.add_argument("--out", type=Path, default=Path("results/dashboard.html"))
    args = ap.parse_args(argv)
    args.out.write_text(build(args.results), encoding="utf-8")
    print(f"dashboard written to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
