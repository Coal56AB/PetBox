"""Generate the compressed PetBox emoji atlas from Unicode emoji-test.txt and Noto fonts.

Usage: python generate_emoji_font.py emoji-test.txt NotoEmoji.ttf [NotoColorEmoji.ttf ...]
Requires pillow, fonttools, uharfbuzz and skia-python for COLRv1 fonts.
Inputs remain outside the firmware tree. Versions used for the checked-in atlas:
Unicode Emoji 18.0: https://unicode.org/Public/emoji/latest/emoji-test.txt
Noto Emoji (Google Fonts): https://github.com/google/fonts/tree/main/ofl/notoemoji
Noto Color Emoji 17: https://raw.githubusercontent.com/googlefonts/noto-emoji/v2.051/fonts/NotoColorEmoji.ttf
Noto Color Emoji 18: https://raw.githubusercontent.com/google/fonts/main/ofl/notocoloremoji/NotoColorEmoji-Regular.ttf

SHA-256, respectively:
8f3735cda1f92a779d78af67cf86066bb1f07143dc22f2ac29394d9bc57ab21a
de6c18832938afc99caf132b39d6a30a19bac7f2e812e28db2535b4608d27551
72a635cb3d2f3524c51620cdde406b217204e8a6a06c6a096ff8ed4b5fd6e27b
4d82a18d8d95f60ba883ce242bbadbf84a576e987745dd7ba38d71c67cff2d73
"""

import argparse
import io
from pathlib import Path
import zlib

from fontTools.ttLib import TTFont
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont, ImageOps
import uharfbuzz as hb


def read_sequences(path):
    sequences = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if "; fully-qualified" in line or "; component" in line:
            sequences.append(tuple(int(value, 16) for value in line.split(";")[0].split()))
    return sequences


class NotoFont:
    def __init__(self, path):
        self.path = path
        self.hb = hb.Font(hb.Face(path.read_bytes()))
        self.tt = TTFont(path)
        self.glyphs = self.tt.getGlyphOrder()
        self.color = "CBDT" in self.tt or "COLR" in self.tt
        self.pillow = None
        self.skia = None

    def shape(self, sequence):
        buffer = hb.Buffer()
        buffer.add_codepoints(list(sequence))
        buffer.guess_segment_properties()
        hb.shape(self.hb, buffer)
        ids = tuple(info.codepoint for info in buffer.glyph_infos)
        return ids[0] if len(ids) == 1 and ids[0] else None

    def prepare(self, used):
        # Pillow on Windows builds without HarfBuzz; provide one mapped codepoint per shaped glyph.
        if "CBDT" in self.tt:
            return
        if "COLR" in self.tt:
            import skia
            self.skia = skia.Font(skia.Typeface.MakeFromFile(str(self.path)), 128)
            return
        cmap = CmapSubtable.newSubtable(12)
        cmap.platformID, cmap.platEncID, cmap.language = 3, 10, 0
        cmap.cmap = {0xF0000 + glyph: self.glyphs[glyph] for glyph in used}
        self.tt["cmap"].tables = [cmap]
        if "fvar" in self.tt:
            from fontTools.varLib.instancer import instantiateVariableFont
            self.tt = instantiateVariableFont(self.tt, {axis.axisTag: axis.defaultValue for axis in self.tt["fvar"].axes})
        memory = io.BytesIO()
        self.tt.save(memory)
        self.pillow = ImageFont.truetype(io.BytesIO(memory.getvalue()), 128)

    def original(self, glyph):
        if "CBDT" in self.tt:
            image = None
            for strike in self.tt["CBDT"].strikeData:
                if self.glyphs[glyph] in strike:
                    bitmap = strike[self.glyphs[glyph]]
                    image = Image.open(io.BytesIO(bitmap.imageData)).convert("RGBA")
                    break
            if image is None:
                raise ValueError(f"missing bitmap: {self.path.name} {glyph}")
        elif self.skia is not None:
            import skia
            canvas = skia.Surface(256, 256)
            canvas.getCanvas().clear(skia.ColorTRANSPARENT)
            builder = skia.TextBlobBuilder()
            builder.allocRunPos(self.skia, [glyph], [skia.Point(0, 0)])
            canvas.getCanvas().drawTextBlob(builder.make(), 64, 180, skia.Paint(Color=skia.ColorWHITE, AntiAlias=True))
            image = Image.fromarray(canvas.makeImageSnapshot().toarray(colorType=skia.ColorType.kRGBA_8888_ColorType), "RGBA")
        else:
            char = chr(0xF0000 + glyph)
            box = self.pillow.getbbox(char)
            image = Image.new("RGBA", (max(1, box[2] - box[0]), max(1, box[3] - box[1])))
            ImageDraw.Draw(image).text((-box[0], -box[1]), char, font=self.pillow,
                                       fill="white", embedded_color=self.color)
        return image

    def draw(self, glyph, size):
        image = self.original(glyph)
        alpha = image.getchannel("A")
        box = alpha.getbbox()
        if box is None:
            raise ValueError(f"empty glyph: {self.path.name} {glyph}")
        if self.color:
            # У цветных резервных значков сохраняем контур и тёмные детали.
            outline = ImageChops.subtract(alpha, alpha.filter(ImageFilter.MinFilter(9)))
            dark = ImageOps.grayscale(image.convert("RGB")).point(lambda x: 255 if x < 105 else 0)
            alpha = ImageChops.lighter(outline, ImageChops.multiply(alpha, dark))
        alpha = alpha.crop(box)
        alpha.thumbnail((size, size), Image.Resampling.LANCZOS)
        result = Image.new("L", (size, size))
        result.paste(alpha, ((size - alpha.width) // 2, (size - alpha.height) // 2))
        return result


def packed(image, bpp):
    values = image.tobytes()
    result = bytearray()
    byte = bits = 0
    maximum = (1 << bpp) - 1
    for value in values:
        quantized = int(value >= 105) if bpp == 1 else round(value * maximum / 255)
        byte = (byte << bpp) | quantized
        bits += bpp
        if bits == 8:
            result.append(byte)
            byte = bits = 0
    if bits:
        result.append(byte << (8 - bits))
    return bytes(result)


def trie(mapping):
    # Each node contains a sorted, consecutive range of direct children.
    root = [0, {}]
    for sequence, glyph in mapping.items():
        node = root
        for value in sequence:
            node = node[1].setdefault(value, [0, {}])
        node[0] = glyph + 1
    queue = [(0, root)]
    records = []
    for value, (glyph, children) in queue:
        first = len(queue) if children else 0
        queue.extend(sorted(children.items()))
        records.append((value, first, len(children), glyph))
    assert len(records) < 65536
    # Separate byte planes improve deflate compression of adjacent tree nodes.
    planes = []
    for column, width in enumerate((3, 2, 2, 2)):
        for byte in range(width):
            planes.append(bytes(record[column] >> (byte * 8) & 255 for record in records))
    return b"".join(planes), len(records)


def verify(nodes, count, mapping):
    def field(node, plane, width):
        return sum(nodes[(plane + byte) * count + node] << (byte * 8) for byte in range(width))

    for sequence, glyph in mapping.items():
        node = 0
        for value in sequence:
            left = field(node, 3, 2)
            right = left + field(node, 5, 2)
            while left < right:
                middle = (left + right) // 2
                actual = field(middle, 0, 3)
                if actual == value:
                    node = middle
                    break
                if actual < value:
                    left = middle + 1
                else:
                    right = middle
            else:
                raise ValueError(f"missing trie node: {sequence}")
        assert field(node, 7, 2) == glyph + 1


def generate(args):
    sequences = read_sequences(args.sequences)
    fonts = [NotoFont(path) for path in args.fonts]
    matches, missing = {}, []
    for sequence in sequences:
        for index, font in enumerate(fonts):
            glyph = font.shape(sequence)
            if glyph is None or font.color:
                # В одноцветном шрифте оттенки кожи не меняют силуэт.
                neutral = tuple(cp for cp in sequence if not 0x1F3FB <= cp <= 0x1F3FF)
                if neutral and neutral != sequence:
                    glyph = font.shape(neutral) or glyph
            if glyph is not None:
                matches[sequence] = (index, glyph)
                break
        else:
            missing.append(sequence)
    print(f"Sequences: {len(sequences)}; shaped: {len(matches)}; missing: {len(missing)}")
    print("Missing:", " ".join("-".join(f"{cp:X}" for cp in sequence) for sequence in missing))
    if missing:
        raise ValueError("The selected fonts must cover every RGI sequence")
    assets = sorted(set(matches.values()))
    for index, font in enumerate(fonts):
        used = [glyph for owner, glyph in assets if owner == index]
        if used:
            print(f"{font.path.name}: {len(used)} glyphs")
            font.prepare(used)
    ids, bitmaps, pictures = {}, [], {}
    for index, glyph in assets:
        image = fonts[index].draw(glyph, args.size)
        pixels = packed(image, args.bpp)
        if not any(pixels):
            raise ValueError(f"glyph is invisible at atlas size: {fonts[index].path.name} {glyph}")
        if pixels not in ids:
            ids[pixels] = len(bitmaps)
            bitmaps.append(pixels)
        pictures[index, glyph] = ids[pixels]
    mapping = {tuple(value for value in sequence if value != 0xFE0F): pictures[key]
               for sequence, key in matches.items()}
    nodes, count = trie(mapping)
    verify(nodes, count, mapping)
    bitmap = b"".join(bitmaps)
    data = zlib.compress(nodes + bitmap, 9)
    print(f"Atlas: {len(bitmaps)} glyphs, {count} trie nodes; raw {len(nodes + bitmap)}, compressed {len(data)} bytes")
    if args.preview:
        preview = Image.new("L", (args.size * 16, args.size * 8))
        selected = sorted(matches, key=lambda s: (not (0x1F600 <= s[0] <= 0x1F64F), len(s), s))[:128]
        for i, sequence in enumerate(selected):
            owner, glyph = matches[sequence]
            image = fonts[owner].draw(glyph, args.size)
            if args.bpp == 1:
                image = image.point(lambda value: 255 if value >= 105 else 0)
            preview.paste(image, (i % 16 * args.size, i // 16 * args.size))
        preview.resize((preview.width * 4, preview.height * 4), Image.Resampling.NEAREST).save(args.preview)
    if args.output:
        lines = ["/* Generated by ESP32/tools/generate_emoji_font.py. */",
                 f"#define EMOJI_PIXELS {args.size}", f"#define EMOJI_BPP {args.bpp}",
                 f"#define EMOJI_GLYPHS {len(bitmaps)}", f"#define EMOJI_NODES {count}",
                 f"#define EMOJI_RAW_BYTES {len(nodes + bitmap)}", f"#define EMOJI_NODE_BYTES {len(nodes)}",
                 f"#define EMOJI_BITMAP_BYTES {len(bitmaps[0])}",
                 "static const uint8_t emoji_compressed[] = {"]
        lines.extend("    " + ", ".join(f"0x{value:02x}" for value in data[index:index + 16]) + ","
                     for index in range(0, len(data), 16))
        lines.append("};")
        args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sequences", type=Path)
    parser.add_argument("fonts", type=Path, nargs="+")
    parser.add_argument("--size", type=int, default=18)
    parser.add_argument("--bpp", type=int, choices=(1, 2), default=1)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--preview", type=Path)
    generate(parser.parse_args())
