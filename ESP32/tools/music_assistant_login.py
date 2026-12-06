"""Optional Yandex QR login through a local Music Assistant installation."""

import base64
import json
import math
import re
import time
import urllib.request
from urllib.parse import unquote_to_bytes, urlsplit
from xml.etree import ElementTree

from music_yandex import MusicError, https_url


SAVE_SETTLE_SECONDS = 6
SAVE_TIMEOUT_SECONDS = 20
QR_CONFIRM_GRACE_SECONDS = 16


def decode_passport_qr(image):
    """Read the QR from the Segno SVG returned by Music Assistant."""
    from PIL import Image, ImageDraw
    import zxingcpp

    if not isinstance(image, str) or len(image) > 40000:
        raise ValueError("Unexpected QR image size")
    media, data = image.split(",", 1)
    if media == "data:image/svg+xml;base64":
        svg = base64.b64decode(data, validate=True)
    elif media in ("data:image/svg+xml", "data:image/svg+xml;charset=utf-8"):
        svg = unquote_to_bytes(data)
    else:
        raise ValueError("Unexpected QR image type")
    root = ElementTree.fromstring(svg)
    ns = "{http://www.w3.org/2000/svg}"
    group = root.find(ns + "g")
    scale = re.fullmatch(r"scale\(([1-9]\d?)\)", group.get("transform", "")) if group is not None else None
    if root.tag != ns + "svg" or not scale:
        raise ValueError("Unexpected QR coordinate system")
    factor = int(scale[1])
    width, height = [int(root.get(key, "0")) for key in ("width", "height")]
    if width != height or width % factor or not 21 <= width // factor <= 185:
        raise ValueError("Unexpected QR dimensions")
    size = width // factor
    qr = Image.new("L", (size, size), 255)
    draw = ImageDraw.Draw(qr)
    lines = [node for node in group.findall(ns + "path") if node.get("class") == "qrline"]
    if len(lines) != 1:
        raise ValueError("Unexpected QR path")
    path = lines[0].get("d", "")
    pattern = re.compile(r"([Mm])(-?\d+) (-?\d+(?:\.5)?)h(\d+)")
    end = x = 0
    y = 0.0
    for run in pattern.finditer(path):
        direction, offset_x, offset_y, length = run.groups()
        if run.start() != end or (direction == "M") != (end == 0):
            raise ValueError("Unexpected QR path instruction")
        x += int(offset_x)
        y += float(offset_y)
        right = x + int(length)
        if not (0 <= x < right <= size and 0 <= y < size and y % 1 == 0.5):
            raise ValueError("QR path outside image")
        draw.line((x, int(y), right - 1, int(y)), fill=0)
        x, end = right, run.end()
    if not end or end != len(path):
        raise ValueError("Incomplete QR path")
    result = zxingcpp.read_barcode(qr.resize((size * 4, size * 4), Image.Resampling.NEAREST),
                                   formats=zxingcpp.BarcodeFormat.QRCode)
    if not result or not https_url(result.text, 512):
        raise ValueError("QR does not contain a valid HTTPS URL")
    host = urlsplit(result.text).hostname
    domains = ("yandex.ru", "yandex.com", "ya.ru")
    if not any(host == domain or host.endswith("." + domain) for domain in domains):
        raise ValueError("QR does not point to Yandex")
    return result.text


class MusicAssistantLogin:
    """Drive the provider's setup or reconfigure flow and read its completion."""

    def __init__(self, base_url, bearer, read_token, decode=decode_passport_qr):
        parts = urlsplit(base_url)
        if parts.scheme != "http" or parts.hostname not in ("127.0.0.1", "::1", "localhost"):
            raise ValueError("Music Assistant login requires a loopback API")
        self.api = base_url.rstrip("/") + "/api"
        self.bearer = bearer
        self.read_token = read_token
        self.decode = decode
        self.flow_id = None
        self.url = None
        self.image = None
        self.deadline = 0
        self.ready_at = 0
        self.instance = None
        self.previous_revision = None

    def _command(self, command, **args):
        request = urllib.request.Request(self.api,
            json.dumps({"message_id": "petbox-music-login", "command": command, "args": args}).encode(),
            {"Content-Type": "application/json", "Authorization": "Bearer " + self.bearer})
        with urllib.request.urlopen(request, timeout=6) as result:
            response = json.load(result)
        if isinstance(response, dict) and "error_code" in response:
            raise ValueError("Music Assistant command failed")
        return response

    def _clear(self):
        self.flow_id = self.url = self.image = self.instance = None
        self.deadline = self.ready_at = 0
        self.previous_revision = None

    def abort(self):
        flow_id = self.flow_id
        self._clear()
        if flow_id:
            try:
                self._command("config/flows/abort", flow_id=flow_id)
            except (OSError, ValueError):
                pass

    def begin(self):
        try:
            if self.flow_id and self.deadline + QR_CONFIRM_GRACE_SECONDS > time.time():
                return self._pending()
            self.abort()
            self.instance = self._provider_instance()
            if self.instance:
                self.previous_revision, _ = self.read_token(self.instance)
            step = (self._command("config/providers/reconfigure", instance_id=self.instance) if self.instance else
                    self._command("config/providers/setup", provider_domain="yandex_music"))
            self.flow_id = step["flow_id"]
            if step.get("step_id") == "user":
                step = self._command("config/flows/submit", flow_id=self.flow_id,
                                    values={"method": "qr", "remember_session": True})
            retry_until = time.monotonic() + 4
            while step.get("type") == "progress" and not step.get("image") and time.monotonic() < retry_until:
                time.sleep(0.25)
                step = self._command("config/flows/get", flow_id=self.flow_id)
            if step.get("type") != "progress" or not step.get("image"):
                raise ValueError("Music Assistant did not supply a QR")
            self._read_step(step)
            return self._pending()
        except (OSError, ValueError, TypeError, KeyError, ImportError, ElementTree.ParseError):
            self.abort()
            raise MusicError(502, "yandex_login_failed") from None

    def _provider_instance(self):
        configs = self._command("config/providers", provider_domain="yandex_music")
        instances = [item["instance_id"] for item in configs if item.get("domain") == "yandex_music"]
        if len(instances) > 1:
            raise ValueError("Expected at most one Yandex provider")
        return instances[0] if instances else None

    def _read_step(self, step):
        if self.image != step["image"]:
            self.url = self.decode(step["image"])
            self.image = step["image"]
        deadline = float(step["expires_at"])
        if not math.isfinite(deadline) or deadline > time.time() + 900:
            raise ValueError("Unexpected QR expiry")
        self.deadline = deadline

    def _pending(self):
        return {"state": "pending", "verification_url": self.url, "user_code": "",
                "expires_in": max(0, min(900, math.ceil(self.deadline - time.time()) + QR_CONFIRM_GRACE_SECONDS))}

    def _finished(self):
        now = time.monotonic()
        if now >= self.ready_at + SAVE_TIMEOUT_SECONDS:
            raise ValueError("Music Assistant did not persist the new session")
        # Завершение формы опережает отложенную запись настроек Music Assistant.
        if now >= self.ready_at:
            try:
                self.instance = self.instance or self._provider_instance()
                if self.instance:
                    revision, token = self.read_token(self.instance)
                    if token and revision != self.previous_revision:
                        self._clear()
                        return {"state": "connected"}, token
            except (OSError, ValueError):
                pass
        return self._pending(), None

    def poll(self):
        """Return the public status and, on completion, the token for local import."""
        try:
            if self.ready_at:
                return self._finished()
            try:
                step = self._command("config/flows/get", flow_id=self.flow_id)
            except (OSError, ValueError):
                # Music Assistant убирает завершённую форму до очередного опроса.
                # Подтверждение — новая сохранённая версия токена этого провайдера.
                self.ready_at = time.monotonic() + SAVE_SETTLE_SECONDS
                return self._pending(), None
            if step.get("type") in ("finish", "done"):
                self.instance = step["result"]["instance_id"]
                self.ready_at = time.monotonic() + SAVE_SETTLE_SECONDS
                return self._pending(), None
            if step.get("type") == "progress" and step.get("image"):
                self._read_step(step)
                return self._pending(), None
            self.abort()
            return {"state": "disconnected"}, None
        except (OSError, ValueError, TypeError, KeyError, ImportError, ElementTree.ParseError):
            self.abort()
            raise MusicError(502, "yandex_connection_failed") from None
