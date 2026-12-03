"""Protocol conformance: NVMe command set, field checks and status codes.

Test IDs refer to docs/TESTKONZEPT.md (TC-CMD-xx).
"""
import ctypes as C

import pytest
from ssdsim import nvme, pattern


def test_identify_controller(ssd):
    """TC-CMD-01: Identify Controller reports model, firmware and limits."""
    idc = ssd.identify_controller()
    assert idc.mn.decode().strip() == "SB-SIM NVMe 768K"
    assert idc.fr.decode().strip() == "1.3.0"
    assert idc.sn.decode().startswith("SBSIM")
    assert idc.nn == 1
    assert idc.mdts_blocks == ssd.geo.mdts_blocks
    assert idc.vwc == 0, "no volatile write cache -> FLUSH is a no-op"


def test_identify_namespace_tracks_utilization(ssd):
    """TC-CMD-02: nsze/ncap/lba size and nuse follow writes and deallocates."""
    ns = ssd.identify_namespace()
    assert ns.nsze == ns.ncap == ssd.num_lbas
    assert ns.lba_size == 512
    assert ns.nuse == 0
    assert ssd.write(0, b"\x11" * 512 * 10).ok
    assert ssd.identify_namespace().nuse == 10
    assert ssd.deallocate([(0, 4)]).ok
    assert ssd.identify_namespace().nuse == 6


@pytest.mark.parametrize("nblocks", [1, 2, 8, 64])
def test_write_read_roundtrip(ssd, nblocks):
    """TC-CMD-03: multi-block write/read returns identical data."""
    data = b"".join(pattern(100 + i, 1) for i in range(nblocks))
    assert ssd.write(100, data).ok
    cpl = ssd.read(100, nblocks)
    assert cpl.ok and cpl.data == data


def test_unwritten_lba_reads_zeros(ssd):
    """TC-CMD-04: never written LBAs read as zeros."""
    cpl = ssd.read(777, 4)
    assert cpl.ok and cpl.data == bytes(4 * 512)


def test_mdts_limit(ssd):
    """TC-CMD-05: transfers larger than MDTS are rejected with Invalid Field."""
    too_big = ssd.geo.mdts_blocks + 1
    cpl = ssd.write(0, b"\x00" * 512 * too_big)
    assert cpl.status == nvme.SC_INVALID_FIELD


@pytest.mark.parametrize("slba,nblocks,expected", [
    (1535, 1, nvme.SC_SUCCESS),           # last LBA
    (1536, 1, nvme.SC_LBA_OUT_OF_RANGE),  # first LBA past the end
    (1530, 8, nvme.SC_LBA_OUT_OF_RANGE),  # range crosses the end
    (2**40, 1, nvme.SC_LBA_OUT_OF_RANGE),  # 64 bit slba, overflow guard
])
def test_lba_range_boundaries(ssd, slba, nblocks, expected):
    """TC-CMD-06: boundary values around the namespace size."""
    assert ssd.write(slba, b"\xAB" * 512 * nblocks).status == expected
    assert ssd.read(slba, nblocks).status == expected


def test_out_of_range_write_has_no_side_effects(ssd):
    """TC-CMD-07: a rejected command must not modify any data."""
    assert ssd.write(1528, b"\x01" * 512 * 8).ok
    assert ssd.write(1530, b"\x02" * 512 * 8).status == nvme.SC_LBA_OUT_OF_RANGE
    assert ssd.read(1528, 8).data == b"\x01" * 512 * 8


def test_invalid_namespace(ssd):
    """TC-CMD-08: only NSID 1 exists."""
    assert ssd.write(0, bytes(512), nsid=2).status == nvme.SC_INVALID_NS
    assert ssd.read(0, nsid=0).status == nvme.SC_INVALID_NS
    with pytest.raises(nvme.NvmeError) as exc:
        ssd.identify_namespace(nsid=5)
    assert exc.value.status == nvme.SC_INVALID_NS


@pytest.mark.parametrize("admin", [False, True])
def test_invalid_opcode(ssd, admin):
    """TC-CMD-09: unknown opcodes are rejected on both queues."""
    assert ssd.submit(0x7F, admin=admin).status == nvme.SC_INVALID_OPCODE


def test_buffer_too_small(ssd):
    """TC-CMD-10: data buffer shorter than the transfer -> Invalid Field."""
    buf = (C.c_uint8 * 512)()
    cpl = ssd.submit(nvme.IO_READ, slba=0, nlb=1, buf=buf)   # 2 blocks, 1 buffer
    assert cpl.status == nvme.SC_INVALID_FIELD
    assert ssd.submit(nvme.IO_WRITE, slba=0, nlb=0).status == nvme.SC_INVALID_FIELD


def test_unsupported_log_page(ssd):
    """TC-CMD-11: Get Log Page with an unsupported LID."""
    buf = (C.c_uint8 * 512)()
    cpl = ssd.submit(nvme.ADMIN_GET_LOG_PAGE, admin=True, cdw10=0x7E, buf=buf)
    assert cpl.status == nvme.SC_INVALID_FIELD


def test_command_id_echoed(ssd):
    """TC-CMD-12: completion carries the submitted command identifier."""
    cids = {ssd.flush().cid for _ in range(5)}
    assert len(cids) == 5


def test_flush(ssd):
    """TC-CMD-13: FLUSH succeeds (write-through design)."""
    assert ssd.write(3, pattern(3, 1)).ok
    assert ssd.flush().ok


def test_deallocate_multiple_ranges(ssd):
    """TC-CMD-14: DSM deallocate with several ranges reads back zeros."""
    assert ssd.write(0, b"\x5A" * 512 * 32).ok
    assert ssd.deallocate([(0, 4), (10, 2), (31, 1)]).ok
    data = ssd.read(0, 32).data
    for lba in range(32):
        block = data[lba * 512:(lba + 1) * 512]
        trimmed = lba < 4 or lba in (10, 11, 31)
        assert block == (bytes(512) if trimmed else b"\x5A" * 512), lba


def test_deallocate_invalid_range_is_atomic(ssd):
    """TC-CMD-15: one bad range rejects the whole DSM command."""
    assert ssd.write(0, b"\x5A" * 512 * 4).ok
    cpl = ssd.deallocate([(0, 4), (1530, 10)])
    assert cpl.status == nvme.SC_LBA_OUT_OF_RANGE
    assert ssd.read(0, 4).data == b"\x5A" * 512 * 4


def test_not_ready_while_powered_off(ssd):
    """TC-CMD-16: commands during power-off return Namespace Not Ready."""
    ssd.shutdown()
    assert ssd.read(0).status == nvme.SC_NS_NOT_READY
    assert ssd.submit(nvme.ADMIN_IDENTIFY, admin=True, cdw10=1).status == nvme.SC_NS_NOT_READY
    ssd.power_on()
    assert ssd.read(0).ok


def test_smart_host_counters(ssd):
    """TC-CMD-17: SMART host command and data unit counters."""
    before = ssd.smart()
    for i in range(10):
        assert ssd.write(i * 8, bytes(512 * 8)).ok
    assert ssd.read(0, 8).ok
    after = ssd.smart()
    assert after.host_write_commands - before.host_write_commands == 10
    assert after.host_read_commands - before.host_read_commands == 1
    assert after.data_units_written == 1          # 80 blocks -> rounds up to 1
    assert after.critical_warning == 0
    assert after.available_spare >= after.available_spare_threshold
