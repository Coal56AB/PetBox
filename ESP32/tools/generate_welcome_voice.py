"""Generate the embedded first-run speech catalogue from the configured voice gateway."""

import argparse
import base64
import json
import os
from pathlib import Path
import re
import subprocess
import time
import urllib.error
import urllib.request


LINE = re.compile(r'^WELCOME_LINE\((\w+), ("(?:[^"\\]|\\.)*"), ("(?:[^"\\]|\\.)*")\)$')


def phrases(path):
    for row in path.read_text(encoding="utf-8-sig").splitlines():
        match = LINE.fullmatch(row)
        if match is None:
            if row.startswith("WELCOME_LINE"):
                raise ValueError(f"Invalid catalogue entry: {row}")
            continue
        name, text, additional = match.groups()
        text = json.loads(text).replace("\n", " ")
        additional = json.loads(additional)
        if additional:
            text += (" " if text[-1] in ".!?" else ". ") + additional
        yield name, text.replace("ВК Музыку", "вэ ка Музыку")


def generate(args):
    token = os.environ["PETBOX_VOICE_KEY"]
    authorization = "Basic " + base64.b64encode(("petbox:" + token).encode("ascii")).decode("ascii")
    data = bytearray()
    catalogue = ["/* Сжатые реплики: пол, смещение и размер в байтах. */"]
    for name, text in phrases(args.lines):
        for male, gender in enumerate(("female", "male")):
            request = urllib.request.Request(args.url, data=text.encode("utf-8"), headers={
                "Authorization": authorization, "Content-Type": "application/vnd.petbox.tts",
                "X-PetBox-Request": "tts", "X-PetBox-Gender": gender,
            })
            for attempt in range(3):
                try:
                    with urllib.request.urlopen(request, timeout=30) as reply:
                        wav = reply.read()
                    break
                except (urllib.error.URLError, TimeoutError):
                    if attempt == 2:
                        raise
                    time.sleep(attempt + 1)
            mp3 = subprocess.run(["ffmpeg", "-v", "error", "-f", "wav", "-i", "pipe:0",
                "-ac", "1", "-ar", "16000", "-c:a", "libmp3lame", "-b:a", "24k",
                "-write_xing", "0", "-id3v2_version", "0", "-f", "mp3", "pipe:1"],
                input=wav, stdout=subprocess.PIPE, check=True).stdout
            if not mp3 or not wav.startswith(b"RIFF"):
                raise ValueError(f"Invalid clip: {name} {gender}")
            catalogue.append(f"WELCOME_CLIP({name}, {male}, {len(data)}, {len(mp3)})")
            data.extend(mp3)
            print(name, gender, len(mp3), flush=True)
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "welcome_voice.mp3").write_bytes(data)
    (args.output / "welcome_voice_data.inc").write_text("\n".join(catalogue) + "\n", encoding="utf-8")
    print("Total bytes:", len(data), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True, help="PetBox HTTPS speech endpoint")
    parser.add_argument("--lines", type=Path, default=Path(__file__).resolve().parents[1] / "src/audio/welcome_voice_lines.inc")
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parents[1] / "src/audio")
    generate(parser.parse_args())
