#!/usr/bin/env python3
"""Randomized sudden-power-off stress test (combined fault models).

For every seed: fill the drive, then 5 x (optional program failure +
power loss at a random NAND operation + re-mount), finally verify every
LBA against the reference model. Each seed runs with and without
transient read noise. This is the test that found docs/FINDINGS.md #1.

    python tools/stress_spo.py --seeds 300        # ~1 minute
"""
from __future__ import annotations

import argparse
import random
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "harness"))

from ssdsim import SSD, ReferenceModel, nvme  # noqa: E402
from ssdsim.checks import fill, verify_all  # noqa: E402


def write_until_power_loss(ssd, model, rnd, lba_hi):
    while True:
        n = rnd.randint(1, 8)
        slba = rnd.randrange(0, lba_hi - n + 1)
        datas = [model.next_data(slba + i) for i in range(n)]
        cpl = ssd.write(slba, b"".join(datas))
        if cpl.status == nvme.SC_ABORT_POWER_LOSS:
            for i, d in enumerate(datas):
                model.mark_in_flight(slba + i, d)
            return
        assert cpl.ok, cpl
        for i, d in enumerate(datas):
            model.commit(slba + i, d)


def run(seed: int, noise_ppm: int, trace: Path | None = None) -> str | None:
    ssd = SSD(seed=seed + 500, read_noise_ppm=noise_ppm, factory_bad_blocks=seed % 5, trace=trace)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(seed)
    try:
        fill(ssd, model, chunk=64)
        for k in range(5):
            if seed % 7 == 0:
                ssd.inject_program_fail(rnd.randrange(ssd.geo.num_blocks))
            ssd.inject_power_loss(rnd.randint(1, 2000 if k == 0 else 30))
            write_until_power_loss(ssd, model, rnd, ssd.num_lbas if seed % 2 else 100)
            ssd.power_on()
        verify_all(ssd, model)
        return None
    except AssertionError as e:
        return " | ".join(str(e).splitlines()[:3])
    finally:
        ssd.close()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seeds", type=int, default=300)
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--trace-dir", type=Path, help="keep traces of failing runs here")
    args = ap.parse_args()
    failures = 0
    runs = 0
    for seed in range(args.start, args.start + args.seeds):
        for noise in (0, 100_000):
            runs += 1
            err = run(seed, noise)
            if err:
                failures += 1
                print(f"FAIL seed={seed} noise={noise}: {err}")
                if args.trace_dir:
                    args.trace_dir.mkdir(parents=True, exist_ok=True)
                    run(seed, noise, args.trace_dir / f"seed{seed}_noise{noise}.log")
    print(f"{runs - failures}/{runs} runs passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
