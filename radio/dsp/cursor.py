# SPDX-License-Identifier: GPL-3.0-or-later
"""Producer cursor and statistics layout shared by the resident scheduler and M7."""

from __future__ import annotations

from . import resident as rx

BASE, SIZE = 0x6E100, 0x100
assert rx.BASE + rx.SIZE == BASE and BASE + SIZE <= rx.S
# Reserve guards around the address returned by the four-byte DMA read.
WORD = BASE + 0x8C
CANARY = 0x5A15D37B
GUARDS = tuple(range(WORD - 12, WORD, 4)) + tuple(range(WORD + 4, WORD + 20, 4))
POINTER = 0x5002005C  # RXDFE hardware producer register
LENGTH = rx.ingest.N3_Q3_RING_BYTES
assert WORD % 16 == POINTER % 16 == 12
