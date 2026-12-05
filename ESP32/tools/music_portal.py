"""Веб-плеер владельца и HTTPS-очередь выбора композиции для PetBox."""

import argparse
import base64
import hmac
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import re
import secrets
import ssl
import threading
import time
from urllib.parse import parse_qs, urlsplit

from https_server import BoundedHttpServer
from music_cover import cover_url, fetch_cover
from music_vk import VKMusic
from music_vk_relay import VKRelay
from music_yandex import MusicError, YandexMusic


TOKEN = re.compile(r"[A-Za-z0-9._~-]{32,128}")
MAX_REVISION = (1 << 53) - 1
SELECTION_SECONDS = 120
DEVICE_CATALOG_SIZE = 100
DEVICE_PAGE_SIZE = 4
DEVICE_CATALOG_SECONDS = 60


def basic(user, token):
    return b"Basic " + base64.b64encode(f"{user}:{token}".encode("ascii"))


def argument(params, name, maximum, default):
    values = params.get(name, [str(default)])
    if len(values) != 1 or not re.fullmatch(r"[0-9]{1,16}", values[0]) or int(values[0]) > maximum:
        raise MusicError(400, "invalid_query")
    return int(values[0])


def track_title(track):
    artist = " ".join((track.get("artist") or "").replace("\0", " ").split())
    title = " ".join((track.get("title") or "").replace("\0", " ").split()) or "Без названия"
    artist = artist.encode("utf-8")[:44].decode("utf-8", "ignore").rstrip()
    return " - ".join(filter(None, (artist, title))).encode("utf-8")[:95].decode("utf-8", "ignore")


class MusicPortal(BoundedHttpServer):
    def __init__(self, address, provider, owner_token, device_token, vk=None, vk_relay=None):
        if not TOKEN.fullmatch(owner_token) or not TOKEN.fullmatch(device_token) or owner_token == device_token:
            raise ValueError("Music portal needs distinct owner and device tokens (32–128 URL-safe characters)")
        self.providers = {"yandex": provider}
        if vk is not None:
            self.providers["vk"] = vk
        self.vk_relay = vk_relay
        self.owner_auth = basic("owner", owner_token)
        self.device_auth = basic("petbox", device_token)
        self.page = Path(__file__).with_suffix(".html").read_bytes()
        self.lock = threading.Lock()
        self.revision = 0
        self.selection = None
        self.expires = 0
        self.selection_provider = None
        self.selection_track_id = None
        self.relay_access = None
        self.cover_source = None
        self.cover_cache = None
        self.cover_lock = threading.Lock()
        self.command_lock = threading.Lock()
        self.catalog_lock = threading.Lock()
        self.catalog = None
        self.device_pending = False
        super().__init__(address, MusicHandler)

    def _resolve_track(self, track_id, provider):
        return self.providers[provider].stream(track_id)

    def _seek_track(self, track_id, provider, position_s):
        raise MusicError(409, "seek_unavailable")

    def select(self, track_id, provider="yandex", *, preserve_state=False, expected_revision=None, position_s=None):
        with self.command_lock:
            with self.lock:
                if expected_revision is not None and self.revision != expected_revision:
                    raise MusicError(409, "selection_changed")
                if position_s is not None and (not self.selection or not self.selection.get("seekable") or
                                               self.selection_provider != provider or self.selection_track_id != track_id):
                    raise MusicError(409, "seek_unavailable")
            track = (self._resolve_track(track_id, provider) if position_s is None
                     else self._seek_track(track_id, provider, position_s))
            if track.get("hls") and self.vk_relay is None:
                raise MusicError(503, "vk_hls_not_configured")
            title = track_title(track)
            with self.lock:
                self.revision = max(self.revision + 1, time.time_ns() // 1_000_000)
                self.selection = {"revision": self.revision, "url": track["url"], "title": title}
                if preserve_state or position_s is not None:
                    self.selection["preserve_state"] = True
                if track.get("seekable") is True:
                    self.selection["seekable"] = True
                if position_s is not None:
                    resolved = track.get("position_s", position_s)
                    if type(resolved) is not int or not 0 <= resolved <= 0xFFFFFFFF:
                        resolved = position_s
                    self.selection["position_s"] = resolved
                self.cover_source = cover_url(track.get("cover_url"))
                self.cover_cache = None
                if self.cover_source:
                    self.selection["has_cover"] = True
                duration = track.get("duration_s")
                if type(duration) is int and 0 < duration <= 0xFFFFFFFF:
                    self.selection["duration_s"] = duration
                self.selection_provider = provider
                self.selection_track_id = track_id
                self.relay_access = {"code": secrets.token_urlsafe(32), "client": None} if track.get("hls") else None
                self.expires = time.monotonic() + SELECTION_SECONDS
                return {"revision": self.revision, "title": title}

    def _catalog(self, provider):
        with self.catalog_lock:
            if self.catalog and self.catalog[0] == provider and self.catalog[1] > time.monotonic():
                return self.catalog[2]
            try:
                tracks = self.providers[provider].library(None, 0, DEVICE_CATALOG_SIZE)["tracks"]
            except MusicError as error:
                if error.status == 401:
                    return []
                raise
            tracks = [(track["id"], track_title(track)) for track in tracks[:DEVICE_CATALOG_SIZE]]
            self.catalog = provider, time.monotonic() + DEVICE_CATALOG_SECONDS, tracks
            return tracks

    @staticmethod
    def _selected_index(tracks, track_id):
        return next((index for index, (item_id, _title) in enumerate(tracks, 1)
                     if item_id == track_id), 0)

    def device_tracks(self, first):
        with self.lock:
            provider = self.selection_provider or "yandex"
            track_id = self.selection_track_id
        tracks = self._catalog(provider)
        return {"first": first, "total": len(tracks), "selected": self._selected_index(tracks, track_id),
                "titles": [title for _item_id, title in tracks[first - 1:first - 1 + DEVICE_PAGE_SIZE]]}

    def device_play(self, index=None, step=None, seek=None):
        with self.lock:
            if self.device_pending:
                raise MusicError(409, "selection_pending")
            if seek is not None and (not self.selection or not self.selection.get("seekable")):
                raise MusicError(409, "seek_unavailable")
            self.device_pending = True
            provider = self.selection_provider or "yandex"
            current, revision = self.selection_track_id, self.revision
        worker = threading.Thread(target=self._device_play, args=(provider, current, revision, index, step, seek),
                                  daemon=True)
        try:
            worker.start()
        except RuntimeError:
            with self.lock:
                self.device_pending = False
            raise MusicError(503, "selection_unavailable") from None

    def _device_play(self, provider, current, revision, index, step, seek):
        try:
            if seek is not None:
                self.select(current, provider, expected_revision=revision, position_s=seek)
                return
            if step == 0:
                if current is not None:
                    self.select(current, provider, preserve_state=True, expected_revision=revision)
                return
            tracks = self._catalog(provider)
            if step is not None:
                selected = self._selected_index(tracks, current)
                if not selected:
                    index = 1 if step > 0 else len(tracks)
                elif len(tracks) > 1:
                    index = (selected - 1 + step) % len(tracks) + 1
                else:
                    return
            if 1 <= index <= len(tracks):
                self.select(tracks[index - 1][0], provider, preserve_state=step is not None,
                            expected_revision=revision)
        except (MusicError, OSError, ValueError):
            pass
        finally:
            with self.lock:
                self.device_pending = False

    def device_selection(self, after, client=None):
        with self.lock:
            if self.expires <= time.monotonic() or self.revision <= after:
                return None
            if self.relay_access is None:
                return self.selection
            if self.relay_access["client"] is None:
                self.relay_access["client"] = client
            if client != self.relay_access["client"]:
                return None
            url = self.vk_relay.origin + "/device/vk-audio/" + self.relay_access["code"]
            return dict(self.selection, url=url)

    def device_cover(self, revision):
        with self.cover_lock:
            with self.lock:
                if self.revision != revision or self.expires <= time.monotonic() or not self.cover_source:
                    return None
                if self.cover_cache is not None:
                    return self.cover_cache
                source = self.cover_source
            cover = fetch_cover(source)
            with self.lock:
                if self.revision != revision or self.expires <= time.monotonic() or not self.cover_source:
                    return None
                # Пустой результат тоже сохраняется до следующего выбора.
                self.cover_cache = cover or b""
                return self.cover_cache

    def relay_source(self, code, client):
        with self.lock:
            access = self.relay_access
            if (self.expires <= time.monotonic() or access is None or access["client"] != client or
                    not hmac.compare_digest(code, access["code"])):
                raise MusicError(404, "not_found")
            return self.selection["url"]

    def _clear_selection(self, provider):
        if self.selection_provider is None or self.selection_provider == provider:
            self.revision += 1
        if self.selection_provider == provider:
            self.selection = None
            self.selection_provider = None
            self.selection_track_id = None
            self.relay_access = None
            self.cover_source = None
            self.cover_cache = None
            self.expires = 0

    def disconnect(self, provider="yandex"):
        with self.command_lock:
            self.providers[provider].disconnect()
            self._invalidate_provider(provider)

    def import_token(self, token, provider="yandex"):
        with self.command_lock:
            account = self.providers[provider].import_token(token)
            self._invalidate_provider(provider)
            return account

    def _invalidate_provider(self, provider):
        with self.catalog_lock:
            if self.catalog and self.catalog[0] == provider:
                self.catalog = None
        with self.lock:
            self._clear_selection(provider)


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
        if not query:
            return {}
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
            self.body_read = True
            obj = json.loads(self.rfile.read(int(lengths[0])))
        except (ValueError, UnicodeDecodeError):
            raise MusicError(400, "invalid_json_body") from None
        if not isinstance(obj, dict):
            raise MusicError(400, "invalid_json_body")
        return obj

    def _handle(self, post):
        route = urlsplit(self.path)
        media = re.fullmatch(r"/device/vk-audio/([A-Za-z0-9_-]{43})", route.path)
        if not post and media and not route.query:
            return self._audio(self.server.relay_source(media[1], self.client_address[0]))
        device = route.path in ("/device/selection", "/device/cover", "/device/tracks", "/device/play")
        if not self._authorized(device):
            return
        if not post and route.path == "/device/cover":
            query = self._query(route.query, {"revision"})
            cover = self.server.device_cover(argument(query, "revision", MAX_REVISION, 0))
            if cover:
                self._send(200, cover, "application/octet-stream")
            else:
                self._send(404)
        elif not post and route.path == "/device/selection":
            query = self._query(route.query, {"after"})
            selection = self.server.device_selection(argument(query, "after", MAX_REVISION, 0),
                                                     self.client_address[0])
            self._json(selection) if selection is not None else self._send(204)
        elif not post and route.path == "/device/tracks":
            query = self._query(route.query, {"first"})
            first = argument(query, "first", DEVICE_CATALOG_SIZE, 1)
            if not first:
                raise MusicError(400, "invalid_query")
            self._json(self.server.device_tracks(first))
        elif post and route.path == "/device/play" and not route.query:
            command = self._body()
            index, step, seek = command.get("index"), command.get("step"), command.get("seek")
            if set(command) == {"index"} and type(index) is int and 1 <= index <= DEVICE_CATALOG_SIZE:
                self.server.device_play(index=index)
            elif set(command) == {"step"} and type(step) is int and step in (-1, 0, 1):
                self.server.device_play(step=step)
            elif set(command) == {"seek"} and type(seek) is int and 0 <= seek <= 0xFFFFFFFF:
                self.server.device_play(seek=seek)
            else:
                raise MusicError(400, "invalid_track_command")
            self._send(202)
        elif not post and route.path == "/":
            self._send(200, self.server.page, "text/html; charset=utf-8")
        elif not post and route.path == "/api/providers":
            self._json(list(self.server.providers))
        else:
            provider_route = re.fullmatch(r"/api/(yandex|vk)/([a-z]+)", route.path)
            if not provider_route or provider_route[1] not in self.server.providers:
                raise MusicError(404, "not_found")
            self._music(post, provider_route[1], provider_route[2], route.query)

    def _music(self, post, name, action, query_string):
        provider = self.server.providers[name]
        if not post and action == "status":
            self._json(provider.status())
        elif not post and action == "search" and name == "yandex":
            query = self._query(query_string, {"q", "page"})
            search = query.get("q", [""])[0].strip()
            if not 0 < len(search) <= 160:
                raise MusicError(400, "invalid_query")
            self._json(provider.search(search, argument(query, "page", 100000, 0)))
        elif not post and action == "library":
            allowed = {"playlist", "offset", "limit"}
            if name == "vk":
                allowed.add("q")
            query = self._query(query_string, allowed)
            args = (query.get("playlist", [None])[0], argument(query, "offset", 100000, 0),
                    argument(query, "limit", 100, 50))
            search = query.get("q", [""])[0].strip()
            if len(search) > 160:
                raise MusicError(400, "invalid_query")
            self._json(provider.library(*args, query=search) if name == "vk" else provider.library(*args))
        elif post and action == "login" and name == "yandex" and self._body() == {}:
            self._json(provider.begin_login())
        elif post and action == "import":
            self._json(self.server.import_token(self._body().get("token"), name))
        elif post and action == "disconnect" and self._body() == {}:
            self.server.disconnect(name)
            self._send(204)
        elif post and action == "play":
            self._json(self.server.select(self._body().get("id"), name))
        else:
            raise MusicError(404, "not_found")

    def _audio(self, source):
        with self.server.vk_relay.stream(source) as stream:
            block = stream.read1(8192)
            if not block:
                raise MusicError(502, "vk_track_unavailable")
            self.send_response(200)
            self.send_header("Content-Type", "audio/mpeg")
            self.send_header("Connection", "close")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while block:
                    self.wfile.write(block)
                    block = stream.read1(8192)
            except OSError:
                self.close_connection = True

    def _serve(self, post):
        self.body_read = False
        try:
            self._handle(post)
        except MusicError as error:
            self._json({"error": error.code}, error.status)
        except (OSError, ValueError):
            self._json({"error": "request_failed"}, 502)
        finally:
            if post and not self.body_read:
                self._discard_small_body()

    def _discard_small_body(self):
        lengths = self.headers.get_all("Content-Length", [])
        if (len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,3}", lengths[0]) or
                "Transfer-Encoding" in self.headers):
            return
        # Ответ успевает дойти до клиента до закрытия сокета с непрочитанным телом.
        self.connection.settimeout(0.2)
        try:
            self.rfile.read(int(lengths[0]))
        except OSError:
            pass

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
    parser.add_argument("--vk-session", type=Path)
    parser.add_argument("--media-origin")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    provider = YandexMusic(args.session, os.environ.get("YANDEX_MUSIC_CLIENT_ID"),
                           os.environ.get("YANDEX_MUSIC_CLIENT_SECRET"))
    if args.vk_session is not None and args.vk_session.resolve() == args.session.resolve():
        parser.error("--session and --vk-session must use different files")
    if args.media_origin and args.vk_session is None:
        parser.error("--media-origin requires --vk-session")
    vk = VKMusic(args.vk_session) if args.vk_session is not None else None
    relay = VKRelay(args.media_origin, args.ffmpeg) if args.media_origin else None
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(args.cert, args.key)
    with MusicPortal((args.bind, args.port), provider, os.environ["PETBOX_MUSIC_OWNER_TOKEN"],
                     os.environ["PETBOX_MUSIC_DEVICE_TOKEN"], vk, relay) as server:
        # Рукопожатие TLS обслуживает обычный клиентский слот.
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        server.serve_forever()


if __name__ == "__main__":
    main()
