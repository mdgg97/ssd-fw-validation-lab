"""Data integrity under realistic workloads (TC-DI-xx)."""
import random

import pytest
from ssdsim import nvme
from ssdsim.checks import fill, verify_all


def random_writes(ssd, model, rnd, count, max_blocks=8, lba_range=None):
    lo, hi = lba_range or (0, ssd.num_lbas)
    for _ in range(count):
        n = rnd.randint(1, max_blocks)
        slba = rnd.randrange(lo, hi - n + 1)
        datas = [model.next_data(slba + i) for i in range(n)]
        cpl = ssd.write(slba, b"".join(datas))
        assert cpl.ok, cpl
        for i, d in enumerate(datas):
            model.commit(slba + i, d)


def test_sequential_fill_and_verify(ssd, model):
    """TC-DI-01: fill the full user capacity and read it back."""
    fill(ssd, model, chunk=64)
    verify_all(ssd, model)
    assert ssd.identify_namespace().nuse == ssd.num_lbas


@pytest.mark.parametrize("seed", [1, 2, 3])
def test_random_overwrite_full_drive(make_ssd, seed):
    """TC-DI-02: 5x drive capacity of random overwrites on a full drive."""
    ssd = make_ssd(seed=seed)
    from ssdsim import ReferenceModel
    model = ReferenceModel(ssd.num_lbas)
    rnd = random.Random(seed)
    fill(ssd, model)
    random_writes(ssd, model, rnd, count=ssd.num_lbas * 5 // 4)
    verify_all(ssd, model)
    s = ssd.smart()
    assert s.gc_runs > 0
    assert 1.0 <= s.as_dict()["write_amplification"] < 6.0


def test_clean_power_cycle_preserves_data(ssd, model):
    """TC-DI-03: orderly shutdown + power on keeps all data."""
    fill(ssd, model, lbas=range(0, 600))
    for _ in range(3):
        ssd.power_cycle(clean=True)
        verify_all(ssd, model, lbas=range(0, 700))
    s = ssd.smart()
    assert s.power_cycles == 4
    assert s.unsafe_shutdowns == 0


def test_transient_read_noise_is_corrected(make_ssd):
    """TC-DI-04: 20 % of page reads see a bit flip - host never notices."""
    ssd = make_ssd(read_noise_ppm=200_000)
    from ssdsim import ReferenceModel
    model = ReferenceModel(ssd.num_lbas)
    fill(ssd, model, lbas=range(0, 512))
    for _ in range(4):
        verify_all(ssd, model, lbas=range(0, 512))
    s = ssd.smart()
    assert s.ecc_corrected_bits > 200
    assert s.media_errors == 0


def test_mixed_trim_and_overwrite(ssd, model):
    """TC-DI-05: interleaved writes and deallocates keep the mapping exact."""
    rnd = random.Random(99)
    fill(ssd, model)
    for round_ in range(6):
        random_writes(ssd, model, rnd, count=200)
        for _ in range(20):
            n = rnd.randint(1, 16)
            slba = rnd.randrange(0, ssd.num_lbas - n)
            assert ssd.deallocate([(slba, n)]).ok
            for lba in range(slba, slba + n):
                model.trim(lba)
        verify_all(ssd, model)
    assert ssd.identify_namespace().nuse == len(model.data)


def test_overwrite_same_lba_many_times(ssd, model):
    """TC-DI-06: hammering one LBA must always return the latest version."""
    for i in range(3000):
        d = model.next_data(42)
        assert ssd.write(42, d).ok
        model.commit(42, d)
        if i % 500 == 0:
            assert ssd.read(42).data == d
    verify_all(ssd, model, lbas=[41, 42, 43])
    assert ssd.smart().gc_runs > 0


def test_status_code_helpers():
    """Sanity: harness status helpers decode SCT/SC like the spec."""
    assert nvme.status_name(0x0281) == "UNRECOVERED_READ"
    assert nvme.sct(nvme.SC_UNRECOVERED_READ) == 2
