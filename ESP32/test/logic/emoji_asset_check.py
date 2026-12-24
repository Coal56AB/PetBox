"""Проверка формата и конкретных глифов полного цветного ресурса."""

import hashlib
from pathlib import Path
import re
import struct
import unittest
import zlib


DISPLAY = Path(__file__).resolve().parents[2] / "src" / "display"


class EmojiAssetCheck(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = (DISPLAY / "emoji18-v2.bin").read_bytes()
        (cls.magic, cls.version, cls.pixels, cls.glyphs, cls.nodes, tree_size,
         index_size, bitmap_size) = struct.unpack_from("<8s7I", cls.data)
        cls.tree = cls.data[36:36 + tree_size]
        start = 36 + tree_size
        cls.index = struct.unpack_from(f"<{cls.glyphs + 1}I", cls.data, start)
        cls.bitmap = cls.data[start + index_size:]
        assert bitmap_size == len(cls.bitmap)

    def field(self, node, plane, width):
        return sum(self.tree[(plane + byte) * self.nodes + node] << (byte * 8) for byte in range(width))

    def glyph(self, text):
        node = 0
        for value in map(ord, text):
            if value == 0xFE0F:
                continue
            left = self.field(node, 3, 2)
            end = left + self.field(node, 5, 2)
            for child in range(left, end):
                if self.field(child, 0, 3) == value:
                    node = child
                    break
            else:
                return None
        image = self.field(node, 7, 2)
        return image - 1 if image else None

    def raw(self, image):
        return zlib.decompress(self.bitmap[self.index[image]:self.index[image + 1]])

    def test_digest_and_format(self):
        metadata = (DISPLAY / "emoji_color_asset.inc").read_text(encoding="utf-8")
        sha = bytes(int(value, 16) for value in re.findall(r"0x[0-9a-f]{2}", metadata))
        self.assertEqual(hashlib.sha256(self.data).digest(), sha)
        self.assertEqual((self.magic, self.version, self.pixels), (b"PBEMOJI1", 1, 24))
        self.assertEqual(sum(bool(self.field(node, 7, 2)) for node in range(self.nodes)), 3972)
        self.assertEqual(self.index[-1], len(self.bitmap))
        self.assertEqual(self.index[0], 0)
        for index in range(self.glyphs):
            self.assertLess(self.index[index], self.index[index + 1])
            raw = self.raw(index)
            self.assertEqual(len(raw), 48 + self.pixels * self.pixels // 2)
            # Хотя бы один видимый пиксель у каждого глифа.
            self.assertTrue(any(raw[3 * color + 2] for value in raw[48:]
                                for color in (value >> 4, value & 15)))

    def test_sequences_and_colored_variants(self):
        thumbs = [self.glyph(value) for value in ("👍", "👍🏻", "👍🏼", "👍🏽", "👍🏾", "👍🏿")]
        self.assertNotIn(None, thumbs)
        self.assertEqual(len(set(thumbs)), len(thumbs))
        for group in (("🇷🇺", "🇧🇷", "🇯🇵"), ("👩‍🚀", "👩🏿‍🚀", "👩‍⚕️"), ("🏳️‍🌈", "🏳️‍⚧️", "🏴")):
            glyphs = [self.glyph(value) for value in group]
            self.assertNotIn(None, glyphs)
            self.assertEqual(len(set(glyphs)), len(glyphs))
        self.assertEqual(self.glyph("❤️"), self.glyph("❤"))
        self.assertIsNone(self.glyph("1"))
        self.assertIsNotNone(self.glyph("1️⃣"))
        self.assertIsNone(self.glyph("А"))
        self.assertIsNotNone(self.glyph("🫫"))  # Новая пиктограмма Emoji 18.0.

    def test_builtins_match_atlas(self):
        source = (DISPLAY / "emoji_gift_color.inc").read_text(encoding="utf-8")
        for name, sequence in (("heart", "❤"), ("smile", "😊"), ("party", "🎉")):
            encoded = re.search(rf"{name}_compressed\[\] = \{{(.*?)\}};", source, re.S).group(1)
            compressed = bytes(int(value, 16) for value in re.findall(r"0x[0-9a-f]{2}", encoded))
            self.assertEqual(zlib.decompress(compressed), self.raw(self.glyph(sequence)))

    def test_smile_outline_has_no_stray_pixels(self):
        raw = self.raw(self.glyph("😊"))
        for x, y in ((1, 3), (0, 18), (1, 18), (22, 18), (17, 22)):
            pixel = y * self.pixels + x
            packed = raw[48 + pixel // 2]
            color = packed & 15 if pixel % 2 else packed >> 4
            self.assertEqual(raw[color * 3 + 2], 0, (x, y))


if __name__ == "__main__":
    unittest.main()
