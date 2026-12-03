#!/usr/bin/env python3
"""Run the validation campaign: a set of characteristic workloads.

Every workload runs on a fresh drive with tracing enabled, verifies data
integrity against the reference model and records SMART data, the erase
count distribution and the trace analysis. Output:

    <out>/campaign.json        machine readable results (dashboard input)
    <out>/traces/<name>.log    raw command/event traces
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import random
import subprocess
import sys
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "harness"))
sys.path.insert(0, str(ROOT / "tools"))

from ssdsim import SSD, ReferenceModel, nvme  # noqa: E402
from ssdsim.checks import fill, verify_all  # noqa: E402
import trace_analyzer  # noqa: E402

WORKLOADS = {}


def workload(description: str, **ssd_kwargs):
    def deco(fn):
        WORKLOADS[fn.__name__] = (fn, description, ssd_kwargs)
        return fn
    return deco


def try_write(ssd, model, rnd, lba_lo=0, lba_hi=None, max_blocks=1):
    """Random write; returns (completion, slba, datas) without committing."""
    lba_hi = lba_hi or ssd.num_lbas
    n = rnd.randint(1, max_blocks)
    slba = rnd.randrange(lba_lo, lba_hi - n + 1)
    datas = [model.next_data(slba + i) for i in range(n)]
    cpl = ssd.write(slba, b"".join(datas))
    return cpl, slba, datas


def commit_or_fail(cpl, model, slba, datas):
    assert cpl.ok, cpl
    for i, d in enumerate(datas):
        model.commit(slba + i, d)


def write_random(ssd, model, rnd, lba_lo=0, lba_hi=None, max_blocks=1):
    """Random write that must succeed; updates the reference model."""
    commit_or_fail(*_reorder(try_write(ssd, model, rnd, lba_lo, lba_hi, max_blocks), model))


def _reorder(res, model):
    cpl, slba, datas = res
    return cpl, model, slba, datas


@workload("Sequential fill of the whole namespace, then sequential read-back")
def seq_fill_read(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    verify_all(ssd, model)


@workload("Fill, then 3x capacity of random 512 B overwrites (GC steady state)")
def random_overwrite(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    for _ in range(3 * ssd.num_lbas):
        write_random(ssd, model, rnd)
    verify_all(ssd, model)


@workload("70/30 read/write mix, 1-16 block transfers")
def mixed_70_30(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    for _ in range(6000):
        if rnd.random() < 0.7:
            n = rnd.randint(1, 16)
            slba = rnd.randrange(0, ssd.num_lbas - n)
            cpl = ssd.read(slba, n)
            assert cpl.ok, cpl
        else:
            write_random(ssd, model, rnd, max_blocks=16)
    verify_all(ssd, model)


@workload("Hot/cold data, static wear leveling ON", static_wl=True)
def hot_cold_wl_on(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    for _ in range(20000):
        write_random(ssd, model, rnd, 0, 32)
    verify_all(ssd, model)


@workload("Hot/cold data, static wear leveling OFF (reference)", static_wl=False)
def hot_cold_wl_off(ssd, model, rnd):
    hot_cold_wl_on(ssd, model, rnd)


@workload("50 sudden power losses at random NAND operations, verify after each")
def spo_stress(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    for _ in range(50):
        ssd.inject_power_loss(rnd.randint(1, 300))
        while True:
            cpl, slba, datas = try_write(ssd, model, rnd, max_blocks=8)
            if cpl.status == nvme.SC_ABORT_POWER_LOSS:
                for i, d in enumerate(datas):
                    model.mark_in_flight(slba + i, d)
                break
            commit_or_fail(cpl, model, slba, datas)
        ssd.power_on()
        verify_all(ssd, model)


@workload("Noisy media: 20 % of page reads see a transient bit flip", read_noise_ppm=200_000)
def noisy_media(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    for _ in range(3):
        verify_all(ssd, model)
    for _ in range(3000):
        write_random(ssd, model, rnd)
    verify_all(ssd, model)


@workload("End of life: endurance 25 P/E cycles, write until read-only", endurance=25)
def wear_out(ssd, model, rnd):
    fill(ssd, model, chunk=64)
    while True:
        cpl, slba, datas = try_write(ssd, model, rnd)
        if not cpl.ok:
            assert cpl.status in (nvme.SC_NS_WRITE_PROTECTED, nvme.SC_CAPACITY_EXCEEDED), cpl
            model.mark_in_flight(slba, datas[0])
            break
        commit_or_fail(cpl, model, slba, datas)
    assert ssd.smart().critical_warning & 0x08
    verify_all(ssd, model)


def git_sha() -> str:
    sha = os.environ.get("GITHUB_SHA")
    if sha:
        return sha[:10]
    try:
        return subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                                       stderr=subprocess.DEVNULL, text=True).strip()
    except Exception:
        return "unknown"


def run_one(name: str, out: Path, seed: int) -> dict:
    fn, desc, kwargs = WORKLOADS[name]
    trace = out / "traces" / f"{name}.log"
    ssd = SSD(seed=seed, trace=trace, **kwargs)
    model = ReferenceModel(ssd.num_lbas, ssd.lba_size)
    rnd = random.Random(seed)
    t0 = time.perf_counter()
    error = None
    try:
        fn(ssd, model, rnd)
    except AssertionError as e:
        error = str(e) or traceback.format_exc(limit=2)
    wall = time.perf_counter() - t0
    smart = ssd.smart().as_dict() if ssd.ready else {}
    erase_counts = ssd.erase_counts()
    ssd.close()  # flushes and closes the trace
    with trace.open() as fh:
        analysis = trace_analyzer.analyze(fh)
    return {
        "name": name,
        "description": desc,
        "config": {"seed": seed, **kwargs},
        "passed": error is None,
        "error": error,
        "wall_time_s": round(wall, 2),
        "smart": smart,
        "erase_counts": erase_counts,
        "trace": analysis,
        "trace_file": str(trace.relative_to(out)),
    }


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, default=ROOT / "results")
    ap.add_argument("--seed", type=int, default=2024)
    ap.add_argument("--only", nargs="*", choices=sorted(WORKLOADS), help="run a subset")
    args = ap.parse_args(argv)

    args.out.mkdir(parents=True, exist_ok=True)
    results = []
    for name in args.only or WORKLOADS:
        r = run_one(name, args.out, args.seed)
        flag = "PASS" if r["passed"] else "FAIL"
        waf = r["smart"].get("write_amplification", "-")
        p99 = r["trace"]["latency"].get("IO:WRITE", {}).get("p99_us", "-")
        print(f"[{flag}] {name:<18} {r['wall_time_s']:>6.2f}s  WAF={waf}  write p99={p99}us")
        if r["error"]:
            print("       " + r["error"].splitlines()[0])
        results.append(r)

    doc = {
        "generated": time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime()),
        "git_sha": git_sha(),
        "python": platform.python_version(),
        "workloads": results,
    }
    (args.out / "campaign.json").write_text(json.dumps(doc, indent=1))
    failed = sum(not r["passed"] for r in results)
    print(f"\n{len(results) - failed}/{len(results)} workloads passed -> {args.out / 'campaign.json'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
