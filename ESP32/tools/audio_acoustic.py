"""Подготовка и воспроизведение акустических стимулов стенда PetBox."""

import argparse
from array import array
import base64
import csv
import ctypes as ct
from ctypes import wintypes as wt
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import time
import wave


RATE = 16000
QUERY_ENDPOINT_ID = 0x811
QUERY_ENDPOINT_SIZE = 0x812
WAVE_FORMAT_QUERY = 1
WHDR_DONE = 1
DWORD_PTR = ct.c_size_t

SPEECH_CASES = (
    ("tune", "wake", "Привет, эспэ", 0),
    ("tune", "wake", "Привет, эс пэ", -2),
    ("tune", "wake", "Привет, эспи", 1),
    ("tune", "music", "Следующая мелодия", 0),
    ("tune", "music", "Пауза", -1),
    ("tune", "request", "Расскажи, почему небо голубое", 0),
    ("holdout", "wake", "Привет, эспэ", -1),
    ("holdout", "wake", "Привет, эс пэ", 1),
    ("holdout", "wake", "Привет, эспи", -2),
    ("holdout", "music", "Предыдущая мелодия", 0),
    ("holdout", "music", "Продолжи музыку", 1),
    ("holdout", "request", "Почему зимой дни короче, чем летом", -1),
)

SYNTHESIZE = r"""
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null = [Windows.Media.SpeechSynthesis.SpeechSynthesizer, Windows.Media.SpeechSynthesis, ContentType=WindowsRuntime]
$null = [Windows.Media.SpeechSynthesis.SpeechSynthesisStream, Windows.Media.SpeechSynthesis, ContentType=WindowsRuntime]
$json = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($env:PETBOX_ACOUSTIC_CASES))
$cases = ConvertFrom-Json -InputObject $json
$synth = [Windows.Media.SpeechSynthesis.SpeechSynthesizer]::new()
$voices = [Windows.Media.SpeechSynthesis.SpeechSynthesizer]::AllVoices
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.IsGenericMethodDefinition -and
    $_.GetParameters().Length -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
}
$speechTask = $asTask.MakeGenericMethod([Windows.Media.SpeechSynthesis.SpeechSynthesisStream])
try {
    foreach ($case in $cases) {
        $voice = @($voices | Where-Object DisplayName -eq $case.voice)
        if ($voice.Count -ne 1) {
            throw "Voice '$($case.voice)' is unavailable. Installed: $($voices.DisplayName -join ', ')"
        }
        $synth.Voice = $voice[0]
        $synth.Options.SpeakingRate = $case.rate
        $task = $speechTask.Invoke($null, @($synth.SynthesizeTextToStreamAsync($case.text)))
        $stream = [System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($task.GetAwaiter().GetResult())
        try {
            $file = [System.IO.File]::Create($case.path)
            try {
                $stream.CopyTo($file)
            } finally {
                $file.Dispose()
            }
        } finally {
            $stream.Dispose()
        }
    }
} finally {
    $synth.Dispose()
}
"""


class WaveFormat(ct.Structure):
    _pack_ = 1
    _fields_ = [
        ("tag", wt.WORD), ("channels", wt.WORD), ("rate", wt.DWORD),
        ("bytes_per_second", wt.DWORD), ("frame_bytes", wt.WORD),
        ("bits", wt.WORD), ("extra", wt.WORD),
    ]


class WaveHeader(ct.Structure):
    _fields_ = [
        ("data", ct.c_void_p), ("size", wt.DWORD), ("recorded", wt.DWORD),
        ("user", DWORD_PTR), ("flags", wt.DWORD), ("loops", wt.DWORD),
        ("next", ct.c_void_p), ("reserved", DWORD_PTR),
    ]


class WaveCaps(ct.Structure):
    _fields_ = [
        ("manufacturer", wt.WORD), ("product", wt.WORD), ("version", wt.UINT),
        ("name", wt.WCHAR * 32), ("formats", wt.DWORD), ("channels", wt.WORD),
        ("reserved", wt.WORD), ("support", wt.DWORD),
    ]


def wave_output():
    api = ct.WinDLL("winmm")
    handle = wt.HANDLE
    uint = wt.UINT
    api.waveOutMessage.argtypes = [handle, uint, DWORD_PTR, DWORD_PTR]
    api.waveOutGetDevCapsW.argtypes = [DWORD_PTR, ct.POINTER(WaveCaps), uint]
    api.waveOutOpen.argtypes = [ct.POINTER(handle), uint, ct.POINTER(WaveFormat),
                               DWORD_PTR, DWORD_PTR, wt.DWORD]
    for fn in (api.waveOutPrepareHeader, api.waveOutWrite, api.waveOutUnprepareHeader):
        fn.argtypes = [handle, ct.POINTER(WaveHeader), uint]
    api.waveOutReset.argtypes = api.waveOutClose.argtypes = [handle]
    return api


def output_name(api, index):
    caps = WaveCaps()
    check(api.waveOutGetDevCapsW(index, ct.byref(caps), ct.sizeof(caps)),
          f"Имя аудиовыхода {index}")
    return caps.name


def check(result, operation):
    if result:
        raise RuntimeError(f"{operation}: ошибка WinMM {result}")


def outputs(api):
    """Идентификаторы MMDevice устойчивее индексов waveOut."""
    for index in range(api.waveOutGetNumDevs()):
        size = wt.DWORD()
        check(api.waveOutMessage(index, QUERY_ENDPOINT_SIZE, ct.addressof(size), 0),
              f"Размер идентификатора выхода {index}")
        endpoint = ct.create_unicode_buffer(size.value // ct.sizeof(wt.WCHAR))
        check(api.waveOutMessage(index, QUERY_ENDPOINT_ID, ct.addressof(endpoint), size.value),
              f"Идентификатор выхода {index}")
        yield index, endpoint.value


def play(path, endpoint, delay, level_db, query=False):
    api = wave_output()
    matches = [(index, ident) for index, ident in outputs(api) if ident.lower() == endpoint.lower()]
    if len(matches) != 1:
        raise RuntimeError(f"Выход {endpoint} отсутствует или неоднозначен")
    index, ident = matches[0]
    with wave.open(str(path), "rb") as source:
        channels, width, rate, count, *_ = source.getparams()
        if width != 2 or not count:
            raise ValueError(f"{path}: требуется непустой PCM16 WAV")
        data = source.readframes(count)
    if level_db:
        gain = 10 ** (level_db / 20)
        data = b"".join(struct.pack("<h", round(value * gain))
                        for value, in struct.iter_unpack("<h", data))
    fmt = WaveFormat(1, channels, rate, rate * channels * width, channels * width, 16, 0)
    print(f"{ident} {path} {count / rate:.3f} с, {level_db:g} дБ", flush=True)
    if query:
        check(api.waveOutOpen(None, index, ct.byref(fmt), 0, 0, WAVE_FORMAT_QUERY),
              "Проверка формата WAV")
        return
    handle = wt.HANDLE()
    check(api.waveOutOpen(ct.byref(handle), index, ct.byref(fmt), 0, 0, 0),
          "Открытие аудиовыхода")
    buffer = ct.create_string_buffer(data)
    header = WaveHeader(ct.addressof(buffer), len(data))
    size = ct.sizeof(header)
    try:
        check(api.waveOutPrepareHeader(handle, ct.byref(header), size), "Подготовка WAV")
        try:
            time.sleep(delay)
            check(api.waveOutWrite(handle, ct.byref(header), size), "Воспроизведение WAV")
            deadline = time.monotonic() + count / rate + 5
            while not header.flags & WHDR_DONE:
                if time.monotonic() >= deadline:
                    raise TimeoutError("Аудиовыход не завершил воспроизведение")
                time.sleep(0.01)
        finally:
            if not header.flags & WHDR_DONE:
                check(api.waveOutReset(handle), "Сброс аудиовыхода")
            check(api.waveOutUnprepareHeader(handle, ct.byref(header), size), "Освобождение WAV")
    finally:
        check(api.waveOutClose(handle), "Закрытие аудиовыхода")


def save_tone(path):
    """Два импульса с паузами для измерения уровня сигнала и шума."""
    with wave.open(str(path), "wb") as target:
        target.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        silence = bytes(RATE * 2)
        tone = b"".join(
            struct.pack("<h", round(8200 * min(1, i / 160, (RATE - 1 - i) / 160)
                                    * math.sin(2 * math.pi * 1000 * i / RATE)))
            for i in range(RATE)
        )
        target.writeframes(silence + tone + silence + tone + silence)


def save_speech(directory, tune_voice, holdout_voice):
    """Записи для настройки и проверки с разными дикторами."""
    if tune_voice.casefold() == holdout_voice.casefold():
        raise ValueError("Для настройки и проверки нужны разные голоса")
    directory = directory.resolve()
    directory.mkdir(parents=True, exist_ok=True)
    voices = {"tune": tune_voice, "holdout": holdout_voice}
    cases = []
    for index, (group, kind, phrase, rate) in enumerate(SPEECH_CASES, 1):
        filename = f"{group}-{kind}-{index:02}.wav"
        cases.append({
            "group": group,
            "kind": kind,
            "file": filename,
            "text": phrase,
            "reference": "Привет ESP" if kind == "wake" else phrase,
            "voice": voices[group],
            "rate": 1 + .1 * rate,
        })
    requests = [dict(case, path=str(directory / case["file"])) for case in cases]
    env = dict(os.environ, PETBOX_ACOUSTIC_CASES=base64.b64encode(
        json.dumps(requests, ensure_ascii=False).encode("utf-8")).decode("ascii"))
    script = base64.b64encode(SYNTHESIZE.encode("utf-16le")).decode("ascii")
    result = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", script], env=env)
    if result.returncode:
        raise RuntimeError(f"Синтез речи Windows завершился кодом {result.returncode}")
    for case in cases:
        with wave.open(str(directory / case["file"]), "rb") as source:
            case["duration_sec"] = source.getnframes() / source.getframerate()
    (directory / "manifest.json").write_text(
        json.dumps(cases, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def run_suite(args):
    """Запуски независимы, отчёт пополняется после каждого прогона."""
    manifest = json.loads((args.speech / "manifest.json").read_text(encoding="utf-8"))
    cases = [case for case in manifest if case["group"] == args.group]
    if not cases:
        raise ValueError(f"В манифесте нет набора {args.group}")
    args.out.mkdir(parents=True, exist_ok=True)
    probe = str(Path(__file__).with_name("audio_probe.py"))
    metrics = ["wake", "wake_ms", "requests", "aligned", "track", "ram", "psram", "cpu0", "cpu1",
               "dsp_resets", "dsp_overflows", "wake_resets", "wake_overflows", "rx_overruns", "rx_lost", "tx_queue"]
    levels = ["mic1_rms", "mic2_rms", "ref_rms", "clean_rms", "mic1_clip", "mic2_clip", "erle_db"]
    fields = ["trial", "mode", "volume", "dsp", "gain", "mic_delay", "continuous", "wake_threshold",
              "track_stimulus", "voice", "reference",
              "delay", "level_db", "status"] + metrics + levels
    with (args.out / "trials.csv").open("x", encoding="utf-8-sig", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=fields)
        writer.writeheader()
        for repeat in range(args.repeats):
            delay = 1.6 + repeat % 4 * .35
            for mode, volume in [("wake", 50)] + [("music", value) for value in args.volumes]:
                conditions = [(None, 0)] + [(case, 0) for case in cases]
                conditions.extend((case, -12) for case in cases if case["kind"] == "wake")
                for case, level in conditions:
                    dsp = args.dsp if mode == "music" else 0
                    mic_delay = args.mic_delay if mode == "music" else None
                    voice = case["voice"] if case else ""
                    reference = case["reference"] if case else ""
                    name = Path(case["file"]).stem if case else "silence"
                    trial = f"{repeat + 1:02}-{mode}-{volume}-{name}-{level}"
                    wav = args.out / (trial + ".wav")
                    log = args.out / (trial + ".log")
                    command = [sys.executable, probe, args.port, mode, "--seconds", "8", "--volume", str(volume),
                               "--dsp", str(dsp), "--gain", str(args.gain), "--out", str(wav), "--log", str(log),
                               "--reset"]
                    if args.continuous and mode == "music":
                        command.append("--continuous")
                    if mic_delay is not None:
                        command.extend(["--mic-delay", str(mic_delay)])
                    if args.track and mode == "music":
                        command.extend(["--track", str(args.track)])
                    if args.wake_threshold:
                        command.extend(["--wake-threshold", str(args.wake_threshold)])
                    if case:
                        command.extend(["--play", str(args.speech / case["file"]), "--endpoint", args.endpoint,
                                        "--delay", str(delay), "--level-db", str(level)])
                    result = subprocess.run(command)
                    row = dict(trial=trial, mode=mode, volume=volume, dsp=dsp, gain=args.gain, mic_delay=mic_delay,
                               continuous=int(args.continuous and mode == "music"), voice=voice,
                               wake_threshold=args.wake_threshold,
                               track_stimulus=str(args.track) if args.track and mode == "music" else "",
                               reference=reference, delay=delay if case else "", level_db=level if case else "",
                               status=result.returncode)
                    if log.exists():
                        for line in log.read_text(encoding="utf-8").splitlines():
                            if line.startswith(("PETAUDIO speech ", "PETAUDIO dma ")):
                                for key, value in (part.split("=", 1) for part in line.split()[2:]):
                                    if key in metrics:
                                        row[key] = value
                    if not result.returncode:
                        row.update(capture_levels(wav, dsp, mode == "music" and not case))
                    writer.writerow(row)
                    output.flush()


def capture_levels(path, dsp, echo_only):
    """Мощности в PCM16 после настройки. ERLE только при известном отсутствии речи."""
    with wave.open(str(path), "rb") as source:
        warmup = 2 * RATE if dsp in (17, 21) else RATE
        source.setpos(min(warmup, source.getnframes()))
        samples = array("h", source.readframes(source.getnframes()))
    raw1 = samples[0::7]
    raw2 = samples[1::7]
    count = len(raw1)
    if not count:
        return {}
    levels = {"mic1_clip": sum(abs(sample) >= 30000 for sample in raw1),
              "mic2_clip": sum(abs(sample) >= 30000 for sample in raw2)}
    for channel, label in enumerate(("mic1_rms", "mic2_rms", "ref_rms", "clean_rms")):
        levels[label] = round(math.sqrt(sum(sample * sample for sample in samples[channel::7]) / count), 2)
    if echo_only:
        near_power = clean_power = 0
        scale = 8 if 7 <= dsp <= 17 or dsp in (20, 21) else 1
        for start in range(0, count, 160):
            if (samples[7 * start + 6] & 0x3000) != 0x3000:
                continue
            for index in range(start, min(start + 160, count)):
                near = raw2[index] if dsp == 1 else raw1[index]
                if 2 <= dsp <= 4 or dsp in (6, 17, 18, 19, 21, 22):
                    near = (raw1[index] + raw2[index]) / 2
                near_power += near * near
                clean = samples[7 * index + 3] / scale
                clean_power += clean * clean
        if near_power and clean_power:
            levels["erle_db"] = round(10 * math.log10(near_power / clean_power), 2)
    return levels


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("outputs", help="Идентификаторы доступных аудиовыходов")
    tone = sub.add_parser("tone", help="Запись контрольного тона")
    tone.add_argument("out", type=Path)
    speech = sub.add_parser("speech", help="Локальный TTS для настройки и проверки")
    speech.add_argument("directory", type=Path)
    speech.add_argument("--tune-voice", default="Microsoft Irina")
    speech.add_argument("--holdout-voice", default="Microsoft Pavel")
    playback = sub.add_parser("play", help="Воспроизведение на заданном аудиовыходе")
    playback.add_argument("wav", type=Path)
    playback.add_argument("--endpoint", required=True)
    playback.add_argument("--delay", type=float, default=0, help="Пауза перед стартом, с")
    playback.add_argument("--level-db", type=float, default=0, help="Ослабление в дБ")
    playback.add_argument("--query", action="store_true", help="Проверка формата без звука")
    suite = sub.add_parser("suite", help="Серия акустических испытаний с отчётом и отдельными WAV")
    suite.add_argument("port")
    suite.add_argument("speech", type=Path)
    suite.add_argument("out", type=Path)
    suite.add_argument("--endpoint", required=True)
    suite.add_argument("--group", required=True, choices=("tune", "holdout"))
    suite.add_argument("--repeats", type=int, default=2, choices=range(1, 21), metavar="1..20")
    suite.add_argument("--volumes", type=int, nargs="+", default=[25, 50, 75], choices=range(1, 101))
    suite.add_argument("--dsp", type=int, default=0, choices=range(30), metavar="0..29")
    suite.add_argument("--gain", type=int, default=12, choices=range(12, 31, 3), metavar="12..30")
    suite.add_argument("--mic-delay", type=int, choices=range(129), metavar="0..128")
    suite.add_argument("--continuous", action="store_true")
    suite.add_argument("--track", type=Path, help="Моно WAV для воспроизведения на PetBox")
    suite.add_argument("--wake-threshold", type=int, default=0, choices=range(40, 100), metavar="40..99")
    args = parser.parse_args()
    if args.command == "outputs":
        api = wave_output()
        for index, ident in outputs(api):
            print(f"{index} {ident} {output_name(api, index)}")
    elif args.command == "tone":
        args.out.parent.mkdir(parents=True, exist_ok=True)
        save_tone(args.out)
    elif args.command == "speech":
        save_speech(args.directory, args.tune_voice, args.holdout_voice)
    elif args.command == "suite":
        if args.dsp in (18, 19, 22) and not args.continuous:
            parser.error("Режимы AFE требуют --continuous")
        run_suite(args)
    else:
        if not (math.isfinite(args.delay) and args.delay >= 0
                and math.isfinite(args.level_db) and args.level_db <= 0):
            parser.error("Пауза должна быть конечной и неотрицательной, уровень не выше 0 дБ")
        play(args.wav, args.endpoint, args.delay, args.level_db, args.query)


if __name__ == "__main__":
    main()
