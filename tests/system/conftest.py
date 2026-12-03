"""Shared fixtures for the system (black-box + white-box) test suite.

Every test gets a fresh drive. When SSD_TRACE_DIR is set, each drive
writes its command/event trace to <dir>/<test name>.log so failures can
be analysed offline with tools/trace_analyzer.py.
"""
from __future__ import annotations

import os
import re
from pathlib import Path

import pytest

from ssdsim import SSD, ReferenceModel


def _trace_path(request) -> Path | None:
    out = os.environ.get("SSD_TRACE_DIR")
    if not out:
        return None
    name = re.sub(r"[^A-Za-z0-9_.-]+", "_", request.node.name)
    return Path(out) / f"{name}.log"


@pytest.fixture
def make_ssd(request):
    """Factory fixture: make_ssd(seed=.., endurance=.., ...) -> SSD."""
    created: list[SSD] = []

    def factory(**kw) -> SSD:
        kw.setdefault("seed", 1000 + len(created))
        if len(created) == 0:
            kw.setdefault("trace", _trace_path(request))
        ssd = SSD(**kw)
        created.append(ssd)
        return ssd

    yield factory
    for ssd in created:
        ssd.close()


@pytest.fixture
def ssd(make_ssd) -> SSD:
    return make_ssd()


@pytest.fixture
def model(ssd) -> ReferenceModel:
    return ReferenceModel(ssd.num_lbas, ssd.lba_size)
