"""Сохраняет диагностический дамп PetBox через USB Serial/JTAG."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import math
import time
import wave
import zlib
from pathlib import Path

import serial


RATE = 16000
MAX_TRACK_FRAMES = 30 * RATE


class ProbeNotReady(RuntimeError):
    pass


def read_line(port, deadline):
    """Сохраняет фрагменты строки при паузах USB до перевода строки."""
    line = bytearray()
    while time.monotonic() < deadline:
        fragment = port.readline()
        if not fragment and not line:
            break
        line.extend(fragment)
        if line.endswith(b"\n"):
            return bytes(line).strip()
    return b""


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


def load_track(path):
    with wave.open(str(path), "rb") as source:
        frames = source.getnframes()
        if (source.getnchannels(), source.getsampwidth(), source.getframerate()) != (1, 2, RATE):
            raise ValueError("Для трека нужен моно WAV PCM16, 16000 Гц")
        if not 0 < frames <= MAX_TRACK_FRAMES:
            raise ValueError("Длина трека должна быть больше нуля и не больше 30 секунд")
        pcm = source.readframes(frames)
        if len(pcm) != frames * 2:
            raise ValueError("Файл WAV обрезан")
        return pcm


def exchange(port, command, seconds, channels=4, volume=50, dsp=0, gain=12, continuous=False, on_start=None,
             log=None, track=b"", wake_threshold=0, votes=0, pause_gate=False, mic_delay=None, counts_only=False,
             analog_reference=False):
    deadline = time.monotonic() + 10
    next_ping = 0
    while time.monotonic() < deadline:
        now = time.monotonic()
        if now >= next_ping:
            port.write(b"\nping\n")
            next_ping = now + 0.6
        line = read_line(port, deadline)
        if line == b"PETREADY":
            break
        if line and log:
            log.write(line.decode("utf-8", errors="replace") + "\n")
            log.flush()
    else:
        raise ProbeNotReady("Нет ответа от диагностической прошивки")
    uploading = bool(track)
    if uploading and command == "music":
        command = "music-pcm"
    extended = mic_delay is not None or counts_only or analog_reference
    args = "{} {} {} {} {} {}".format(command, seconds, volume, dsp, gain, int(continuous))
    if uploading or wake_threshold or extended:
        args += " {}".format(wake_threshold)
    if uploading or extended:
        checksum = zlib.adler32(track) if uploading else 0
        args += " {} {:08x}".format(len(track) // 2, checksum)
    if votes or pause_gate or extended:
        args += " {}".format(votes)
    if pause_gate or extended:
        args += " {}".format(int(pause_gate))
    if extended:
        args += " {}".format(mic_delay if mic_delay is not None else -1)
    if counts_only or analog_reference:
        args += " {}".format(int(counts_only))
    if analog_reference:
        args += " 1"
    port.write((args + "\n").encode("ascii"))
    deadline = time.monotonic() + (60 if uploading else seconds + 45)
    uploaded_bytes = 0
    data = None
    frame_bytes = channels * 2
    while time.monotonic() < deadline:
        line = read_line(port, deadline)
        if line and log:
            log.write(line.decode("utf-8", errors="replace") + "\n")
            log.flush()
        if line.startswith(b"PETTRACK "):
            _, size_text = line.split()
            size = int(size_text)
            if not 0 < size <= min(192, len(track) - uploaded_bytes) or size % 2:
                raise RuntimeError("Неверный размер порции трека")
            end = uploaded_bytes + size
            if port.write(track[uploaded_bytes:end]) != size:
                raise RuntimeError("Неполная передача трека")
            uploaded_bytes = end
        elif line == b"PETSTART":
            if uploaded_bytes != len(track):
                raise RuntimeError("Захват начался до передачи трека")
            if uploading:
                deadline = time.monotonic() + seconds + 45
            if on_start:
                on_start()
        elif line.startswith(b"PETAUDIO "):
            print(line.decode("ascii"))
        elif line.startswith(b"PETRAW "):
            _, size_text, checksum = line.split()
            size = int(size_text)
            if not 0 <= size <= seconds * RATE * frame_bytes or size % frame_bytes:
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
    parser.add_argument("command", choices=("raw-on", "raw-off", "tone-on", "tone-off", "loop-on", "loop-off",
                                            "stats", "music", "wake", "wake-pcm", "reply", "gateway-pcm", "gateway-stream", "music-cmd-pcm",
                                            "music-recov-pcm"))
    parser.add_argument("--seconds", type=int, default=10, choices=range(1, 31))
    parser.add_argument("--out", type=Path, help="Путь для диагностического WAV")
    parser.add_argument("--volume", type=int, default=50, choices=range(101), metavar="0..100")
    parser.add_argument("--dsp", type=int, default=0, choices=range(30), metavar="0..29")
    parser.add_argument("--gain", type=int, default=12, choices=range(12, 31, 3), metavar="12..30")
    parser.add_argument("--mic-delay", type=int, choices=range(129), metavar="0..128", help="Задержка микрофонов, отсчёты")
    parser.add_argument("--reference", choices=("digital", "analog"), default="digital", help="Источник опоры AEC")
    parser.add_argument("--continuous", action="store_true", help="Непрерывная подача выхода AEC в WakeNet")
    parser.add_argument("--counts-only", action="store_true", help="Счётчики длительной пробы без WAV")
    parser.add_argument("--wake-threshold", type=int, default=0, metavar="40..99",
                        help="Порог модели в сотых долях, по умолчанию штатный")
    parser.add_argument("--reset", action="store_true", help="Перезапуск платы перед захватом")
    parser.add_argument("--track", type=Path, help="Моно WAV PCM16, 16000 Гц для пробы музыки, речи или цифрового запроса шлюза")
    parser.add_argument("--votes", type=int, default=0, choices=range(3, 16), metavar="3..15")
    parser.add_argument("--pause-gate", action="store_true", help="Зачёт голоса только в естественных паузах ответа")
    parser.add_argument("--play", type=Path, help="Контрольный WAV с ПК")
    parser.add_argument("--endpoint", help="Точный идентификатор аудиовыхода Windows")
    parser.add_argument("--delay", type=float, default=2, help="Пауза перед воспроизведением, с")
    parser.add_argument("--level-db", type=float, default=0, help="Ослабление контрольного WAV, дБ")
    parser.add_argument("--log", type=argparse.FileType("w", encoding="utf-8"), help="Журнал текстовых строк USB")
    args = parser.parse_args()
    gateway = args.command in ("gateway-pcm", "gateway-stream", "music-cmd-pcm", "music-recov-pcm")
    speech = args.command in ("music", "wake", "wake-pcm", "reply")
    recording = (speech and not args.counts_only) or args.command.startswith(("raw", "loop"))
    counts_supported = args.command == "wake-pcm" or (args.command == "music" and args.continuous)
    if args.counts_only and (not counts_supported or args.out):
        parser.error("--counts-only используется с wake-pcm или music --continuous без --out")
    if recording and args.out is None:
        parser.error("Для сырой записи нужен путь --out")
    if args.wake_threshold and (not speech or not 40 <= args.wake_threshold <= 99):
        parser.error("--wake-threshold принимает 40..99 в пробах речи")
    if args.track and args.command not in ("music", "wake-pcm", "reply", "gateway-pcm", "gateway-stream", "music-cmd-pcm", "music-recov-pcm"):
        parser.error("--track используется с music, wake-pcm, reply или цифровым запросом шлюза")
    if gateway and (not args.track or args.play or args.out or args.continuous or args.dsp or args.wake_threshold or
            args.mic_delay is not None or args.counts_only or args.reference != "digital"):
        parser.error("Для цифрового запроса шлюза нужен только --track, акустический захват недоступен")
    if args.command == "reply" and not args.track:
        parser.error("Для reply нужен --track")
    if args.command == "reply" and (args.continuous or args.wake_threshold):
        parser.error("Проба reply принимает обычную речь без WakeNet")
    if args.dsp in (18, 19, 22, 28) and (args.command != "music" or not args.continuous):
        parser.error("Режимы AFE используются с music --continuous")
    if args.dsp in (25, 26) and args.command != "reply":
        parser.error("Режимы 25 и 26 используются только в пробе reply")
    if args.dsp == 27 and (args.command != "music" or not args.continuous):
        parser.error("Режим рабочего профиля 27 используется с music --continuous")
    if args.dsp == 29 and args.command != "music":
        parser.error("Режим 29 используется только в пробе music")
    if args.reference == "analog" and (args.command not in ("music", "reply") or args.dsp == 27):
        parser.error("Аналоговая опора используется в диагностических режимах music и reply")
    if args.mic_delay is not None and args.command not in ("music", "reply"):
        parser.error("--mic-delay используется с music и reply")
    if (args.votes or args.pause_gate) and args.command != "reply":
        parser.error("--votes и --pause-gate используются с reply")
    if args.command == "wake-pcm" and (not args.track or args.play):
        parser.error("Для wake-pcm нужен --track, акустический --play недоступен")
    try:
        track = load_track(args.track) if args.track else b""
    except (OSError, EOFError, ValueError, wave.Error) as error:
        parser.error(str(error))

    if bool(args.play) != bool(args.endpoint):
        parser.error("--play и --endpoint задаются вместе")
    if args.play and not (math.isfinite(args.delay) and 0 <= args.delay < args.seconds and
            math.isfinite(args.level_db) and args.level_db <= 0):
        parser.error("Пауза должна укладываться в захват, уровень не выше 0 дБ")

    channels = 7 if speech else 4
    start = None
    playback = None
    with ThreadPoolExecutor(max_workers=1) as pool:
        if args.play:
            from audio_acoustic import play

            def start():
                nonlocal playback
                playback = pool.submit(play, args.play, args.endpoint, args.delay, args.level_db, False)

        for attempt in range(2):
            port = serial.Serial(baudrate=115200, timeout=0.25, write_timeout=2)
            port.port = args.port
            port.dtr = port.rts = False
            with port:
                if args.reset and not attempt:
                    port.dtr = False
                    port.rts = True
                    time.sleep(0.15)
                    port.rts = False
                    time.sleep(2.5)
                try:
                    data = exchange(port, args.command, args.seconds, channels, args.volume, args.dsp, args.gain,
                                    args.continuous, start, args.log, track, args.wake_threshold, args.votes,
                                    args.pause_gate, args.mic_delay, args.counts_only, args.reference == "analog")
                    break
                except ProbeNotReady:
                    if attempt:
                        raise
        if args.play:
            if playback is None:
                raise RuntimeError("Устройство не объявило начало акустического захвата")
            playback.result()
    if recording:
        if not data:
            raise RuntimeError("Сырой захват не начался или не прочитал ни одного блока")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        save_wav(args.out, data, channels)
        tracks = ("mic1", "mic2", "reference", "clean", "wake", "request", "flags")
        slots = enumerate(tracks) if speech else ((1, "mic1"), (3, "mic2"))
        for slot, label in slots:
            mono = b"".join(data[index:index + 2] for index in range(2 * slot, len(data), channels * 2))
            save_wav(args.out.with_name("{}-{}.wav".format(args.out.stem, label)), mono, 1)
        print("{}: {:.2f} с, каналов {}".format(args.out, len(data) / (channels * 2 * RATE), channels))


if __name__ == "__main__":
    main()
