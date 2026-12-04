"""Веб-плеер владельца и HTTPS-очередь выбора композиции для PetBox."""

import argparse
import base64
import hmac
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import re
import ssl
import threading
import time
from urllib.parse import parse_qs, urlsplit

from https_server import BoundedHttpServer
from music_yandex import MusicError, YandexMusic


TOKEN = re.compile(r"[A-Za-z0-9._~-]{32,128}")
MAX_REVISION = (1 << 53) - 1
SELECTION_SECONDS = 120


def basic(user, token):
    return b"Basic " + base64.b64encode(f"{user}:{token}".encode("ascii"))


def argument(params, name, maximum, default):
    values = params.get(name, [str(default)])
    if len(values) != 1 or not re.fullmatch(r"[0-9]{1,16}", values[0]) or int(values[0]) > maximum:
        raise MusicError(400, "invalid_query")
    return int(values[0])


class MusicPortal(BoundedHttpServer):
    def __init__(self, address, provider, owner_token, device_token):
        if not TOKEN.fullmatch(owner_token) or not TOKEN.fullmatch(device_token) or owner_token == device_token:
            raise ValueError("Music portal needs distinct owner and device tokens (32–128 URL-safe characters)")
        self.provider = provider
        self.owner_auth = basic("owner", owner_token)
        self.device_auth = basic("petbox", device_token)
        self.page = Path(__file__).with_suffix(".html").read_bytes()
        self.lock = threading.Lock()
        self.revision = 0
        self.selection = None
        self.expires = 0
        super().__init__(address, MusicHandler)

    def select(self, track_id):
        with self.lock:
            track = self.provider.stream(track_id)
            name = " ".join(track["title"].replace("\0", " ").split()) or "Без названия"
            title = name.encode("utf-8")[:95].decode("utf-8", "ignore")
            self.revision = max(self.revision + 1, time.time_ns() // 1_000_000)
            self.selection = {"revision": self.revision, "url": track["url"], "title": title}
            self.expires = time.monotonic() + SELECTION_SECONDS
            return {"revision": self.revision, "title": title}

    def device_selection(self, after):
        with self.lock:
            return self.selection if self.expires > time.monotonic() and self.revision > after else None

    def disconnect(self):
        with self.lock:
            self.provider.disconnect()
            self.selection = None
            self.expires = 0

    def import_token(self, token):
        with self.lock:
            account = self.provider.import_token(token)
            self.selection = None
            self.expires = 0
            return account


class MusicHandler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def _send(self, status, data=b"", media="application/json", challenge=False):
        self.send_response(status)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; "
                         "style-src 'unsafe-inline'; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'")
        if challenge:
            self.send_header("WWW-Authenticate", 'Basic realm="PetBox Music"')
        self.end_headers()
        if data:
            self.wfile.write(data)

    def _json(self, data, status=200):
        self._send(status, json.dumps(data, ensure_ascii=False).encode("utf-8"))

    def _authorized(self, device):
        expected = self.server.device_auth if device else self.server.owner_auth
        values = self.headers.get_all("Authorization", [])
        if len(values) != 1 or not hmac.compare_digest(values[0].encode("latin1"), expected):
            self._send(401, challenge=not device)
            return False
        return True

    def _query(self, query, allowed):
        try:
            params = parse_qs(query, keep_blank_values=True, strict_parsing=True, max_num_fields=len(allowed))
        except ValueError:
            raise MusicError(400, "invalid_query") from None
        if set(params) - allowed or any(len(values) != 1 for values in params.values()):
            raise MusicError(400, "invalid_query")
        return params

    def _body(self):
        lengths = self.headers.get_all("Content-Length", [])
        if (len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,3}", lengths[0]) or
                self.headers.get("Transfer-Encoding") or self.headers.get_content_type() != "application/json"):
            raise MusicError(400, "invalid_json_body")
        try:
            obj = json.loads(self.rfile.read(int(lengths[0])))
        except (ValueError, UnicodeDecodeError):
            raise MusicError(400, "invalid_json_body") from None
        if not isinstance(obj, dict):
            raise MusicError(400, "invalid_json_body")
        return obj

    def _handle(self, post):
        route = urlsplit(self.path)
        device = route.path == "/device/selection"
        if not self._authorized(device):
            return
        provider = self.server.provider
        if not post and device:
            query = self._query(route.query, {"after"})
            selection = self.server.device_selection(argument(query, "after", MAX_REVISION, 0))
            self._json(selection) if selection is not None else self._send(204)
        elif not post and route.path == "/":
            self._send(200, self.server.page, "text/html; charset=utf-8")
        elif not post and route.path == "/api/yandex/status":
            self._json(provider.status())
        elif not post and route.path == "/api/yandex/library":
            query = self._query(route.query, {"playlist", "offset", "limit"})
            self._json(provider.library(query.get("playlist", [None])[0], argument(query, "offset", 100000, 0),
                                        argument(query, "limit", 100, 50)))
        elif post and route.path == "/api/yandex/login" and self._body() == {}:
            self._json(provider.begin_login())
        elif post and route.path == "/api/yandex/import":
            self._json(self.server.import_token(self._body().get("token")))
        elif post and route.path == "/api/yandex/disconnect" and self._body() == {}:
            self.server.disconnect()
            self._send(204)
        elif post and route.path == "/api/yandex/play":
            self._json(self.server.select(self._body().get("id")))
        else:
            raise MusicError(404, "not_found")

    def _serve(self, post):
        try:
            self._handle(post)
        except MusicError as error:
            self._json({"error": error.code}, error.status)
        except (OSError, ValueError):
            self._json({"error": "request_failed"}, 502)

    def do_GET(self):
        self._serve(False)

    def do_POST(self):
        self._serve(True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=9445)
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--session", type=Path, required=True)
    args = parser.parse_args()
    provider = YandexMusic(args.session, os.environ.get("YANDEX_MUSIC_CLIENT_ID"),
                           os.environ.get("YANDEX_MUSIC_CLIENT_SECRET"))
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(args.cert, args.key)
    with MusicPortal((args.bind, args.port), provider, os.environ["PETBOX_MUSIC_OWNER_TOKEN"],
                     os.environ["PETBOX_MUSIC_DEVICE_TOKEN"]) as server:
        # Рукопожатие TLS обслуживает обычный клиентский слот.
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        server.serve_forever()


if __name__ == "__main__":
    main()
