"""Generate the compressed color Emoji 18.0 resource for PetBox.

python generate_color_emoji_font.py emoji-test.txt NotoColorEmoji17.ttf NotoColorEmoji.ttf
Sources, license and input checksums are listed in generate_emoji_font.py.
Uses NumPy for palette selection in the offline generator.
"""

import argparse
import hashlib
from pathlib import Path
import struct
import zlib

import numpy as np
from PIL import Image
from generate_emoji_font import NotoFont, read_sequences, trie, verify

PIXELS = 24
COLORS = 16
MAGIC = b"PBEMOJI1"


def reference(font, glyph):
    image = font.original(glyph)
    box = image.getchannel("A").getbbox()
    if not box:
        raise ValueError(f"empty glyph {font.path.name}: {glyph}")
    image = image.crop(box)
    image.thumbnail((PIXELS, PIXELS), Image.Resampling.BOX)
    result = Image.new("RGBA", (PIXELS, PIXELS))
    result.paste(image, ((PIXELS - image.width) // 2, (PIXELS - image.height) // 2))
    return result


def composite(rgba):
    alpha = rgba[:, 3:4]
    dark = rgba[:, :3] * (alpha / 255)
    return np.concatenate((dark, dark + 255 - alpha), axis=1)


def distance(colors, palette):
    return np.square(colors[:, None, :] - palette[None, :, :]).sum(axis=2)


def quantize(image):
    # Палитра минимизирует ошибку на тёмном и светлом фоне. Полностью
    # прозрачный цвет фиксирован, поэтому вокруг силуэта не появляются точки.
    rgba = np.asarray(image).reshape(-1, 4).astype(np.float32)
    colors, inverse, counts = np.unique(composite(rgba), axis=0, return_inverse=True, return_counts=True)
    transparent = np.array([0, 0, 0, 255, 255, 255], dtype=np.float32)
    fixed = bool(np.any(rgba[:, 3] == 0))
    palette = [transparent if fixed else colors[counts.argmax()]]
    errors = distance(colors, np.array(palette))[:, 0]
    while len(palette) < min(COLORS, len(colors)):
        candidate = colors[(errors * counts).argmax()]
        palette.append(candidate)
        errors = np.minimum(errors, distance(colors, candidate[None, :])[:, 0])
    palette = np.array(palette)
    for _ in range(8):
        labels = distance(colors, palette).argmin(axis=1)
        for index in range(int(fixed), len(palette)):
            members = labels == index
            if members.any():
                palette[index] = np.average(colors[members], axis=0, weights=counts[members])

    alpha = np.clip(np.round(255 - (palette[:, 3:] - palette[:, :3]).mean(axis=1)), 0, 255)
    rgb = np.clip(np.round(palette[:, :3] * 255 / np.maximum(alpha[:, None], 1)), 0, 255).astype(np.uint8)
    packed_rgb = (rgb[:, 0].astype(np.uint16) >> 3) << 11 | (rgb[:, 1].astype(np.uint16) >> 2) << 5 | rgb[:, 2] >> 3
    decoded = np.column_stack(((packed_rgb >> 11) * 255 / 31,
                               ((packed_rgb >> 5) & 63) * 255 / 63,
                               (packed_rgb & 31) * 255 / 31, alpha))
    indices = distance(colors, composite(decoded)).argmin(axis=1)[inverse]
    if fixed:
        indices[rgba[:, 3] == 0] = 0
    palette = bytearray(COLORS * 3)
    for index, (color, opacity) in enumerate(zip(packed_rgb, alpha)):
        palette[3 * index:3 * index + 3] = struct.pack("<HB", int(color), int(opacity))
    packed = (indices[::2] << 4 | indices[1::2]).astype(np.uint8).tobytes()
    rendered = decoded[indices].astype(np.uint8).reshape(PIXELS, PIXELS, 4)
    return bytes(palette) + packed, Image.fromarray(rendered, "RGBA")


def icon(font, glyph):
    return quantize(reference(font, glyph))


def generate(args):
    fonts = [NotoFont(path) for path in args.fonts]
    sequences = read_sequences(args.sequences)
    matches = {}
    missing = []
    for sequence in sequences:
        for i, font in enumerate(fonts):
            glyph = font.shape(sequence)
            if glyph is not None:
                matches[sequence] = (i, glyph)
                break
        else:
            missing.append(sequence)
    print(f"Sequences: {len(sequences)}; covered: {len(matches)}; missing: {len(missing)}")
    if missing:
        print("Missing:", " ".join("-".join(f"{cp:X}" for cp in sequence) for sequence in missing))
        raise ValueError("Every RGI sequence must have a color icon")
    assets = sorted(set(matches.values()))
    for i, font in enumerate(fonts):
        glyphs = [glyph for owner, glyph in assets if owner == i]
        if glyphs:
            print(f"{font.path.name}: {len(glyphs)} glyphs")
            font.prepare(glyphs)
    pictures, bitmaps, ids, previews = {}, [], {}, {}
    for owner, glyph in assets:
        raw, rendered = icon(fonts[owner], glyph)
        if raw not in ids:
            ids[raw] = len(bitmaps)
            bitmaps.append(zlib.compress(raw, 9))
        pictures[owner, glyph] = ids[raw]
        if args.preview:
            previews[owner, glyph] = rendered
    mapping = {tuple(cp for cp in sequence if cp != 0xFE0F): pictures[key] for sequence, key in matches.items()}
    nodes, count = trie(mapping)
    verify(nodes, count, mapping)
    offsets = [0]
    for bitmap in bitmaps:
        offsets.append(offsets[-1] + len(bitmap))
    index = struct.pack(f"<{len(offsets)}I", *offsets)
    header = struct.pack("<8s7I", MAGIC, 1, PIXELS, len(bitmaps), count, len(nodes), len(index), offsets[-1])
    data = header + nodes + index + b"".join(bitmaps)
    sha = hashlib.sha256(data).digest()
    print(f"Color atlas: {len(bitmaps)} distinct images; {count} trie nodes; {len(data)} bytes")
    print(f"SHA256: {sha.hex()}")
    if args.preview:
        choices = [tuple(map(ord, text)) for text in
                   "😀 😂 🥰 ❤️ 🫶 🫶🏻 🫶🏿 👍 👍🏻 👍🏽 👍🏿 🤩 🤖 🐱 🐶 🦊 🌈 🚀 🍎 🎉 🇷🇺 🇯🇵 🇧🇷 🏳️‍🌈 👨‍👩‍👧‍👦 👩🏿‍🚀".split()]
        preview = Image.new("RGBA", (PIXELS * 13, PIXELS * 2), "#ffffff")
        for i, sequence in enumerate(choices):
            key = matches.get(sequence)
            if key:
                preview.alpha_composite(previews[key], (i % 13 * PIXELS, i // 13 * PIXELS))
        preview.resize((preview.width * 4, preview.height * 4), Image.Resampling.NEAREST).save(args.preview)
    if args.output:
        args.output.write_bytes(data)
    if args.metadata:
        args.metadata.write_text(
            "/* Generated by ESP32/tools/generate_color_emoji_font.py. */\n"
            f"#define EMOJI_COLOR_SIZE {len(data)}\n#define EMOJI_COLOR_PIXELS {PIXELS}\n"
            f"#define EMOJI_COLOR_NODES {count}\n#define EMOJI_COLOR_GLYPHS {len(bitmaps)}\n"
            f"#define EMOJI_COLOR_TREE_BYTES {len(nodes)}\n#define EMOJI_COLOR_HEADER_BYTES {len(header)}\n"
            f"#define EMOJI_COLOR_INDEX_BYTES {len(index)}\n#define EMOJI_COLOR_GLYPH_BYTES {COLORS * 3 + PIXELS * PIXELS // 2}\n"
            "#define EMOJI_COLOR_SHA256_BYTES " + ", ".join(f"0x{byte:02x}" for byte in sha) + "\n",
            encoding="utf-8")
    if args.builtins:
        lines = ["/* Цветные глифы подарочного письма из текущего атласа. */"]
        for name, sequence in (("heart", (0x2764,)), ("smile", (0x1f60a,)), ("party", (0x1f389,))):
            compressed = bitmaps[mapping[sequence]]
            lines.append(f"static const uint8_t {name}_compressed[] = {{")
            for start in range(0, len(compressed), 12):
                lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in compressed[start:start + 12]) + ",")
            lines.append("};")
        args.builtins.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sequences", type=Path)
    parser.add_argument("fonts", type=Path, nargs="+")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--builtins", type=Path)
    parser.add_argument("--preview", type=Path)
    generate(parser.parse_args())
