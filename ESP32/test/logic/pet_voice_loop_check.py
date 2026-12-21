"""Проверка дыхания, внутренней вибрации и стыка мурчания на штатном PCM."""

import cmath
import math
import re
import statistics
import struct
from pathlib import Path


RATE = 16000
BLOCK = RATE // 40  # 25 мс для оценки громкости нескольких периодов голоса
AUDIO = Path(__file__).resolve().parents[2] / "src" / "audio"


def rms(samples):
    return math.sqrt(statistics.mean(value * value for value in samples))


def main():
    table = (AUDIO / "pet_voice_data.inc").read_text(encoding="ascii")
    entry = re.search(r"VOICE_CLIP\(PURR_LOOP, (\d+), (\d+)\)", table)
    start, count = map(int, entry.groups())
    pcm = struct.unpack_from(f"<{count}h", (AUDIO / "pet_voice.pcm").read_bytes(), 2 * start)
    assert 1.9 <= count / RATE <= 2.25
    levels = [rms(pcm[i:i + BLOCK]) for i in range(0, count - BLOCK + 1, BLOCK)]
    assert min(levels) > max(levels) * 0.1

    # Широкая огибающая выделяет два дыхательных подъема независимо от мелкой вибрации.
    blocks = len(levels)
    breath = [statistics.mean(levels[(i + j) % blocks] for j in range(-5, 6)) for i in range(blocks)]
    threshold = max(breath) * 0.65
    rises = [i for i in range(blocks) if breath[i - 1] < threshold <= breath[i]]
    assert len(rises) == 2
    intervals = [(rises[1] - rises[0]) * BLOCK / RATE, (blocks + rises[0] - rises[1]) * BLOCK / RATE]
    assert all(0.8 <= period <= 1.3 for period in intervals)

    # После удаления дыхания максимум модуляции приходится на спокойную вибрацию.
    flutter = [level / slow - 1 for level, slow in zip(levels, breath)]
    duration = blocks * BLOCK / RATE
    bins = range(math.ceil(2 * duration), math.floor(14 * duration) + 1)
    def magnitude(k):
        return abs(sum(value * cmath.exp(-2j * math.pi * i * k / blocks) for i, value in enumerate(flutter)))

    flutter_hz = max(bins, key=magnitude) / duration
    assert 5.5 <= flutter_hz <= 7.0
    carrier_hz = sum(left <= 0 < right for left, right in zip(pcm, pcm[1:])) * RATE / count
    assert 190 <= carrier_hz <= 250

    # На стыке сохраняются локальные громкость и наклон волны.
    left, right = rms(pcm[-BLOCK:]), rms(pcm[:BLOCK])
    assert max(left, right) < 1.15 * min(left, right)
    slopes = [b - a for edge in (pcm[-32:], pcm[:32]) for a, b in zip(edge, edge[1:])]
    jump = abs(pcm[0] - pcm[-1])
    assert jump < 2 * rms(slopes)
    print(f"purr {count / RATE:.3f} s, breaths {intervals[0]:.2f}/{intervals[1]:.2f} s, "
          f"flutter {flutter_hz:.2f} Hz, carrier {carrier_hz:.1f} Hz, seam {jump}, RMS {left:.0f}/{right:.0f}")


if __name__ == "__main__":
    main()
