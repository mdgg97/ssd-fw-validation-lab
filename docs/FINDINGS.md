# Findings log

Defects found by the test suite while developing the firmware. Each entry
follows the same structure as a defect report in a validation team:
observation, reproduction, root cause, fix, and regression protection.

---

## #1 Uncorrectable read after power loss on noisy media

| | |
|---|---|
| **Severity** | High: host data loss (read fails with Unrecovered Read Error) |
| **Found by** | randomized stress: 300 seeds × {no noise, 10 % read noise} × 5 sudden power losses, plus random program failures |
| **Hit rate** | 1 of 600 runs (seed 296, read noise 100 000 ppm) |
| **Status** | Fixed, regression test `TC-PL-07`, stress reproducible with `tools/stress_spo.py` |

**Observation**

After the second injected power loss and a successful re-mount, reading
LBA 88 returned `UNRECOVERED_READ (SCT 2 / SC 0x81)`. Every write that the
host had completed was still readable, but LBA 88 was not.

**Analysis (from the trace)**

```
T=1037890 EVT type=POWER_LOSS
T=1037890 CMD q=IO op=WRITE cid=58 nsid=1 slba=87 nlb=5 status=0x0005 lat_us=805
T=1138690 EVT type=MOUNT bad_blocks=1 mapped=1536 corrupt_pages=1 seq=1685
...
T=1471445 EVT type=UNCORRECTABLE lba=88 ppa=1731
```

* The write of LBAs 87 to 92 was interrupted. `lat_us=805` = controller
  overhead + 2 program operations, so LBA 87 completed and the program of
  LBA 88 was torn.
* The torn page had only a few bit errors, at most one per 64-bit ECC word.
  ECC corrected them, the CRC matched, so the mount scan correctly accepted
  the **new** version of LBA 88. That is allowed: the write was in flight.
* The page however kept **persistent** single-bit errors. Later a
  *transient* read error (read noise) hit one of those ECC words. Two errors
  in one word exceed SECDED → uncorrectable.

**Root cause**

The mount scan trusted pages that needed ECC correction. A single-bit error
margin is fine for aged data, but a torn program has no margin left.

**Fix**

`mount_scrub()` in `firmware/src/ftl.c`: after the scan, each winning copy
that needed correction is read again. If it still needs correction (so the
errors are persistent, not read noise), the data is rewritten to a fresh
page right away. In the SPO stress workload this fires about 3 times per 50
power losses, which is negligible write amplification.

**Regression protection**

* `TC-PL-07 test_mount_scrubs_marginal_pages` builds the failure state
  directly (persistent bit errors below the read reclaim threshold, then
  power loss). It **fails without the fix** (verified by building the
  library with `mount_scrub()` disabled) and passes with it.
* The randomized stress (600 runs) now passes with 0 failures.

**Lesson learned**

Fixed-seed tests did not find this. It needed a *combination* of two fault
models (power loss and read noise) plus enough random runs. That is why the
campaign and the CI suite combine fault injectors on purpose.
