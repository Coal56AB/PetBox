"""Генератор пробной озвучки PetBox, Python 3."""

import argparse
import math
import random
import struct
import wave
from pathlib import Path


RATE = 16000
TAU = 2 * math.pi

# Для реакции заданы обычное затухание, добавочный хвост в секундах и слоги.
# Каждый слог задает начало и длительность в секундах, громкость и долю придыхания.
# Точки огибающей задают долю длительности, основной тон в Гц и открытость тембра.
# Точки после единицы описывают продолжение интонации в хвосте.
VOICES = {
    "joy": (0.108, 0.28, (
        (0.000, 0.236, 0.67, 0.08, ((0, 340, 0.32), (0.37, 525, 0.72), (1, 430, 0.46))),
        (0.252, 0.390, 0.91, 0.09, ((0, 410, 0.46), (0.42, 640, 0.93), (1, 375, 0.28))),
    )),
    "curiosity": (0.132, 0.33, (
        (0.000, 0.765, 0.75, 0.12, ((0, 280, 0.23), (0.34, 250, 0.10),
                                   (0.64, 302, 0.34), (0.88, 470, 0.53), (1, 532, 0.25))),
    )),
    "giggle": (0.049, 0.17, (
        (0.000, 0.125, 0.90, 0.37, ((0, 402, 0.82), (0.33, 583, 0.91), (1, 413, 0.36))),
        (0.135, 0.106, 0.85, 0.41, ((0, 450, 0.78), (0.30, 550, 0.88), (1, 382, 0.40))),
        (0.252, 0.100, 0.70, 0.47, ((0, 425, 0.73), (0.30, 501, 0.85), (1, 350, 0.31))),
        (0.368, 0.165, 0.56, 0.55, ((0, 355, 0.66), (0.23, 423, 0.75),
                                   (1, 412, 0.75), (2.03, 394, 0.75))),
    )),
}


# Пиковый уровень задан долей от самого громкого голоса согласованных проб.
REACTIONS = {
    # Приветствие. Короткий зов и открытая мелодичная ответная фраза.
    "hello": (0.90, 0.095, 0.20, (
        (0.000, 0.194, 0.62, 0.12, ((0, 315, 0.26), (0.42, 456, 0.61), (1, 393, 0.35))),
        (0.205, 0.450, 0.85, 0.09, ((0, 365, 0.39), (0.30, 545, 0.75),
                                   (0.54, 479, 0.65), (0.71, 526, 0.59), (1, 368, 0.31))),
    )),
    # Пробуждение. Тихое низкое начало раскрывается в более звонкий звук.
    "wake": (0.70, 0.110, 0.20, (
        (0.000, 0.247, 0.38, 0.32, ((0, 191, 0.10), (0.39, 223, 0.19), (1, 239, 0.20))),
        (0.203, 0.539, 0.69, 0.19, ((0, 227, 0.17), (0.35, 277, 0.34), (0.73, 443, 0.68),
                                   (1, 399, 0.41), (1.37, 379, 0.37))),
    )),
    # Удивление. Быстрая вопросительная дуга с открытым тембром.
    "surprise": (0.85, 0.062, 0.14, (
        (0.000, 0.360, 0.79, 0.18, ((0, 301, 0.27), (0.20, 545, 0.86), (0.46, 462, 0.69),
                                   (0.77, 519, 0.77), (1, 542, 0.63), (1.38, 519, 0.63))),
    )),
    # Испуг. Короткий взлет и сильный спад с придыханием.
    "startle": (0.88, 0.056, 0.12, (
        (0.000, 0.292, 0.82, 0.49, ((0, 475, 0.56), (0.21, 591, 0.85), (0.38, 499, 0.69),
                                   (0.70, 352, 0.40), (1, 300, 0.24), (1.40, 285, 0.24))),
    )),
    # Подмигивание. Один короткий игривый изгиб.
    "wink": (0.64, 0.078, 0.15, (
        (0.000, 0.302, 0.68, 0.19, ((0, 363, 0.29), (0.24, 488, 0.62),
                                   (0.57, 392, 0.38), (0.76, 434, 0.45), (1, 325, 0.25))),
    )),
    # Смущение. Два неуверенных звука с закрытым тембром.
    "shy": (0.46, 0.099, 0.21, (
        (0.000, 0.170, 0.42, 0.21, ((0, 294, 0.19), (0.36, 335, 0.30), (1, 264, 0.16))),
        (0.207, 0.372, 0.55, 0.27, ((0, 271, 0.13), (0.30, 307, 0.26),
                                   (0.52, 292, 0.22), (1, 238, 0.12))),
    )),
    # Головокружение. Несимметричные колебания одного непрерывного звука.
    "dizzy": (0.70, 0.105, 0.19, (
        (0.000, 0.824, 0.69, 0.16, ((0, 332, 0.38), (0.16, 448, 0.68), (0.31, 306, 0.31),
                                   (0.48, 418, 0.59), (0.61, 321, 0.37), (0.76, 385, 0.51),
                                   (0.88, 313, 0.31), (1, 274, 0.21))),
    )),
    # Сонливость. Протяжный зевок с медленным раскрытием и спадом.
    "drowsy": (0.60, 0.18, 0.25, (
        (0.000, 1.014, 0.62, 0.25, ((0, 216, 0.11), (0.21, 251, 0.28), (0.45, 326, 0.71),
                                   (0.67, 270, 0.47), (0.88, 234, 0.24), (1, 213, 0.13))),
    )),
    # Засыпание. Две убывающие ноты с закрытым мягким тембром.
    "sleep": (0.44, 0.128, 0.30, (
        (0.000, 0.271, 0.49, 0.24, ((0, 256, 0.28), (0.25, 295, 0.35), (1, 230, 0.17))),
        (0.247, 0.538, 0.37, 0.26, ((0, 230, 0.19), (0.28, 243, 0.23),
                                   (0.59, 211, 0.15), (1, 184, 0.10))),
    )),
}


def contour(points, position):
    """Плавная интерполяция тона и открытости между соседними точками."""
    for (start, low_hz, closed), (end, high_hz, opened) in zip(points, points[1:]):
        if position <= end:
            blend = (position - start) / (end - start)
            blend = blend * blend * (3 - 2 * blend)
            return low_hz + (high_hz - low_hz) * blend, closed + (opened - closed) * blend
    return points[-1][1:]


def render(syllables, release, tail):
    """Сумма гармоник с общими для персонажа подвижными резонансами."""
    rng = random.Random(185)
    last_start, last_duration, *_ = syllables[-1]
    signal = [0.0] * (round(last_start * RATE) + round(last_duration * RATE) + round(tail * RATE)
                      + RATE // 25)
    for syllable, (start, duration, gain, breath, points) in enumerate(syllables):
        offset = round(start * RATE)
        voiced_count = round(duration * RATE)
        tail_count = round(tail * RATE) if syllable == len(syllables) - 1 else 0
        count = voiced_count + tail_count
        release_count = RATE * release + tail_count
        phase = low_noise = mid_noise = 0.0
        for index in range(count):
            time = index / RATE
            pitch, opening = contour(points, index / (voiced_count - 1))
            pitch *= 1 + 0.015 * math.sin(TAU * 7 * time) + 0.005 * math.sin(TAU * 16 * time)
            phase += TAU * pitch / RATE
            first = 410 + 510 * opening
            second = 1660 + 420 * opening
            tone = 0.0
            for harmonic in range(1, 13):
                hz = harmonic * pitch
                if hz >= 3600:
                    break
                resonance = (0.55 + 1.65 * math.exp(-0.5 * ((hz - first) / 205) ** 2)
                             + 0.72 * math.exp(-0.5 * ((hz - second) / 300) ** 2))
                rolloff = 0.5 + 0.5 * math.cos(math.pi * hz / 3600)
                tone += resonance * rolloff * math.sin(harmonic * phase) / harmonic ** 1.18
            noise = rng.uniform(-1, 1)
            low_noise += 0.14 * (noise - low_noise)
            mid_noise += 0.48 * (noise - mid_noise)
            edge = min(1.0, time / 0.019, (count - 1 - index) / release_count)
            envelope = math.sin(math.pi / 2 * edge) ** 2
            signal[offset + index] += gain * envelope * (tone + breath * (mid_noise - low_noise))
    return signal


def render_purr(pace=1.0):
    """Темп меняет длительность дыхания и вибрацию, высота голоса сохраняется."""
    rng = random.Random(186)
    duration = 1.86
    phase = low = mid = 0.0
    signal = []
    for index in range(round(duration * RATE / pace) + 1):
        time = index / RATE * pace
        first = math.exp(-0.5 * ((time - 0.43) / 0.145) ** 2)
        second = math.exp(-0.5 * ((time - 1.10) / 0.20) ** 2)
        phase += TAU * (183 + 49 * first + 65 * second) / RATE
        voiced = math.sin(phase) + 0.19 * math.sin(2 * phase) + 0.07 * math.sin(3 * phase)
        flutter = 0.89 + 0.11 * math.sin(TAU * (10.4 * time + 0.14 * math.sin(TAU * 2.2 * time)))
        noise = rng.uniform(-1, 1)
        low += 0.055 * (noise - low)
        mid += 0.23 * (noise - mid)
        level = min(1.0, time / 0.15, (duration - time) / 0.42)
        envelope = math.sin(math.pi / 2 * max(0.0, level)) ** 2
        signal.append(envelope * (first + second) * (0.63 * flutter * voiced + 0.06 * (mid - low)))
    return signal + [0.0] * (RATE // 25)


def render_giggle_run(pulses):
    """Один непрерывный голос с частыми рывками высоты и громкости."""
    period = 0.122
    last_pulse = pulses - 1
    end = last_pulse + 0.68
    points = []
    for pulse in range(pulses):
        pitch = 411 - 4.1 * pulse + 13 * math.sin(pulse * 1.7)
        points.extend(((pulse / end, pitch - 28, 0.63),
                       ((pulse + 0.33) / end, pitch + 58, 0.81),
                       ((pulse + 0.68) / end, pitch + 6, 0.71)))
    points.append(((end + 0.17 / period) / end, pitch - 24, 0.71))
    signal = render(((0.0, end * period, 0.80, 0.49, points),), release=0.045, tail=0.17)
    for index, value in enumerate(signal):
        position = min(end, index / (RATE * period))
        pulse_level = 0.23 + 0.77 * (0.5 - 0.5 * math.cos(TAU * position)) ** 1.65
        signal[index] = value * pulse_level
    return signal


def preview_giggle_loop():
    """Две непрерывные серии с паузой на вдох между ними."""
    return render_giggle_run(12) + [0.0] * round(0.09 * RATE) + render_giggle_run(8)


def sustain(clip, begin, end, overlap):
    """Замыкание PCM с перекрытием участка начала и конца."""
    start, stop, width = (round(value * RATE) for value in (begin, end, overlap))
    crossfade = []
    for index in range(width):
        blend = 0.5 - 0.5 * math.cos(math.pi * index / (width - 1))
        crossfade.append(clip[stop - width + index] * (1 - blend) + clip[start + index] * blend)
    return crossfade + clip[start + width:stop - width]


def firmware_assets(directory, clips, scale, purr_gain):
    """Упаковывает однократные реакции и циклы для чтения из Flash."""
    samples = dict(clips)
    # Спокойное дыхание занимает два хода. На выбранных границах совпадают фазы голоса.
    held_purr = [sample * purr_gain for sample in render_purr(0.6)]
    samples["purr_loop"] = sustain(held_purr, 0.3005, 2.4120625, 0.025)
    samples["dizzy_loop"] = sustain(clips["dizzy"], 0.08, 0.95, 0.17)
    pcm = bytearray()
    entries = []
    for name, clip in samples.items():
        entries.append((name.upper(), len(pcm) // 2, len(clip)))
        pcm.extend(struct.pack("<{}h".format(len(clip)), *(round(value * scale) for value in clip)))
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "pet_voice.pcm").write_bytes(pcm)
    with (directory / "pet_voice_data.inc").open("w", encoding="ascii", newline="\n") as table:
        table.write("/* Generated by generate_pet_voice.py. */\n")
        for name, offset, frames in entries:
            table.write("VOICE_CLIP({}, {}, {})\n".format(name, offset, frames))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Каталог для пробных WAV")
    parser.add_argument("--firmware", type=Path, help="Каталог ресурсов прошивки")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    clips = {name: render(syllables, release, tail)
             for name, (release, tail, syllables) in VOICES.items()}
    # Общий коэффициент сохраняет различия громкости реакций.
    peak = max(abs(value) for clip in clips.values() for value in clip)
    scale = 32767 * 0.46 / peak
    purr = render_purr()
    purr_gain = 0.48 * max(map(abs, clips["giggle"])) / max(map(abs, purr))
    clips["purr"] = [value * purr_gain for value in purr]
    clips["giggle_long"] = preview_giggle_loop()
    for name, (level, release, tail, syllables) in REACTIONS.items():
        clip = render(syllables, release, tail)
        gain = level * peak / max(map(abs, clip))
        clips[name] = [value * gain for value in clip]
    if args.firmware:
        firmware_assets(args.firmware, clips, scale, purr_gain)
    for name, clip in clips.items():
        pcm = struct.pack("<{}h".format(len(clip)), *(round(value * scale) for value in clip))
        with wave.open(str(args.output / (name + ".wav")), "wb") as target:
            target.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
            target.writeframes(pcm)


if __name__ == "__main__":
    main()
