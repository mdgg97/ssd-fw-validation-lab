"""Reference model and data patterns used to verify data integrity."""
from __future__ import annotations

import hashlib
import random


def pattern(lba: int, gen: int, size: int = 512) -> bytes:
    """Unique, self-describing page content for (lba, generation).

    The first 16 bytes carry lba/gen in clear text so a miscompare in a
    trace or hexdump immediately shows which write the data came from.
    """
    head = lba.to_bytes(8, "little") + gen.to_bytes(8, "little")
    body = b""
    seed = head
    while len(body) < size - len(head):
        seed = hashlib.blake2b(seed, digest_size=64).digest()
        body += seed
    return head + body[: size - len(head)]


class ReferenceModel:
    """Expected drive content. Tracks uncertainty after power loss."""

    def __init__(self, num_lbas: int, lba_size: int = 512):
        self.num_lbas = num_lbas
        self.lba_size = lba_size
        self.zero = bytes(lba_size)
        self.data: dict[int, bytes] = {}
        self.gen: dict[int, int] = {}
        # LBA -> set of acceptable contents (in-flight at power loss)
        self.uncertain: dict[int, set[bytes]] = {}

    def expected(self, lba: int) -> bytes:
        return self.data.get(lba, self.zero)

    def next_data(self, lba: int) -> bytes:
        g = self.gen.get(lba, 0) + 1
        self.gen[lba] = g
        return pattern(lba, g, self.lba_size)

    def commit(self, lba: int, data: bytes) -> None:
        self.data[lba] = data
        self.uncertain.pop(lba, None)

    def trim(self, lba: int) -> None:
        self.data.pop(lba, None)
        self.uncertain.pop(lba, None)

    def mark_in_flight(self, lba: int, new: bytes) -> None:
        """A write was interrupted: old or new content are both legal."""
        prev = self.uncertain.get(lba, {self.expected(lba)})
        self.uncertain[lba] = prev | {new}

    def check(self, lba: int, actual: bytes) -> bool:
        if lba in self.uncertain:
            ok = actual in self.uncertain[lba]
            if ok:  # resolve: the drive decided which version survived
                self.data[lba] = actual
                del self.uncertain[lba]
            return ok
        return actual == self.expected(lba)


def describe_miscompare(lba: int, expected: bytes, actual: bytes) -> str:
    def tag(b: bytes) -> str:
        if b == bytes(len(b)):
            return "zeros"
        return f"lba={int.from_bytes(b[:8], 'little')} gen={int.from_bytes(b[8:16], 'little')}"
    first = next((i for i, (x, y) in enumerate(zip(expected, actual)) if x != y), None)
    return f"LBA {lba}: expected [{tag(expected)}] got [{tag(actual)}], first diff at byte {first}"


def rng(seed: int) -> random.Random:
    return random.Random(seed)
