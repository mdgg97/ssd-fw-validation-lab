"""Media error handling: ECC, read reclaim, bad blocks, wear-out (TC-ME-xx).

Byte offsets for bit flips: 0..511 = user data, 512.. = spare area.
Data byte k belongs to ECC word k // 8.
"""
import random

import pytest
from ssdsim import ReferenceModel, nvme, pattern
from ssdsim.checks import fill, verify_all


def write_one(ssd, lba, gen=1):
    d = pattern(lba, gen)
    assert ssd.write(lba, d).ok
    return d


def test_single_bit_error_corrected(ssd):
    """TC-ME-01: one flipped bit per ECC word is corrected transparently."""
    d = write_one(ssd, 10)
    blk, pg = ssd.location(10)
    ssd.flip_bits(blk, pg, offset=100, mask=0x08)
    cpl = ssd.read(10)
    assert cpl.ok and cpl.data == d
    assert ssd.smart().ecc_corrected_bits == 1
    assert ssd.location(10) == (blk, pg), "below reclaim threshold: no move"


def test_metadata_bit_error_corrected(ssd):
    """TC-ME-02: bit errors in the spare-area metadata are corrected too."""
    d = write_one(ssd, 11)
    blk, pg = ssd.location(11)
    ssd.flip_bits(blk, pg, offset=512 + 8, mask=0x01)   # meta.lba byte 0
    assert ssd.read(11).data == d


def test_double_bit_error_reports_media_error(ssd):
    """TC-ME-03: two bits in one ECC word -> Unrecovered Read Error (SCT 2)."""
    write_one(ssd, 20)
    blk, pg = ssd.location(20)
    ssd.flip_bits(blk, pg, offset=64, mask=0x11)
    cpl = ssd.read(20)
    assert cpl.status == nvme.SC_UNRECOVERED_READ
    assert nvme.sct(cpl.status) == 2
    s = ssd.smart()
    assert s.media_errors == 1
    assert s.critical_warning & 0x04, "reliability degraded bit"
    # The host recovers by rewriting the LBA.
    d = write_one(ssd, 20, gen=2)
    assert ssd.read(20).data == d


def test_uncorrectable_error_is_not_silent_in_multiblock_read(ssd):
    """TC-ME-04: a bad block in the middle of a read fails the command."""
    ssd.write(0, b"".join(pattern(i, 1) for i in range(8)))
    blk, pg = ssd.location(5)
    ssd.flip_bits(blk, pg, offset=0, mask=0x03)
    assert ssd.read(0, 8).status == nvme.SC_UNRECOVERED_READ
    assert ssd.read(0, 5).ok


def test_read_reclaim_moves_weak_data(ssd):
    """TC-ME-05: many corrected bits -> data is refreshed to a new page."""
    d = write_one(ssd, 30)
    old = ssd.location(30)
    for word in (0, 10, 20, 30):
        ssd.flip_bits(*old, offset=word * 8, mask=0x40)
    assert ssd.read(30).data == d
    assert ssd.location(30) != old
    assert ssd.smart().read_reclaims == 1
    ssd.power_cycle(clean=False)
    assert ssd.read(30).data == d


def test_program_failure_retires_block(ssd, model):
    """TC-ME-06: program fail -> block retired, its data relocated."""
    fill(ssd, model, lbas=range(0, 20))
    victim = ssd.active_block()
    spare_before = ssd.smart().available_spare
    ssd.inject_program_fail(victim)
    fill(ssd, model, lbas=range(20, 40))
    assert ssd.block_state(victim) == "BAD"
    verify_all(ssd, model, lbas=range(0, 40))
    for lba in range(40):
        assert ssd.location(lba)[0] != victim
    s = ssd.smart()
    assert s.grown_bad_blocks == 1
    assert s.available_spare < spare_before


def test_erase_failure_retires_block(ssd, model):
    """TC-ME-07: erase fail during block allocation -> block retired."""
    free = [b for b in range(ssd.geo.num_blocks) if ssd.block_state(b) == "FREE"]
    target = min(free, key=lambda b: (ssd.erase_count(b), b))   # next to allocate
    ssd.inject_erase_fail(target)
    fill(ssd, model, lbas=range(0, 64))
    verify_all(ssd, model, lbas=range(0, 64))
    assert ssd.block_state(target) == "BAD"
    assert ssd.smart().grown_bad_blocks == 1


def test_all_free_blocks_failing_enters_read_only(ssd, model):
    """TC-ME-07b: no erasable block left -> fail safe into read-only mode."""
    fill(ssd, model, lbas=range(0, 64))
    for b in range(ssd.geo.num_blocks):
        if ssd.block_state(b) == "FREE":
            ssd.inject_erase_fail(b)
    statuses = set()
    for lba in range(64, 200):
        statuses.add(ssd.write(lba, pattern(lba, 1)).status)
    assert nvme.SC_CAPACITY_EXCEEDED in statuses or nvme.SC_NS_WRITE_PROTECTED in statuses
    assert ssd.smart().critical_warning & 0x08
    verify_all(ssd, model, lbas=range(0, 64))


def test_factory_bad_blocks_never_used(make_ssd):
    """TC-ME-08: blocks marked bad by the manufacturer stay untouched."""
    ssd = make_ssd(factory_bad_blocks=6)
    model = ReferenceModel(ssd.num_lbas)
    bad = [b for b in range(ssd.geo.num_blocks) if ssd.block_state(b) == "BAD"]
    assert len(bad) == 6
    fill(ssd, model)
    rnd = random.Random(1)
    for _ in range(2000):
        lba = rnd.randrange(ssd.num_lbas)
        d = model.next_data(lba)
        assert ssd.write(lba, d).ok
        model.commit(lba, d)
    verify_all(ssd, model)
    assert all(ssd.erase_count(b) == 0 for b in bad)
    assert all(ssd.location(lba)[0] not in bad for lba in range(ssd.num_lbas))


def test_grown_bad_blocks_survive_power_cycle(ssd, model):
    """TC-ME-09: the bad block table is rebuilt identically after SPO."""
    fill(ssd, model, lbas=range(0, 10))
    ssd.inject_program_fail(ssd.active_block())
    fill(ssd, model, lbas=range(10, 20))
    bad_before = [b for b in range(ssd.geo.num_blocks) if ssd.block_state(b) == "BAD"]
    ssd.power_cycle(clean=False)
    bad_after = [b for b in range(ssd.geo.num_blocks) if ssd.block_state(b) == "BAD"]
    assert bad_before == bad_after
    verify_all(ssd, model, lbas=range(0, 20))


def test_spare_exhaustion_enters_read_only(ssd, model):
    """TC-ME-10: running out of spare blocks -> read-only, data preserved."""
    fill(ssd, model, lbas=range(0, 512), chunk=64)
    rnd = random.Random(4)
    status = nvme.SC_SUCCESS
    for _ in range(60):
        free = [b for b in range(ssd.geo.num_blocks) if ssd.block_state(b) == "FREE"]
        target = min(free, key=lambda b: (ssd.erase_count(b), b))
        ssd.inject_erase_fail(target)
        for _ in range(300):
            lba = rnd.randrange(512)
            d = model.next_data(lba)
            status = ssd.write(lba, d).status
            if status != nvme.SC_SUCCESS:
                model.mark_in_flight(lba, d)
                break
            model.commit(lba, d)
            if ssd.block_state(target) == "BAD":
                break
        if status != nvme.SC_SUCCESS:
            break
    assert status == nvme.SC_NS_WRITE_PROTECTED
    s = ssd.smart()
    assert s.critical_warning & 0x08, "read-only bit"
    assert s.critical_warning & 0x01, "spare below threshold bit"
    assert s.available_spare < s.available_spare_threshold
    verify_all(ssd, model)           # every acknowledged write is readable
    assert ssd.write(0, bytes(512)).status == nvme.SC_NS_WRITE_PROTECTED


@pytest.mark.slow
def test_endurance_wear_out(make_ssd):
    """TC-ME-11: write until NAND wears out; graceful end of life."""
    ssd = make_ssd(seed=21, endurance=25)
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(21)
    fill(ssd, model, chunk=64)
    status, writes = nvme.SC_SUCCESS, 0
    while status == nvme.SC_SUCCESS and writes < 200_000:
        lba = rnd.randrange(ssd.num_lbas)
        d = model.next_data(lba)
        status = ssd.write(lba, d).status
        writes += 1
        if status == nvme.SC_SUCCESS:
            model.commit(lba, d)
        else:
            model.mark_in_flight(lba, d)
    assert status in (nvme.SC_NS_WRITE_PROTECTED, nvme.SC_CAPACITY_EXCEEDED), nvme.status_name(status)
    assert ssd.write(0, bytes(512)).status == nvme.SC_NS_WRITE_PROTECTED
    s = ssd.smart()
    assert s.percentage_used >= 90
    assert s.critical_warning & 0x08
    verify_all(ssd, model)
