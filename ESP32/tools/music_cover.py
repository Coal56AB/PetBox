"""Подготовка миниатюры трека для экрана колонки."""

import io
from http.client import HTTPException
import struct
import time
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener


SIZE = 96
MAX_IMAGE_BYTES = 512 * 1024
MAX_IMAGE_PIXELS = 4 * 1024 * 1024
IMAGE_TIMEOUT = 3
COVER_HOSTS = ("avatars.yandex.net", "avatars.mds.yandex.net", "music-avatars.music.yandex.net",
               "vkuserphoto.ru", "userapi.com")


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *_args, **_kwargs):
        return None


def cover_url(url):
    if not isinstance(url, str) or not 0 < len(url) <= 2048:
        return None
    if any(not 32 < ord(char) < 127 or char == "\\" for char in url):
        return None
    try:
        parts = urlsplit(url)
        host = parts.hostname or ""
        if (parts.scheme == "https" and parts.port in (None, 443) and parts.path and
                parts.username is None and parts.password is None and not parts.fragment and
                any(host == domain or host.endswith("." + domain) for domain in COVER_HOSTS)):
            return url
    except ValueError:
        pass
    return None


def fetch_cover(url, opener=None):
    """Сетевой сбой или неподдерживаемое изображение оставляют стандартную ноту."""
    if not cover_url(url):
        return None
    try:
        from PIL import Image, ImageOps
    except ImportError:
        return None
    try:
        open_image = opener or build_opener(NoRedirect()).open
        deadline = time.monotonic() + IMAGE_TIMEOUT
        with open_image(Request(url), timeout=IMAGE_TIMEOUT) as response:
            data = bytearray()
            while len(data) <= MAX_IMAGE_BYTES and time.monotonic() < deadline:
                block = response.read1(min(8192, MAX_IMAGE_BYTES + 1 - len(data)))
                if not block:
                    break
                data.extend(block)
            else:
                return None
        with Image.open(io.BytesIO(data), formats=("JPEG", "PNG", "WEBP")) as source:
            if source.width * source.height > MAX_IMAGE_PIXELS:
                return None
            image = ImageOps.fit(ImageOps.exif_transpose(source).convert("RGB"), (SIZE, SIZE),
                                 Image.Resampling.LANCZOS)
        rgb = iter(image.tobytes())
        pixels = ((red >> 3) << 11 | (green >> 2) << 5 | blue >> 3 for red, green, blue in zip(rgb, rgb, rgb))
        return struct.pack(f"<{SIZE * SIZE}H", *pixels)
    except (HTTPException, OSError, ValueError, Image.DecompressionBombError):
        return None
