"""NVMe constants (mirrors firmware/include/nvme.h) and status helpers."""

ADMIN_GET_LOG_PAGE = 0x02
ADMIN_IDENTIFY = 0x06

IO_FLUSH = 0x00
IO_WRITE = 0x01
IO_READ = 0x02
IO_DSM = 0x09

CNS_NAMESPACE = 0x00
CNS_CONTROLLER = 0x01
LOG_SMART = 0x02

SC_SUCCESS = 0x0000
SC_INVALID_OPCODE = 0x0001
SC_INVALID_FIELD = 0x0002
SC_ABORT_POWER_LOSS = 0x0005
SC_INTERNAL = 0x0006
SC_INVALID_NS = 0x000B
SC_NS_WRITE_PROTECTED = 0x0020
SC_LBA_OUT_OF_RANGE = 0x0080
SC_CAPACITY_EXCEEDED = 0x0081
SC_NS_NOT_READY = 0x0082
SC_WRITE_FAULT = 0x0280
SC_UNRECOVERED_READ = 0x0281

STATUS_NAMES = {v: k[3:] for k, v in globals().items() if k.startswith("SC_")}


def status_name(status: int) -> str:
    return STATUS_NAMES.get(status, f"0x{status:04X}")


def sct(status: int) -> int:
    """Status Code Type: 0 generic, 1 command specific, 2 media/data integrity."""
    return (status >> 8) & 0x7


class NvmeError(RuntimeError):
    def __init__(self, cpl):
        super().__init__(f"command {cpl.cid} failed: {status_name(cpl.status)}")
        self.status = cpl.status


def check(cpl):
    if cpl.status != SC_SUCCESS:
        raise NvmeError(cpl)
    return cpl
