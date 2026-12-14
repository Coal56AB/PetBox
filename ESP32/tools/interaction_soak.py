"""Длительная проверка интерфейса PetBox через диагностический USB."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import nullcontext
from datetime import datetime
import math
from pathlib import Path
import re
import struct
import sys
import time
import zlib

import serial


CRASH = re.compile(rb"Guru Meditation|panic'ed|assert failed|Stack canary watchpoint|abort\(\) was called"
                   rb"|task watchdog got triggered|Brownout detector was triggered", re.IGNORECASE)
MEMORY = ("internal", "internal_min", "internal_largest", "psram", "psram_min", "psram_largest",
          "lvgl", "lvgl_largest")
CAROUSEL = ("clock", "player", "settings")
SPEECH_WAITING, SPEECH_ANSWER = 1, 15


class StopRequested(Exception):
    pass


class Stand:
    def __init__(self, port, log, stop_file=None):
        self.port = port
        self.log = log
        self.pending = bytearray()
        self.previous = None
        self.first = None
        self.low = {}
        self.pages = set()
        self.checks = Counter()
        self.stop_file = stop_file

    def check_stop(self):
        if self.stop_file is not None and self.stop_file.exists():
            raise StopRequested

    def report(self, text):
        stamp = datetime.now().astimezone().isoformat(timespec="seconds")
        print(f"{stamp} {text}", file=self.log, flush=True)

    def read_line(self):
        self.pending.extend(self.port.read_until(b"\n", 1024))
        if not self.pending.endswith(b"\n"):
            return b""
        line = bytes(self.pending).strip()
        self.pending.clear()
        return line

    def drain_failure_log(self):
        # Panic header precedes registers and backtrace, sometimes by several USB reads.
        deadline = time.monotonic() + 3
        try:
            while time.monotonic() < deadline:
                line = self.read_line()
                if line:
                    self.report(line.decode("utf-8", errors="replace"))
        except serial.SerialException as error:
            self.report(f"USB отключился при чтении аварийного вывода: {error}")
        if self.pending:
            self.report(self.pending.decode("utf-8", errors="replace"))
            self.pending.clear()

    def exchange(self, command, marker, timeout=4):
        self.port.write((command + "\n").encode("ascii"))
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self.read_line()
            if not line:
                continue
            self.report(line.decode("utf-8", errors="replace"))
            if CRASH.search(line) or (self.previous is not None and b"ESP-ROM:" in line):
                self.drain_failure_log()
                raise RuntimeError("В журнале появилось аварийное сообщение или новый запуск")
            if line.startswith(b"PETERROR"):
                raise RuntimeError(f"Команда {command!r} отклонена")
            start = line.find(marker)
            if start >= 0:
                return line[start:].decode("ascii").split()[1:]
        self.drain_failure_log()
        raise RuntimeError(f"Нет ответа на {command!r} за {timeout} с")

    def health(self):
        fields = dict(item.split("=", 1) for item in self.exchange("health", b"PETHEALTH "))
        for key in fields.keys() - {"page", "carousel", "name"}:
            fields[key] = int(fields[key])
        if self.previous is not None and (
            fields["uptime_ms"] < self.previous["uptime_ms"] or fields["done"] < self.previous["done"]
        ):
            raise RuntimeError("Сброшены счетчики времени работы или касаний")
        if fields["uptime_ms"] - fields["ui_ms"] > 3000:
            raise RuntimeError("Графическая задача более трех секунд не обновляла снимок")
        self.previous = fields
        if fields["page"] not in ("starting", "transition"):
            self.pages.add(fields["page"])
            if self.first is None:
                self.first = fields
            for key in MEMORY:
                self.low[key] = min(fields[key], self.low.get(key, fields[key]))
        return fields

    def expect(self, timeout=4, poll=0.18, **expected):
        deadline = time.monotonic() + timeout
        while True:
            if "done" not in expected:
                self.check_stop()
            fields = self.health()
            if all(fields.get(key) == value for key, value in expected.items()):
                return fields
            if time.monotonic() >= deadline:
                actual = {key: fields.get(key) for key in expected}
                raise RuntimeError(f"Ожидалось {expected}, получено {actual}")
            time.sleep(min(poll, max(0, deadline - time.monotonic())))

    def gesture(self, x, y, end_x, end_y, ms):
        self.check_stop()
        fields = self.exchange(f"gesture {x} {y} {end_x} {end_y} {ms}", b"PETGESTURE ")
        gesture_id = int(fields[0].split("=", 1)[1])
        released = self.expect(timeout=ms / 1000 + 4, done=gesture_id)
        self.check_stop()
        return released

    def touch(self, x, y, ms=110, **expected):
        self.gesture(x, y, x, y, ms)
        if expected:
            self.expect(**expected)

    def swipe(self, direction, page, axis=180):
        start, end = {
            "left": ((295, axis), (65, axis)), "right": ((65, axis), (295, axis)),
            "up": ((165, 295), (165, 65)), "down": ((165, 65), (165, 295)),
        }[direction]
        self.gesture(*start, *end, 320)
        self.expect(page=page)

    def initialized(self):
        deadline = time.monotonic() + 8
        state = self.health()
        while state["page"] == "starting" and time.monotonic() < deadline:
            self.check_stop()
            time.sleep(0.18)
            state = self.health()
        if state["page"] == "starting":
            raise RuntimeError("Интерфейс не завершил запуск")
        return state

    def utility(self, destination):
        state = self.initialized()
        page = state["page"]
        if page == "face":
            if state["sleep"]:
                self.touch(180, 160, sleep=0)
            page = "player" if state["audio"] == 2 else state["carousel"]
            self.swipe("right", page)
        if page not in CAROUSEL:
            raise RuntimeError(f"Для перехода к {destination} откройте лицо или карусель. Сейчас {page}")
        if page != destination:
            forward = CAROUSEL[(CAROUSEL.index(page) + 1) % len(CAROUSEL)]
            self.swipe("up" if destination == forward else "down", destination)

    def wait(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.check_stop()
            self.health()
            time.sleep(min(2, max(0, deadline - time.monotonic())))

    def frame(self, path):
        size, checksum, swapped = self.exchange("frame", b"PETFRAME ")
        if int(size) != 360 * 360 * 2:
            raise RuntimeError(f"Неверный размер кадра {size}")
        data = bytearray()
        deadline = time.monotonic() + 15
        while len(data) < int(size) and time.monotonic() < deadline:
            data.extend(self.port.read(min(8192, int(size) - len(data))))
        if len(data) != int(size) or zlib.adler32(data) != int(checksum, 16):
            raise RuntimeError("Неполный или повреждённый кадр")
        for line in (b"", b"PETDONE"):
            if self.port.readline().strip() != line:
                raise RuntimeError("Не получено подтверждение конца кадра")

        def chunk(name, content):
            return struct.pack(">I", len(content)) + name + content + struct.pack(">I", zlib.crc32(name + content))

        pixels = bytearray()
        for row in range(360):
            pixels.append(0)
            for offset in range(row * 720, (row + 1) * 720, 2):
                color = int.from_bytes(data[offset:offset + 2], "big" if swapped == "1" else "little")
                pixels.extend(((color >> 11) * 255 // 31, ((color >> 5) & 63) * 255 // 63,
                               (color & 31) * 255 // 31))
        header = struct.pack(">IIBBBBB", 360, 360, 8, 2, 0, 0, 0)
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                         chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))

    def summary(self):
        if not self.first:
            return
        self.report(f"Страницы {', '.join(sorted(self.pages))}")
        self.report(f"Сценарии {dict(self.checks)}")
        self.report(f"Uptime {self.first['uptime_ms']} - {self.previous['uptime_ms']} мс")
        for key in MEMORY:
            self.report(f"{key} байт: начало={self.first[key]} минимум={self.low[key]} конец={self.previous[key]}")


def face_and_messages(stand):
    stand.utility("clock")
    stand.swipe("left", "face")
    stand.touch(115, 150, page="face")
    stand.touch(242, 152, ms=900, page="face")
    stand.swipe("left", "messages")
    stand.swipe("right", "face")


def clock_and_timer(stand):
    stand.utility("clock")
    stand.touch(122, 279, page="alarms")
    stand.swipe("right", "clock")
    stand.touch(256, 279, page="timer")
    stand.touch(231, 103)
    stand.touch(180, 270, stopwatch=1)
    stand.wait(1)
    stand.touch(218, 270, stopwatch=0)
    stand.touch(142, 276, stopwatch=0)
    stand.touch(118, 103)
    stand.touch(180, 282, timer=1)
    stand.touch(142, 282, timer=0)
    stand.swipe("right", "clock")
    stand.touch(180, 165, ms=950, page="clock_settings")
    stand.touch(180, 174, page="clock_mode")
    stand.swipe("right", "clock_settings")
    stand.touch(180, 260, page="weather")
    stand.swipe("right", "clock_settings")
    stand.swipe("right", "clock")


def settings(stand):
    stand.utility("settings")
    stand.touch(110, 112, page="pet_settings")
    stand.touch(180, 112, page="pet_name")
    stand.swipe("right", "pet_settings")
    stand.touch(113, 182, page="palette")
    stand.swipe("right", "pet_settings")
    stand.swipe("right", "settings")
    stand.touch(246, 112, page="sound_settings")
    stand.touch(180, 305, page="night")
    stand.swipe("right", "sound_settings")
    stand.swipe("right", "settings", axis=96)
    stand.touch(110, 225, page="connections")
    stand.touch(180, 142, page="network")
    stand.swipe("right", "connections")
    stand.swipe("right", "settings")
    stand.touch(246, 225, page="device_settings")
    stand.touch(180, 294, page="diagnostics")
    stand.swipe("right", "device_settings")
    stand.swipe("right", "settings", axis=96)


def extended_settings(stand):
    stand.utility("settings")
    stand.touch(110, 225, page="connections")
    for y, page in ((190, "music_login"), (238, "remote_access"), (286, "network_setup")):
        stand.touch(180, y, page=page)
        stand.swipe("right", "connections")
    stand.swipe("right", "settings")
    stand.touch(246, 225, page="device_settings")
    stand.touch(180, 245, page="date_editor")
    stand.swipe("right", "device_settings")
    stand.touch(180, 294, page="diagnostics")
    stand.touch(238, 258, page="backup")
    stand.swipe("right", "diagnostics")
    stand.swipe("right", "device_settings")
    stand.swipe("right", "settings", axis=96)


def player(stand):
    stand.utility("player")
    stand.touch(180, 104, ms=950, page="player_settings")
    stand.swipe("right", "player", axis=96)
    stand.touch(180, 314, page="tracks")
    stand.swipe("right", "player")


def carousel(stand):
    for index, page in enumerate(CAROUSEL):
        stand.utility(page)
        stand.swipe("left", "face")
        stand.swipe("right", page)
        stand.swipe("up", CAROUSEL[(index + 1) % len(CAROUSEL)])
        stand.swipe("down", page)


def music(stand):
    stand.utility("player")
    if stand.health()["audio"] == 2:
        raise RuntimeError("Для проверки пуска остановите уже играющую музыку")
    stand.touch(180, 255)
    stand.expect(timeout=25, audio=2)
    stand.wait(2.5)
    stand.touch(244, 255, audio=2)
    stand.wait(2.5)
    if stand.health()["audio"] == 2:
        stand.touch(180, 255)
    stand.expect(audio=0)
    stand.wait(0.35)
    stand.expect(audio=0)


SCENARIOS = {"face": face_and_messages, "clock": clock_and_timer, "settings": settings, "player": player,
             "music": music, "extended_settings": extended_settings, "carousel": carousel}


def acoustic(stand, wav, endpoint, origin="face", destination=None):
    from audio_acoustic import play

    stand.utility(origin if origin in CAROUSEL else "clock")
    if origin in ("face", "messages"):
        stand.swipe("left", "face")
    if origin == "messages":
        stand.swipe("left", "messages")
    with ThreadPoolExecutor(1) as audio:
        playback = audio.submit(play, wav, endpoint, 0, 0)
        stand.expect(timeout=25, page="speech")
        playback.result()
    if destination is None:
        stand.expect(timeout=35, speech=SPEECH_ANSWER)
        stand.expect(timeout=30, speech=SPEECH_WAITING)
        stand.touch(180, 315)
    stand.expect(timeout=60, page=destination or origin)
    if destination is None and origin == "messages":
        stand.swipe("right", "face")


def recorder(stand, wav, endpoint):
    acoustic(stand, wav, endpoint, destination="recorder")
    stand.touch(175, 302, page="archive")
    stand.swipe("right", "recorder")
    stand.swipe("left", "face")


def sleep_and_wake(stand, origin, timeout, frames):
    stand.utility("clock")
    stand.swipe("left", "face")
    if origin == "messages":
        stand.swipe("left", "messages")
    if frames:
        stand.frame(frames / f"{origin}-before.png")
    stand.expect(timeout=timeout, poll=2, page="face", sleep=1)
    if frames:
        stand.frame(frames / f"{origin}-sleep.png")
    stand.touch(180, 160, page="face", sleep=0)
    if frames:
        stand.frame(frames / f"{origin}-awake.png")


def run(stand, args):
    if args.command == "status":
        stand.health()
        return
    if args.command == "frame":
        stand.frame(args.path)
        return
    if args.command == "gesture":
        stand.initialized()
        if args.end is None:
            args.end = (args.x, args.y)
        if args.frame_span:
            stand.exchange("frame-span begin", b"PETSPAN ")
        stand.gesture(args.x, args.y, *args.end, args.ms)
        stand.wait(0.4)
        if args.frame_span:
            fields = dict(item.split("=", 1) for item in stand.exchange("frame-span end", b"PETSPAN "))
            frames, elapsed = int(fields["frames"]), int(fields["elapsed_us"])
            if frames < 2 or not elapsed:
                raise RuntimeError("За время жеста передано меньше двух кадров")
            stand.report(f"{(frames - 1) * 1_000_000 / elapsed:.1f} кадр/с, наибольшая пауза "
                         f"{int(fields['max_gap_us']) / 1000:.1f} мс")
        return
    if args.command == "sleep":
        sleep_and_wake(stand, args.origin, args.timeout, args.frames)
        stand.checks[f"sleep/{args.origin}"] += 1
        return
    deadline = time.monotonic() + args.seconds
    while True:
        stand.check_stop()
        for name in args.scenarios:
            stand.report(f"Сценарий {name}")
            SCENARIOS[name](stand)
            stand.checks[name] += 1
            if not args.once and time.monotonic() >= deadline:
                return
        if args.speech_wav:
            origin = args.speech_pages[stand.checks["cycles"] % len(args.speech_pages)]
            stand.report(f"Акустическое обращение со страницы {origin}")
            acoustic(stand, args.speech_wav, args.endpoint, origin)
            stand.checks[f"acoustic/{origin}"] += 1
            if not args.once and time.monotonic() >= deadline:
                return
        if args.recorder_wav:
            stand.report("Акустическое открытие диктофона и просмотр записей")
            recorder(stand, args.recorder_wav, args.endpoint)
            stand.checks["recorder"] += 1
        stand.checks["cycles"] += 1
        stand.report(f"Завершен круг {stand.checks['cycles']}")
        stand.health()
        if args.once:
            return
        stand.wait(min(args.interval, max(0, deadline - time.monotonic())))
        if time.monotonic() >= deadline:
            return


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Порт диагностической сборки, например COM11")
    parser.add_argument("--log", type=Path, help="Путь к журналу, по умолчанию stdout")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status")
    frame = commands.add_parser("frame")
    frame.add_argument("path", type=Path)
    gesture = commands.add_parser("gesture")
    gesture.add_argument("x", type=int)
    gesture.add_argument("y", type=int)
    gesture.add_argument("--end", type=int, nargs=2)
    gesture.add_argument("--ms", type=int, default=110)
    gesture.add_argument("--frame-span", action="store_true", help="Интервалы DMA во время движения экрана")
    sleep = commands.add_parser("sleep")
    sleep.add_argument("origin", choices=("face", "messages"))
    sleep.add_argument("--timeout", type=int, default=2100)
    sleep.add_argument("--frames", type=Path, help="Существующий каталог для кадров до сна, во сне и после касания")
    sleep.add_argument("--stop-file", type=Path, help="Создание файла завершает ожидание сна")
    soak = commands.add_parser("soak")
    soak.add_argument("--seconds", type=float, default=10800)
    soak.add_argument("--interval", type=float, default=15)
    soak.add_argument("--once", action="store_true", help="Однократный проход всех выбранных сценариев")
    soak.add_argument("--scenarios", choices=SCENARIOS, nargs="+", default=["face", "clock", "settings", "player"])
    soak.add_argument("--speech-wav", type=Path, help="WAV с обращением и вопросом о времени, Windows")
    soak.add_argument("--speech-pages", choices=("face", "messages", *CAROUSEL), nargs="+", default=["face"])
    soak.add_argument("--recorder-wav", type=Path, help="WAV с обращением и командой открыть диктофон")
    soak.add_argument("--endpoint", help="Точный идентификатор аудиовыхода Windows")
    soak.add_argument("--stop-file", type=Path, help="Создание файла завершает прогон после отпускания касания")
    args = parser.parse_args()
    if args.command == "soak":
        if not (math.isfinite(args.seconds) and args.seconds > 0 and
                math.isfinite(args.interval) and args.interval >= 0):
            parser.error("Нужны положительная длительность и неотрицательный интервал")
        for wav in (args.speech_wav, args.recorder_wav):
            if wav and (sys.platform != "win32" or not wav.is_file() or not args.endpoint):
                parser.error("Для акустического сценария нужны WAV и --endpoint на Windows")
    try:
        with (args.log.open("a", encoding="utf-8") if args.log else nullcontext(sys.stdout)) as log:
            port = serial.Serial(baudrate=115200, timeout=0.15, write_timeout=2)
            port.port = args.port
            port.dtr = port.rts = False
            with port:
                stand = Stand(port, log, getattr(args, "stop_file", None))
                try:
                    run(stand, args)
                except StopRequested:
                    stand.report("Запрошено завершение прогона")
                except (RuntimeError, ValueError, OSError, KeyError) as error:
                    stand.report(f"Сбой проверки: {error}")
                    raise
                finally:
                    stand.summary()
    except (RuntimeError, ValueError, OSError, KeyError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
