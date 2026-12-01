"""Сохраняет диагностический дамп PetBox через USB Serial/JTAG."""

import argparse
import time
import wave
import zlib
from pathlib import Path

import serial


RATE = 16000
FRAME_BYTES = 8


def read_exact(port, size, deadline):
    data = bytearray()
    while len(data) < size and time.monotonic() < deadline:
        data.extend(port.read(min(16384, size - len(data))))
    if len(data) != size:
        raise RuntimeError("Неполный USB-дамп: {} из {} байт".format(len(data), size))
    return data


def save_wav(path, data, channels):
    with wave.open(str(path), "wb") as target:
        target.setparams((channels, 2, RATE, 0, "NONE", "not compressed"))
        target.writeframes(data)


def exchange(port, command, seconds):
    port.write(b"\nping\n")
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if port.readline().strip() == b"PETREADY":
            break
    else:
        raise RuntimeError("Нет ответа от диагностической прошивки")
    port.write("{} {}\n".format(command, seconds).encode("ascii"))
    deadline = time.monotonic() + seconds + 45
    data = None
    while time.monotonic() < deadline:
        line = port.readline().strip()
        if line.startswith(b"PETAUDIO "):
            print(line.decode("ascii"))
        elif line.startswith(b"PETRAW "):
            _, size_text, checksum = line.split()
            size = int(size_text)
            if not 0 <= size <= seconds * RATE * FRAME_BYTES or size % FRAME_BYTES:
                raise RuntimeError("Неверный размер USB-дампа")
            data = read_exact(port, size, deadline)
            if zlib.adler32(data) != int(checksum, 16):
                raise RuntimeError("Контрольная сумма USB-дампа не совпала")
        elif line.startswith(b"PETERROR "):
            raise RuntimeError(line.decode("ascii"))
        elif line == b"PETDONE":
            return data
    raise RuntimeError("Устройство не завершило диагностическую операцию")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="Последовательный USB-порт, например COM11")
    parser.add_argument("command", choices=("raw-on", "raw-off", "tone-on", "tone-off", "loop-on", "loop-off", "stats"))
    parser.add_argument("--seconds", type=int, default=10, choices=range(1, 31))
    parser.add_argument("--out", type=Path, help="Путь для сырого четырехканального WAV")
    args = parser.parse_args()
    recording = args.command.startswith(("raw", "loop"))
    if recording and args.out is None:
        parser.error("Для сырой записи нужен путь --out")

    with serial.Serial(args.port, 115200, timeout=0.25, write_timeout=2) as port:
        data = exchange(port, args.command, args.seconds)
    if recording:
        if not data:
            raise RuntimeError("Сырой захват не начался или не прочитал ни одного блока")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        save_wav(args.out, data, 4)
        for label, slot in (("mic1", 1), ("mic2", 3)):
            mono = b"".join(data[index:index + 2] for index in range(2 * slot, len(data), FRAME_BYTES))
            save_wav(args.out.with_name("{}-{}.wav".format(args.out.stem, label)), mono, 1)
        print("{}: {:.2f} с, четыре исходных слота и два файла для прослушивания".format(
            args.out, len(data) / (FRAME_BYTES * RATE)))


if __name__ == "__main__":
    main()
