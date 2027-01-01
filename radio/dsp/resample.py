# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate the fixed 125-phase, 5-tap 30.72 -> 20 MS/s table."""

from __future__ import annotations

import math

INPUT_RATE_RATIO = 192
OUTPUT_RATE_RATIO = 125
TAPS = 5
RADIUS = TAPS // 2
WEIGHT_Q = 13
WEIGHT_ONE = 1 << WEIGHT_Q
CUTOFF = 10.0 / 30.72


def blackman(position: float) -> float:
    if position <= -1.0 or position >= 1.0:
        return 0.0
    return 0.42 + 0.5 * math.cos(math.pi * position) + 0.08 * math.cos(2.0 * math.pi * position)


def sinc(value: float) -> float:
    if abs(value) < 1.0e-12:
        return 1.0
    angle = math.pi * value
    return math.sin(angle) / angle


def phase_weights() -> list[list[int]]:
    rows: list[list[int]] = []
    for phase in range(OUTPUT_RATE_RATIO):
        fractional = phase / OUTPUT_RATE_RATIO
        values: list[float] = []
        for tap in range(TAPS):
            distance = (tap - RADIUS) - fractional
            values.append(2.0 * CUTOFF * sinc(2.0 * CUTOFF * distance) * blackman(distance / (RADIUS + 1)))
        total = sum(values)
        rows.append([round(value / total * WEIGHT_ONE) for value in values])
    return rows
