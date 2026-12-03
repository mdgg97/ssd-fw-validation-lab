# SSD Firmware Validation Lab

[![CI](https://github.com/mdgg97/ssd-fw-validation-lab/actions/workflows/ci.yml/badge.svg)](https://github.com/mdgg97/ssd-fw-validation-lab/actions/workflows/ci.yml)

A simulated NVMe SSD controller firmware in **C**, plus the complete
**validation environment** around it: C unit tests, an automated **pytest**
system suite with **fault injection** (sudden power loss, bit errors, bad
blocks, wear-out), a **protocol trace analyzer**, a validation campaign
with KPIs and a self-contained **HTML test dashboard**, all running in
**GitHub Actions CI**.

> 🇩🇪 Deutsche Kurzbeschreibung [weiter unten](#-kurzbeschreibung-deutsch) · Testkonzept auf Deutsch: [`docs/TESTKONZEPT.md`](docs/TESTKONZEPT.md)

![Dashboard](docs/dashboard.png)

## Highlights

| | |
|---|---|
| **Firmware (C11)** | NAND model · Hamming SECDED ECC · CRC32 end-to-end protection · page-mapped FTL · greedy GC · dynamic + static wear leveling · bad block management · read reclaim · power-loss-safe mount · NVMe admin/IO command set with SMART log |
| **Tests** | 19 C unit tests (every 1- and 2-bit ECC error pattern) · 94 pytest system tests · ASan/UBSan · cppcheck · gcc + clang with `-Werror -Wconversion` |
| **Fault injection** | power cut at the *n*-th NAND operation (torn program / partial erase) · program and erase failures · retention bit flips · read noise that increases with wear · factory bad blocks · endurance limit |
| **Analysis tools** | trace analyzer (latency percentiles, status mix, firmware events, CI pass/fail gate) · campaign runner (8 workloads) · randomized SPO stress test · HTML dashboard |
| **A real bug found and fixed** | Randomized stress with *combined* fault models found a data-loss defect after power loss → [root cause analysis](docs/FINDINGS.md) + regression test |

## Quick start

```bash
make            # build libssdsim.so and the unit test binary
make unit       # C unit tests
make sanitize   # unit tests with AddressSanitizer + UBSan
pip install -r requirements.txt
make system     # pytest system suite (~8 s)
make campaign   # validation campaign + results/dashboard.html
python tools/stress_spo.py --seeds 300            # randomized SPO stress (~1 min)
python tools/trace_analyzer.py results/traces/spo_stress.log
```

Requirements: Linux or macOS with gcc/clang and make, Python ≥ 3.10.

## How it fits together

```
 pytest / campaign / stress ──► harness/ssdsim (ctypes host driver) ──► NVMe commands
                                                                          │
   libssdsim.so:  NVMe front end ─► FTL ─► ECC/CRC ─► NAND model + fault injection
                                                                          │
   trace.log ◄────────────────────────────────────────────────────────────┘
       └──► trace_analyzer.py ──► campaign.json ──► dashboard.html
```

The Python side acts like a host test tool: it builds NVMe commands, checks
completions and status codes (`SCT/SC`), and compares every byte against an
independent **reference model**. After a power loss, the model accepts
exactly two states for the interrupted LBAs (old or new data). Anything
else, including zeros, stale or foreign data, is a failure.

Example trace from the SPO stress workload. The write of LBAs 221 to 223
is cut by a power loss, and the mount scan finds the torn page of LBA 223.
It is still decodable (9 corrected bits), so the firmware refreshes it right
away instead of trusting it:

```
T=5576170 EVT type=POWER_LOSS
T=5576170 CMD q=IO op=WRITE cid=29474 nsid=1 slba=221 nlb=2 status=0x0005 lat_us=1205
T=5576170 EVT type=POWER_ON cycle=21 unsafe=20
T=5675420 EVT type=MOUNT_SCRUB lba=223 ppa=510 bits=9
T=5678820 EVT type=MOUNT bad_blocks=2 mapped=1536 corrupt_pages=5 seq=3826
T=5678875 CMD q=IO op=READ cid=29475 nsid=1 slba=0 nlb=0 status=0x0000 lat_us=55
```

## Validation campaign (excerpt)

| Workload | What it shows | Result |
|---|---|---|
| `random_overwrite` | GC steady state on a full drive | WAF ≈ 2.2 |
| `hot_cold_wl_on` / `_off` | static wear leveling vs. none | erase-count spread **22 vs. 69** |
| `spo_stress` | 50 sudden power losses, verify after each | 0 integrity errors |
| `noisy_media` | 20 % of reads with a bit flip | > 2 000 bits corrected, 0 media errors |
| `wear_out` | endurance limit reached | clean switch to read-only, all data readable |

## Repository layout

```
firmware/        C sources: nand.c, ecc.c, crc32.c, ftl.c, sim.c (NVMe), trace.c
tests/unit/      C unit tests (dependency free)
tests/system/    pytest suite: NVMe commands, data integrity, power loss, media errors, wear leveling
harness/ssdsim/  ctypes driver, NVMe constants, reference model, integrity checks
tools/           run_campaign.py, trace_analyzer.py, dashboard.py, stress_spo.py
docs/            TESTKONZEPT.md (DE), ARCHITECTURE.md, FINDINGS.md
.github/         CI: build matrix, sanitizers, cppcheck, system tests, campaign, dashboard artifact
```

Every CI run uploads `validation-results` (dashboard, JUnit XML, all traces) as an artifact.

## Documentation

* [`docs/TESTKONZEPT.md`](docs/TESTKONZEPT.md): test concept with test levels, strategy, traceability matrix and exit criteria (German)
* [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md): firmware design, OOB layout, design decisions and known limitations
* [`docs/FINDINGS.md`](docs/FINDINGS.md): defect report written like a validation team's, from observation to regression test

---

## 🇩🇪 Kurzbeschreibung (Deutsch)

Dieses Projekt simuliert die Firmware eines **NVMe-SSD-Controllers** in C und
validiert sie mit einer vollständig automatisierten Testumgebung. Es ist als
Portfolio-Projekt für die **Firmware-Validierung von High-End-Speicherprodukten** entstanden.

**Was das Projekt zeigt:**

* **Embedded-Entwicklung in C:** Flash Translation Layer, Garbage Collection,
  Wear Leveling, Bad-Block-Management, ECC (Hamming SECDED), Stromausfallsicherheit.
* **Testkonzeption:** ein [Testkonzept](docs/TESTKONZEPT.md) mit Teststufen,
  Fehlerinjektionsstrategie, Testfallkatalog, Rückverfolgbarkeit und Abnahmekriterien.
* **Testautomatisierung:** C-Unit-Tests, 94 pytest-Systemtests, Stresstests mit
  zufälligen Seeds, CI mit GitHub Actions (gcc/clang, Sanitizer, statische Analyse).
* **Protokoll- und Log-Analyse:** NVMe-Befehle und Statuscodes, Trace-Analyse mit
  Latenz-Perzentilen und Firmware-Ereignissen, SMART-Auswertung.
* **Webbasierte Tools:** HTML-Dashboard mit Testergebnissen und KPIs, das in der CI erzeugt wird.
* **Strukturierte Fehleranalyse:** Ein echter Fehler (Datenverlust nach Stromausfall
  bei verrauschtem Medium) wurde durch den Stresstest gefunden, per Trace analysiert,
  behoben und mit einem Regressionstest abgesichert ([FINDINGS.md](docs/FINDINGS.md)).

**Schnellstart:** `make && make unit && pip install -r requirements.txt && make system && make campaign`

## License

MIT, see [LICENSE](LICENSE)
