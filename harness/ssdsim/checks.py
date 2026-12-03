"""Reusable integrity checks shared by tests and the campaign runner."""
from __future__ import annotations

from .device import SSD
from .model import ReferenceModel, describe_miscompare


def verify_all(ssd: SSD, model: ReferenceModel, lbas=None) -> None:
    """Read back every LBA and compare against the reference model."""
    errors = []
    for lba in (range(ssd.num_lbas) if lbas is None else lbas):
        cpl = ssd.read(lba)
        if not cpl.ok:
            errors.append(f"LBA {lba}: read failed {cpl}")
        elif not model.check(lba, cpl.data):
            errors.append(describe_miscompare(lba, model.expected(lba), cpl.data))
        if len(errors) >= 10:
            break
    assert not errors, "data integrity violation:\n" + "\n".join(errors)
    assert ssd.consistency() == 0, f"FTL mapping inconsistent (code {ssd.consistency()})"


def fill(ssd: SSD, model: ReferenceModel, lbas=None, chunk: int = 16) -> None:
    """Sequentially write all (or the given contiguous) LBAs in chunks."""
    lbas = list(range(ssd.num_lbas) if lbas is None else lbas)
    for i in range(0, len(lbas), chunk):
        part = lbas[i:i + chunk]
        datas = [model.next_data(lba) for lba in part]
        cpl = ssd.write(part[0], b"".join(datas))
        assert cpl.ok, cpl
        for lba, d in zip(part, datas):
            model.commit(lba, d)
