"""Wear leveling and write amplification (TC-WL-xx)."""
import random
import statistics

from ssdsim import ReferenceModel
from ssdsim.checks import fill, verify_all

HOT_LBAS = 32
HOT_WRITES = 20_000


def hot_cold_workload(ssd, seed=1):
    """Fill the drive once (cold data), then hammer a small hot set."""
    model = ReferenceModel(ssd.num_lbas)
    fill(ssd, model, chunk=64)
    rnd = random.Random(seed)
    for _ in range(HOT_WRITES):
        lba = rnd.randrange(HOT_LBAS)
        d = model.next_data(lba)
        assert ssd.write(lba, d).ok
        model.commit(lba, d)
    return model


def spread(ssd):
    ec = ssd.erase_counts()
    return max(ec) - min(ec)


def test_static_wear_leveling_bounds_erase_spread(make_ssd):
    """TC-WL-01: with static WL, cold blocks take part in wear."""
    on = make_ssd(seed=11, static_wl=True)
    off = make_ssd(seed=11, static_wl=False)
    model_on = hot_cold_workload(on)
    hot_cold_workload(off)

    spread_on, spread_off = spread(on), spread(off)
    print(f"erase count spread: static WL on={spread_on} off={spread_off}")
    assert spread_on <= 24, spread_on            # threshold 12 + one interval
    assert spread_off > 2 * spread_on
    assert on.smart().wl_runs > 0
    assert off.smart().wl_runs == 0
    verify_all(on, model_on)


def test_dynamic_wear_leveling_uniform_workload(ssd):
    """TC-WL-02: uniform random writes wear all blocks evenly."""
    model = ReferenceModel(ssd.num_lbas)
    fill(ssd, model, chunk=64)
    rnd = random.Random(2)
    for _ in range(15_000):
        lba = rnd.randrange(ssd.num_lbas)
        d = model.next_data(lba)
        assert ssd.write(lba, d).ok
        model.commit(lba, d)
    ec = ssd.erase_counts()
    assert statistics.pstdev(ec) < 0.25 * statistics.mean(ec) + 2
    verify_all(ssd, model)


def test_write_amplification_sequential_vs_random(make_ssd):
    """TC-WL-03: sequential overwrite has WAF ~1, random is higher."""
    seq = make_ssd(seed=1)
    rnd_dev = make_ssd(seed=1)
    m1 = ReferenceModel(seq.num_lbas)
    m2 = ReferenceModel(rnd_dev.num_lbas)
    for _ in range(4):
        fill(seq, m1, chunk=64)
    fill(rnd_dev, m2, chunk=64)
    r = random.Random(3)
    for _ in range(3 * rnd_dev.num_lbas):
        lba = r.randrange(rnd_dev.num_lbas)
        d = m2.next_data(lba)
        assert rnd_dev.write(lba, d).ok
        m2.commit(lba, d)
    waf_seq = seq.smart().as_dict()["write_amplification"]
    waf_rnd = rnd_dev.smart().as_dict()["write_amplification"]
    print(f"WAF sequential={waf_seq} random={waf_rnd}")
    assert waf_seq < 1.1
    assert waf_rnd > waf_seq
