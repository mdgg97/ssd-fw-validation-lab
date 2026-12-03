"""Unexpected power loss (sudden power off, SPO) - TC-PL-xx.

Contract under test:
  * every write that completed successfully survives a power loss,
  * the LBAs of the single in-flight command contain either the old or
    the new data (512 byte atomicity, no torn or foreign data),
  * the drive mounts again, keeps working and counts the event in SMART.
"""
import random

import pytest
from ssdsim import ReferenceModel, nvme, pattern
from ssdsim.checks import fill, verify_all


def write_until_power_loss(ssd, model, rnd, *, max_cmds=5000, lba_range=None, max_blocks=8):
    """Issue random writes until the injected power loss hits.

    Returns the number of completed commands before the loss.
    """
    lo, hi = lba_range or (0, ssd.num_lbas)
    for done in range(max_cmds):
        n = rnd.randint(1, max_blocks)
        slba = rnd.randrange(lo, hi - n + 1)
        datas = [model.next_data(slba + i) for i in range(n)]
        cpl = ssd.write(slba, b"".join(datas))
        if cpl.status == nvme.SC_ABORT_POWER_LOSS:
            for i, d in enumerate(datas):
                model.mark_in_flight(slba + i, d)
            return done
        assert cpl.ok, cpl
        for i, d in enumerate(datas):
            model.commit(slba + i, d)
    pytest.fail("injected power loss never triggered")


@pytest.mark.parametrize("seed", range(40))
def test_random_power_loss_during_writes(make_ssd, seed):
    """TC-PL-01: power cut at a random NAND operation on a full drive."""
    ssd = make_ssd(seed=seed + 10)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(seed)
    fill(ssd, model, chunk=64)
    # Run some GC first so the drive is in steady state.
    write_ops = rnd.randint(1, 1500)
    ssd.inject_power_loss(write_ops)
    write_until_power_loss(ssd, model, rnd)
    assert not ssd.ready
    ssd.power_on()
    verify_all(ssd, model)
    assert ssd.smart().unsafe_shutdowns == 1
    # The drive must stay fully functional afterwards.
    fill(ssd, model, lbas=range(0, 256))
    verify_all(ssd, model, lbas=range(0, 300))


def test_power_loss_during_gc_heavy_workload(make_ssd):
    """TC-PL-02: hot-spot writes keep GC busy while power is cut 30x."""
    ssd = make_ssd(seed=77)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(77)
    fill(ssd, model, chunk=64)
    gc_before = ssd.smart().gc_runs
    for i in range(30):
        ssd.inject_power_loss(rnd.randint(1, 120))
        write_until_power_loss(ssd, model, rnd, lba_range=(0, 64), max_blocks=4)
        ssd.power_on()
        verify_all(ssd, model)
    s = ssd.smart()
    assert s.unsafe_shutdowns == 30
    assert s.gc_runs > gc_before


def test_power_loss_storm_short_intervals(make_ssd):
    """TC-PL-03: 100 power cuts after only a few NAND operations each."""
    ssd = make_ssd(seed=5)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(5)
    fill(ssd, model, lbas=range(0, 1024), chunk=64)
    for _ in range(100):
        ssd.inject_power_loss(rnd.randint(1, 6))
        write_until_power_loss(ssd, model, rnd, lba_range=(0, 1024))
        ssd.power_on()
    verify_all(ssd, model)
    assert ssd.smart().unsafe_shutdowns == 100


def test_power_loss_during_block_erase(make_ssd):
    """TC-PL-04: the very first NAND op of a new block is its erase."""
    ssd = make_ssd(seed=8)
    model = ReferenceModel(ssd.num_lbas)
    # Fill exactly one block so the next write must allocate (erase) one.
    fill(ssd, model, lbas=range(0, ssd.geo.pages_per_block), chunk=32)
    ssd.inject_power_loss(1)
    d = model.next_data(500)
    assert ssd.write(500, d).status == nvme.SC_ABORT_POWER_LOSS
    model.mark_in_flight(500, d)
    ssd.power_on()
    verify_all(ssd, model)
    assert ssd.read(500).data == bytes(512), "erase was interrupted - no new data possible"


def test_commands_rejected_until_power_on(make_ssd):
    """TC-PL-05: after a power cut the drive is not ready until re-mounted."""
    ssd = make_ssd()
    ssd.inject_power_loss(1)
    assert ssd.write(0, bytes(512)).status == nvme.SC_ABORT_POWER_LOSS
    assert ssd.read(0).status == nvme.SC_NS_NOT_READY
    ssd.power_on()
    assert ssd.read(0).ok


def test_power_loss_with_noisy_media(make_ssd):
    """TC-PL-06: SPO recovery on a drive with transient read errors."""
    ssd = make_ssd(seed=3, read_noise_ppm=50_000)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(3)
    fill(ssd, model, chunk=64)
    for _ in range(10):
        ssd.inject_power_loss(rnd.randint(1, 400))
        write_until_power_loss(ssd, model, rnd)
        ssd.power_on()
    verify_all(ssd, model)


def test_mount_scrubs_marginal_pages(make_ssd):
    """TC-PL-07 (regression, see docs/FINDINGS.md #1).

    A program interrupted by power loss can leave a page that still
    passes ECC + CRC but carries persistent single-bit errors. One more
    transient flip in the same ECC word made such an LBA uncorrectable.
    The mount scan must refresh these pages.
    """
    ssd = make_ssd(seed=12)
    clean = pattern(60, 1)
    assert ssd.write(60, clean).ok
    weak = pattern(61, 1)
    assert ssd.write(61, weak).ok
    blk, pg = ssd.location(61)
    ssd.flip_bits(blk, pg, offset=0, mask=0x01)     # word 0
    ssd.flip_bits(blk, pg, offset=200, mask=0x02)   # word 25 (below reclaim threshold)
    loc60 = ssd.location(60)
    ssd.power_cycle(clean=False)
    assert ssd.location(61) != (blk, pg), "marginal page was not refreshed at mount"
    assert ssd.location(60) == loc60, "healthy page must not be moved"
    # Even a further bit error in the old location is now harmless.
    ssd.flip_bits(blk, pg, offset=1, mask=0x01)
    assert ssd.read(61).data == weak
    assert ssd.read(60).data == clean
    assert ssd.smart().read_reclaims == 1
