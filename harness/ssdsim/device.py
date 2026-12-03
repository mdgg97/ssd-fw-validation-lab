"""ctypes binding for libssdsim.so - the device under test (DUT).

The Python side plays the role of the host: it builds NVMe commands,
submits them on the admin or I/O path and checks completions, just like
a test tool talking to a real drive through a driver.
"""
from __future__ import annotations

import ctypes as C
import os
from dataclasses import dataclass
from pathlib import Path

from . import nvme

_LIB = None


def _lib_path() -> Path:
    env = os.environ.get("SSDSIM_LIB")
    if env:
        return Path(env)
    root = Path(__file__).resolve().parents[2]
    return root / "build" / "libssdsim.so"


class SimConfig(C.Structure):
    _fields_ = [
        ("endurance", C.c_uint32),
        ("factory_bad_blocks", C.c_uint32),
        ("read_noise_ppm", C.c_uint32),
        ("seed", C.c_uint32),
        ("static_wl", C.c_uint32),
    ]


class Geometry(C.Structure):
    _fields_ = [
        ("page_size", C.c_uint32),
        ("pages_per_block", C.c_uint32),
        ("num_blocks", C.c_uint32),
        ("num_lbas", C.c_uint32),
        ("mdts_blocks", C.c_uint32),
    ]


class NvmeCmd(C.Structure):
    _fields_ = [
        ("opcode", C.c_uint8),
        ("rsvd", C.c_uint8),
        ("cid", C.c_uint16),
        ("nsid", C.c_uint32),
        ("slba", C.c_uint64),
        ("nlb", C.c_uint32),
        ("cdw10", C.c_uint32),
        ("buf", C.c_void_p),
        ("buf_len", C.c_uint32),
        ("rsvd2", C.c_uint32),
    ]


class NvmeCpl(C.Structure):
    _fields_ = [("result", C.c_uint32), ("cid", C.c_uint16), ("status", C.c_uint16)]


class IdCtrl(C.Structure):
    _fields_ = [
        ("sn", C.c_char * 20),
        ("mn", C.c_char * 40),
        ("fr", C.c_char * 8),
        ("nn", C.c_uint32),
        ("mdts_blocks", C.c_uint32),
        ("vwc", C.c_uint8),
        ("rsvd", C.c_uint8 * 3),
    ]


class IdNs(C.Structure):
    _fields_ = [
        ("nsze", C.c_uint64),
        ("ncap", C.c_uint64),
        ("nuse", C.c_uint64),
        ("lba_size", C.c_uint32),
        ("rsvd", C.c_uint32),
    ]


class SmartLog(C.Structure):
    _fields_ = [
        ("critical_warning", C.c_uint8),
        ("available_spare", C.c_uint8),
        ("available_spare_threshold", C.c_uint8),
        ("percentage_used", C.c_uint8),
        ("rsvd", C.c_uint32),
        ("data_units_read", C.c_uint64),
        ("data_units_written", C.c_uint64),
        ("host_read_commands", C.c_uint64),
        ("host_write_commands", C.c_uint64),
        ("power_cycles", C.c_uint64),
        ("unsafe_shutdowns", C.c_uint64),
        ("media_errors", C.c_uint64),
        ("nand_page_writes", C.c_uint64),
        ("host_page_writes", C.c_uint64),
        ("gc_runs", C.c_uint64),
        ("wl_runs", C.c_uint64),
        ("read_reclaims", C.c_uint64),
        ("ecc_corrected_bits", C.c_uint64),
        ("grown_bad_blocks", C.c_uint64),
        ("bad_blocks_total", C.c_uint64),
        ("erase_count_min", C.c_uint32),
        ("erase_count_max", C.c_uint32),
        ("erase_count_avg", C.c_uint32),
        ("rsvd2", C.c_uint32),
    ]

    def as_dict(self) -> dict:
        d = {name: getattr(self, name) for name, _ in self._fields_ if not name.startswith("rsvd")}
        hw = self.host_page_writes
        d["write_amplification"] = round(self.nand_page_writes / hw, 3) if hw else 0.0
        return d


class DsmRange(C.Structure):
    _fields_ = [("cattr", C.c_uint32), ("nlb", C.c_uint32), ("slba", C.c_uint64)]


def load_library() -> C.CDLL:
    global _LIB
    if _LIB is not None:
        return _LIB
    path = _lib_path()
    if not path.exists():
        raise FileNotFoundError(f"{path} not found - run 'make lib' first")
    lib = C.CDLL(str(path))
    P = C.c_void_p
    sig = {
        "sim_create": (P, [C.POINTER(SimConfig)]),
        "sim_destroy": (None, [P]),
        "sim_geometry": (None, [C.POINTER(Geometry)]),
        "sim_trace_open": (C.c_int, [P, C.c_char_p]),
        "sim_trace_close": (None, [P]),
        "sim_power_on": (C.c_int, [P]),
        "sim_shutdown": (None, [P]),
        "sim_power_loss": (None, [P]),
        "sim_is_ready": (C.c_int, [P]),
        "nvme_admin": (C.c_uint16, [P, C.POINTER(NvmeCmd), C.POINTER(NvmeCpl)]),
        "nvme_io": (C.c_uint16, [P, C.POINTER(NvmeCmd), C.POINTER(NvmeCpl)]),
        "sim_inject_power_loss": (None, [P, C.c_uint32]),
        "sim_inject_program_fail": (None, [P, C.c_uint32]),
        "sim_inject_erase_fail": (None, [P, C.c_uint32]),
        "sim_set_read_noise": (None, [P, C.c_uint32]),
        "sim_flip_bits": (None, [P, C.c_uint32, C.c_uint32, C.c_uint32, C.c_uint8]),
        "sim_debug_l2p": (C.c_uint32, [P, C.c_uint32]),
        "sim_debug_erase_count": (C.c_uint32, [P, C.c_uint32]),
        "sim_debug_block_state": (C.c_int, [P, C.c_uint32]),
        "sim_debug_active_block": (C.c_uint32, [P]),
        "sim_debug_consistency": (C.c_int, [P]),
        "sim_time_us": (C.c_uint64, [P]),
    }
    for name, (res, args) in sig.items():
        fn = getattr(lib, name)
        fn.restype = res
        fn.argtypes = args
    _LIB = lib
    return lib


def geometry() -> Geometry:
    g = Geometry()
    load_library().sim_geometry(C.byref(g))
    return g


@dataclass
class Completion:
    cid: int
    status: int
    data: bytes = b""

    @property
    def ok(self) -> bool:
        return self.status == nvme.SC_SUCCESS

    def __repr__(self) -> str:
        return f"Completion(cid={self.cid}, status={nvme.status_name(self.status)})"


class SSD:
    """Host-side handle to one simulated drive."""

    BLOCK_STATES = {0: "FREE", 1: "ACTIVE", 2: "CLOSED", 3: "BAD"}

    def __init__(self, *, seed: int = 1, endurance: int = 3000, factory_bad_blocks: int = 2,
                 read_noise_ppm: int = 0, static_wl: bool = True, trace: str | os.PathLike | None = None):
        self._lib = load_library()
        self.geo = geometry()
        self.config = SimConfig(endurance, factory_bad_blocks, read_noise_ppm, seed, int(static_wl))
        self._h = self._lib.sim_create(C.byref(self.config))
        if not self._h:
            raise RuntimeError("sim_create failed")
        self._cid = 0
        if trace is not None:
            Path(trace).parent.mkdir(parents=True, exist_ok=True)
            if self._lib.sim_trace_open(self._h, str(trace).encode()) != 0:
                raise OSError(f"cannot open trace file {trace}")

    # -- lifecycle --------------------------------------------------------
    def close(self) -> None:
        if self._h:
            self._lib.sim_destroy(self._h)
            self._h = None

    def __enter__(self) -> "SSD":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def __del__(self) -> None:  # pragma: no cover - safety net
        try:
            self.close()
        except Exception:
            pass

    @property
    def lba_size(self) -> int:
        return self.geo.page_size

    @property
    def num_lbas(self) -> int:
        return self.geo.num_lbas

    # -- power ------------------------------------------------------------
    def power_on(self) -> None:
        if self._lib.sim_power_on(self._h) != 0:
            raise RuntimeError("mount failed after power on")

    def shutdown(self) -> None:
        self._lib.sim_shutdown(self._h)

    def power_loss(self) -> None:
        self._lib.sim_power_loss(self._h)

    def power_cycle(self, *, clean: bool = True) -> None:
        self.shutdown() if clean else self.power_loss()
        self.power_on()

    @property
    def ready(self) -> bool:
        return bool(self._lib.sim_is_ready(self._h))

    # -- raw command submission -----------------------------------------
    def _next_cid(self) -> int:
        self._cid = (self._cid + 1) & 0xFFFF
        return self._cid

    def submit(self, opcode: int, *, admin: bool = False, nsid: int = 1, slba: int = 0,
               nlb: int = 0, cdw10: int = 0, buf: C.Array | C.Structure | None = None) -> Completion:
        cmd = NvmeCmd()
        cmd.opcode = opcode
        cmd.cid = self._next_cid()
        cmd.nsid = nsid
        cmd.slba = slba
        cmd.nlb = nlb
        cmd.cdw10 = cdw10
        if buf is not None:
            cmd.buf = C.addressof(buf)
            cmd.buf_len = C.sizeof(buf)
        cpl = NvmeCpl()
        fn = self._lib.nvme_admin if admin else self._lib.nvme_io
        fn(self._h, C.byref(cmd), C.byref(cpl))
        return Completion(cpl.cid, cpl.status)

    # -- I/O commands -----------------------------------------------------
    def write(self, slba: int, data: bytes, *, nsid: int = 1) -> Completion:
        if len(data) % self.lba_size or not data:
            raise ValueError("data must be a non-empty multiple of the LBA size")
        buf = (C.c_uint8 * len(data)).from_buffer_copy(data)
        return self.submit(nvme.IO_WRITE, nsid=nsid, slba=slba, nlb=len(data) // self.lba_size - 1, buf=buf)

    def read(self, slba: int, nblocks: int = 1, *, nsid: int = 1) -> Completion:
        buf = (C.c_uint8 * (nblocks * self.lba_size))()
        cpl = self.submit(nvme.IO_READ, nsid=nsid, slba=slba, nlb=nblocks - 1, buf=buf)
        cpl.data = bytes(buf)
        return cpl

    def flush(self) -> Completion:
        return self.submit(nvme.IO_FLUSH)

    def deallocate(self, ranges: list[tuple[int, int]]) -> Completion:
        """Dataset Management / deallocate. ranges = [(slba, nblocks), ...]"""
        arr = (DsmRange * len(ranges))(*[DsmRange(0, n, s) for s, n in ranges])
        return self.submit(nvme.IO_DSM, cdw10=len(ranges) - 1, buf=arr)

    # -- admin commands ---------------------------------------------------
    def identify_controller(self) -> IdCtrl:
        id_ = IdCtrl()
        cpl = self.submit(nvme.ADMIN_IDENTIFY, admin=True, cdw10=nvme.CNS_CONTROLLER, buf=id_)
        nvme.check(cpl)
        return id_

    def identify_namespace(self, nsid: int = 1) -> IdNs:
        ns = IdNs()
        cpl = self.submit(nvme.ADMIN_IDENTIFY, admin=True, nsid=nsid, cdw10=nvme.CNS_NAMESPACE, buf=ns)
        nvme.check(cpl)
        return ns

    def smart(self) -> SmartLog:
        log = SmartLog()
        cpl = self.submit(nvme.ADMIN_GET_LOG_PAGE, admin=True, cdw10=nvme.LOG_SMART, buf=log)
        nvme.check(cpl)
        return log

    # -- fault injection --------------------------------------------------
    def inject_power_loss(self, nand_ops: int) -> None:
        self._lib.sim_inject_power_loss(self._h, nand_ops)

    def inject_program_fail(self, block: int) -> None:
        self._lib.sim_inject_program_fail(self._h, block)

    def inject_erase_fail(self, block: int) -> None:
        self._lib.sim_inject_erase_fail(self._h, block)

    def set_read_noise(self, ppm: int) -> None:
        self._lib.sim_set_read_noise(self._h, ppm)

    def flip_bits(self, block: int, page: int, offset: int, mask: int) -> None:
        self._lib.sim_flip_bits(self._h, block, page, offset, mask)

    # -- white-box helpers -----------------------------------------------
    def l2p(self, lba: int) -> int:
        return self._lib.sim_debug_l2p(self._h, lba)

    def location(self, lba: int) -> tuple[int, int]:
        ppa = self.l2p(lba)
        if ppa >= 0xFFFFFFFE:
            raise LookupError(f"LBA {lba} is not mapped")
        return divmod(ppa, self.geo.pages_per_block)

    def erase_count(self, block: int) -> int:
        return self._lib.sim_debug_erase_count(self._h, block)

    def erase_counts(self, include_bad: bool = False) -> list[int]:
        return [self.erase_count(b) for b in range(self.geo.num_blocks)
                if include_bad or self.block_state(b) != "BAD"]

    def block_state(self, block: int) -> str:
        return self.BLOCK_STATES.get(self._lib.sim_debug_block_state(self._h, block), "?")

    def active_block(self) -> int:
        return self._lib.sim_debug_active_block(self._h)

    def consistency(self) -> int:
        return self._lib.sim_debug_consistency(self._h)

    @property
    def time_us(self) -> int:
        return self._lib.sim_time_us(self._h)
