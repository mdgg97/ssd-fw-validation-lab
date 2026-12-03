# Architecture

```
 ┌─────────────────────────── host side (Python) ───────────────────────────┐
 │ pytest system suite   run_campaign.py   trace_analyzer.py   dashboard.py  │
 │        │                    │                  ▲                 ▲        │
 │        └──── harness/ssdsim (ctypes): SSD, ReferenceModel ───────┘        │
 └───────────────────────────────┬───────────────────┬──────────────────────┘
                                 │ NVMe cmds          │ trace.log
 ┌───────────────────────── libssdsim.so (C11) ──────┴──────────────────────┐
 │ sim.c   NVMe front end: admin/IO, status codes, SMART, power states        │
 │ ftl.c   L2P mapping, GC, wear leveling, bad blocks, read reclaim, mount    │
 │ ecc.c   Hamming(72,64) SECDED     crc32.c   end-to-end data protection     │
 │ nand.c  NAND model + fault injection (SPO, program/erase fail, bit flips)  │
 └────────────────────────────────────────────────────────────────────────────┘
```

## NAND model (`nand.c`)

| Property | Value |
|---|---|
| Geometry | 64 blocks × 32 pages × (512 B data + 96 B spare) |
| Rules | program only erased pages, bits only 1 → 0, erase per block |
| Timing | read 50 µs, program 400 µs, erase 3 ms (simulated clock) |
| Endurance | configurable P/E cycles, erase fails when exceeded |
| Fault injection | power loss at the n-th program/erase (torn program, partial erase), one-shot program/erase failure, persistent bit flips, transient read noise that grows with wear |

## FTL (`ftl.c`)

* **Page mapping**: L2P table in RAM, P2L reverse map and valid page count per block.
* **Out-of-place writes** with a 64-bit sequence number in every page.
* **Spare area layout**: bad block marker, metadata `{lba, crc32, seq}`,
  ECC for data and for metadata.
* **Garbage collection**: greedy (fewest valid pages), triggered below 3 free blocks.
* **Wear leveling**: dynamic (allocate the least worn free block) plus static
  (every 8 allocations: if max − min erase count > 12, move cold data out of the youngest block).
* **Bad blocks**: factory markers are honoured. Program fail → relocate the
  block's data, then mark it bad. Erase fail → mark bad. Spare blocks below 4 → read-only.
* **Read path**: ECC correct → CRC verify. ≥ 3 corrected bits → read reclaim (refresh).
  Uncorrectable → NVMe media error; data lost during GC is remembered as
  "uncorrectable" instead of being returned as zeros.
* **Power-loss recovery**: full scan, newest valid copy per LBA wins. Torn pages fail
  ECC/CRC and are ignored. Marginal pages are scrubbed (see FINDINGS #1).

## NVMe front end (`sim.c`)

Admin: Identify (controller / namespace), Get Log Page (SMART/Health + vendor fields).
I/O: Read, Write, Flush, Dataset Management (deallocate). MDTS = 64 blocks.
Status codes follow NVMe SCT/SC encoding (for example `0x0281` = media error, unrecovered read).
SMART counters persist across power cycles. They model the controller NVRAM.

## Design decisions and known limitations

| Topic | Decision |
|---|---|
| Write cache | none (VWC = 0). A completed write is durable, so FLUSH is a no-op |
| Atomicity | 1 LBA (AWUPF = 0). Multi-block writes are not atomic across power loss |
| Deallocate | not persistent across *sudden* power loss. Old data may come back (allowed, DLFEAT = 0) |
| Mapping table | rebuilt by full scan at mount (no checkpoint). Fine for this capacity, a real drive would journal it |
| Uncorrectable markers | kept in RAM only. After SPO an older copy may become visible again. A real drive would persist a tombstone |
| Concurrency | single queue, synchronous processing |
