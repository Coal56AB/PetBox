"""Сжатие штатных голосовых подтверждений без изменения отсчетов PCM16."""

import re
import struct
import zlib
from pathlib import Path


def main():
    directory = Path(__file__).resolve().parents[1] / "src" / "audio"
    source = (directory / "action_voice.pcm").read_bytes()
    index = (directory / "action_voice_data.inc").read_text(encoding="utf-8")
    compressed = bytearray()
    entries = []
    position = 0

    # Дельты хранятся двумя плоскостями байтов, отдельно для каждого клипа.
    for name, offset, frames in re.findall(r"ACTION_CLIP\((\w+), (\d+), (\d+)\)", index):
        offset, frames = int(offset), int(frames)
        assert offset == position and frames > 0
        raw = source[offset * 2:(offset + frames) * 2]
        samples = struct.unpack(f"<{frames}H", raw)
        previous = 0
        low, high = bytearray(frames), bytearray(frames)
        for i, sample in enumerate(samples):
            delta = (sample - previous) & 0xFFFF
            low[i], high[i] = delta & 0xFF, delta >> 8
            previous = sample
        clip = zlib.compress(low + high, 9)

        # Обратное преобразование проверяет побайтовое совпадение исходного PCM.
        planes = zlib.decompress(clip)
        restored = bytearray(frames * 2)
        previous = 0
        for i in range(frames):
            previous = (previous + planes[i] + (planes[frames + i] << 8)) & 0xFFFF
            struct.pack_into("<H", restored, 2 * i, previous)
        assert restored == raw
        entries.append(f"ACTION_CLIP({name}, {len(compressed)}, {len(clip)}, {frames})")
        compressed.extend(clip)
        position += frames

    assert position * 2 == len(source)
    (directory / "action_voice.zlib").write_bytes(compressed)
    (directory / "action_voice_zlib_data.inc").write_text(
        "\n".join(entries) + "\n", encoding="utf-8", newline="\n"
    )
    print(f"{len(entries)} clips: {len(source)} -> {len(compressed)} bytes, all PCM verified")


if __name__ == "__main__":
    main()
