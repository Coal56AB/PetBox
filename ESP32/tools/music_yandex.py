"""Авторизация Яндекса, медиатека и разрешение полного MP3 для плеера."""

from collections import OrderedDict
import json
import os
import re
import tempfile
import threading
import time
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener, urlopen

from music_cover import cover_url
from music_resolve import artist_match_rank, artist_search_spelling, normalize

PLAYBACK_METADATA_COUNT = 256
PLAYBACK_METADATA_SECONDS = 300
WARM_STREAM_SECONDS = 60
WARM_STREAM_REQUEST_TIMEOUT = 2
TRACK_ID = re.compile(r"[0-9]{1,14}(?::[0-9]{1,14})?")
DEVICE_MP3_URL_LIMIT = 511
YANDEX_MP3_URL_LIMIT = 4096


def yandex_mp3_url(url):
    if not https_url(url, YANDEX_MP3_URL_LIMIT):
        return False
    address = urlsplit(url)
    try:
        return (address.port in (None, 443) and
                (address.hostname == "api.music.yandex.net" or address.hostname.endswith(".strm.yandex.net")))
    except ValueError:
        return False


class YandexMusicRedirect(HTTPRedirectHandler):
    # В Python 3.10 обработчик GET ещё не поддерживает постоянное перенаправление 308.
    def http_error_308(self, req, fp, code, msg, headers):
        return self.http_error_302(req, fp, 307, msg, headers)

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not yandex_mp3_url(newurl):
            raise MusicError(502, "yandex_stream_failed")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def open_yandex_mp3(url, byte_range=None):
    if not yandex_mp3_url(url):
        raise MusicError(502, "yandex_stream_failed")
    headers = {"Range": byte_range} if byte_range else {}
    return build_opener(YandexMusicRedirect()).open(Request(url, headers=headers), timeout=8)


class MusicError(Exception):
    def __init__(self, status, code):
        super().__init__(code)
        self.status = status
        self.code = code


def open_provider():
    from yandex_music import Client
    from yandex_music.exceptions import YandexMusicError

    return Client, (YandexMusicError, OSError)


def refresh_token(refresh, client_id, client_secret):
    fields = {"grant_type": "refresh_token", "refresh_token": refresh,
              "client_id": client_id, "client_secret": client_secret}
    request = Request("https://oauth.yandex.ru/token", urlencode(fields).encode("ascii"))
    with urlopen(request, timeout=8) as response:
        return json.load(response)


def write_session(path, data):
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as file:
        name = file.name
        try:
            json.dump(data, file)
            file.close()
            os.replace(name, path)
        finally:
            if os.path.exists(name):
                os.unlink(name)


def track_metadata(track):
    artist = ", ".join(str(item.name) for item in track.artists)
    title = track.title or "Без названия"
    return {"id": str(track.track_id), "title": title, "artist": artist}


def track_cover_url(track):
    albums = getattr(track, "albums", None) or ()
    for entry in (track, *albums):
        uri = getattr(entry, "cover_uri", None)
        if not isinstance(uri, str):
            continue
        uri = uri.replace("%%", "200x200")
        if uri.startswith("//"):
            uri = "https:" + uri
        elif "://" not in uri:
            uri = "https://" + uri
        image = cover_url(uri)
        if image:
            return image
    return None


def https_url(url, limit):
    try:
        parts = urlsplit(url)
        return (0 < len(url) <= limit and parts.scheme == "https" and bool(parts.hostname) and
                not parts.username and not parts.password and not parts.fragment and
                all(32 < ord(char) < 127 and char != "\\" for char in url))
    except (ValueError, TypeError):
        return False


class YandexMusic:
    def __init__(self, path, client_id, client_secret, client_factory=None, errors=(), refresher=refresh_token):
        self.path = path
        self.client_id = client_id
        self.client_secret = client_secret
        if client_factory is None:
            client_factory, errors = open_provider()
        self.client_factory = client_factory
        self.errors = (*errors, OSError, ValueError)
        self.refresher = refresher
        self.lock = threading.Lock()
        self.metadata_lock = threading.Lock()
        self.metadata = OrderedDict()
        self.warmed_stream = None
        self.code = None
        self.client = None
        self.account = None
        self.next_poll = 0
        self.deadline = 0
        try:
            self.session = json.loads(path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            self.session = None

    def _client(self):
        if self.session is None:
            raise MusicError(401, "yandex_login_required")
        expiry = self.session["expires_at"]
        if expiry is not None and expiry <= time.time() + 30:
            fresh = self.refresher(self.session["refresh_token"], self.client_id, self.client_secret)
            self._save(fresh["access_token"], fresh["refresh_token"], fresh["expires_in"])
        if self.client is None:
            client = self._music_client(self.session["access_token"])
            self.client = client
            self.account = client.me.account.login
        return self.client

    def _music_client(self, access):
        client = self.client_factory(access).init(timeout=8)
        if client.me is None or client.me.account is None or not client.me.account.login:
            raise MusicError(401, "music_access_denied")
        return client

    def _accept(self, session, client):
        write_session(self.path, session)
        self.session = session
        self.client = client
        self.account = client.me.account.login
        self.code = None
        self.warmed_stream = None
        with self.metadata_lock:
            self.metadata.clear()

    def _save(self, access, refresh, expires):
        if not access or not refresh or expires <= 0:
            raise MusicError(502, "invalid_yandex_token")
        client = self._music_client(access)
        if client.users_likes_tracks(timeout=8) is None:
            raise MusicError(401, "music_access_denied")
        self._accept({"access_token": access, "refresh_token": refresh, "expires_at": time.time() + expires}, client)

    def import_token(self, access):
        if not isinstance(access, str) or not re.fullmatch(r"[!-~]{20,800}", access):
            raise MusicError(400, "invalid_yandex_token")
        with self.lock:
            try:
                client = self._music_client(access)
                if client.users_likes_tracks(timeout=8) is None:
                    raise MusicError(401, "music_access_denied")
                self._accept({"access_token": access, "refresh_token": None, "expires_at": None}, client)
                return {"state": "connected", "account": self.account}
            except self.errors:
                raise MusicError(401, "music_access_denied") from None

    def begin_login(self):
        with self.lock:
            if self.session is not None:
                raise MusicError(409, "already_connected")
            if not self.client_id or not self.client_secret:
                raise MusicError(503, "yandex_oauth_not_configured")
            if self.code is None or self.deadline <= time.monotonic():
                try:
                    code = self.client_factory().request_device_code(device_name="PetBox", client_id=self.client_id)
                except self.errors:
                    raise MusicError(502, "yandex_login_failed") from None
                if not https_url(code.verification_url, 512):
                    raise MusicError(502, "invalid_verification_url")
                self.code = code
                self.next_poll = time.monotonic() + max(1, code.interval)
                self.deadline = time.monotonic() + code.expires_in
            return self._pending()

    def _pending(self):
        return {"state": "pending", "verification_url": self.code.verification_url,
                "user_code": self.code.user_code, "expires_in": max(0, int(self.deadline - time.monotonic()))}

    def status(self):
        with self.lock:
            try:
                if self.code is not None and time.monotonic() >= self.deadline:
                    self.code = None
                if self.code is not None and time.monotonic() >= self.next_poll:
                    code = self.code
                    self.next_poll = time.monotonic() + max(1, code.interval)
                    token = self.client_factory().poll_device_token(code.device_code, self.client_id, self.client_secret)
                    if token is not None:
                        self.code = None
                        self._save(token.access_token, token.refresh_token, token.expires_in)
                if self.code is not None:
                    return self._pending()
                if self.session is None:
                    return {"state": "disconnected"}
                self._client()
                return {"state": "connected", "account": self.account}
            except self.errors:
                self.code = None
                raise MusicError(502, "yandex_connection_failed") from None

    def disconnect(self):
        with self.lock:
            self.path.unlink(missing_ok=True)
            self.code = self.session = self.client = self.account = None
            self.warmed_stream = None
            with self.metadata_lock:
                self.metadata.clear()

    def library(self, playlist=None, offset=0, limit=50):
        if (playlist is not None and not playlist.isascii()) or not 0 <= offset <= 100000 or not 1 <= limit <= 100:
            raise MusicError(400, "invalid_library_query")
        with self.lock:
            try:
                client = self._client()
                playlists = client.users_playlists_list(timeout=8)
                if playlist is None:
                    listing = client.users_likes_tracks(timeout=8)
                elif any(str(item.kind) == playlist for item in playlists):
                    listing = client.users_playlists(playlist, timeout=8)
                else:
                    raise MusicError(404, "playlist_not_found")
                entries = listing.tracks if listing is not None else []
                page = list(entries[offset:offset + limit])
                missing = [item.track_id for item in page if item.track is None]
                details = {str(item.track_id): item for item in client.tracks(missing, timeout=8)} if missing else {}
                tracks = [item.track or details.get(str(item.track_id)) for item in page]
                self._remember_metadata(item for item in tracks if item is not None)
                return {"playlists": [{"id": str(item.kind), "title": item.title} for item in playlists],
                        "tracks": [track_metadata(item) for item in tracks if item is not None],
                        "next": offset + limit if offset + limit < len(entries) else None}
            except self.errors:
                raise MusicError(502, "yandex_library_failed") from None

    def search(self, query, page):
        with self.lock:
            try:
                result = self._client().search(query, type_="track", page=page, timeout=8)
                found = result.tracks if result is not None else None
                entries = (found.results or []) if found is not None else []
                more = bool(entries and found.per_page > 0 and (page + 1) * found.per_page < found.total)
                self._remember_metadata(entries)
                return {"playlists": [], "tracks": [track_metadata(item) for item in entries],
                        "next": page + 1 if more else None}
            except self.errors:
                raise MusicError(502, "yandex_search_failed") from None

    def search_artist_track(self, query):
        name = normalize(query)
        with self.lock:
            try:
                client = self._client()
                spelling = artist_search_spelling(query)
                artists = {}
                for term in (query, spelling) if spelling else (query,):
                    result = client.search(term, nocorrect=True, type_="artist", page=0, timeout=8)
                    found = result.artists if result is not None else None
                    entries = (found.results or []) if found is not None else []
                    for item in entries:
                        if item.id is not None and item.name:
                            rank = artist_match_rank(name, item.name)
                            if rank is not None:
                                key = str(item.id)
                                artists[key] = min(rank, artists.get(key, rank))
                    if 0 in artists.values():
                        break
                if not artists:
                    return "missing", None
                best = min(artists.values())
                matches = [artist_id for artist_id, rank in artists.items() if rank == best]
                if len(matches) != 1:
                    return "ambiguous", None
                artist_id = matches[0]
                listing = client.artists_tracks(artist_id, page=0, page_size=20, timeout=8)
                tracks = listing.tracks if listing is not None else []
                track = next((item for item in tracks if item.available is not False and
                              any(str(artist.id) == artist_id for artist in item.artists)), None)
                if track is None:
                    return "missing", None
                self._remember_metadata((track,))
                return ("ready" if best == 0 else "suggestion"), track_metadata(track)
            except self.errors:
                raise MusicError(502, "yandex_search_failed") from None

    @staticmethod
    def _track_playback_metadata(track):
        milliseconds = track.duration_ms
        duration = (milliseconds + 999) // 1000 if milliseconds else 0
        return dict(track_metadata(track), duration_s=duration, cover_url=track_cover_url(track))

    def _remember_metadata(self, tracks):
        expires = time.monotonic() + PLAYBACK_METADATA_SECONDS
        with self.metadata_lock:
            for track in tracks:
                track_id = str(track.track_id)
                self.metadata[track_id] = expires, self._track_playback_metadata(track)
                self.metadata.move_to_end(track_id)
            while len(self.metadata) > PLAYBACK_METADATA_COUNT:
                self.metadata.popitem(last=False)

    def cached_playback_metadata(self, track_id):
        # Список уже содержит длительность и обложку, повторного запроса для этих песен нет.
        with self.metadata_lock:
            entry = self.metadata.get(track_id)
            if entry is not None and time.monotonic() < entry[0]:
                return dict(entry[1])
        return None

    def playback_metadata(self, track_id):
        metadata = self.cached_playback_metadata(track_id)
        if metadata is not None:
            return metadata
        with self.lock:
            try:
                tracks = self._client().tracks([track_id], timeout=8)
            except self.errors:
                raise MusicError(502, "yandex_track_unavailable") from None
            if not tracks:
                raise MusicError(404, "track_not_found")
            self._remember_metadata(tracks)
            return self._track_playback_metadata(tracks[0])

    def discard_warmed_stream(self):
        with self.lock:
            self.warmed_stream = None

    def warm_stream(self, track_id):
        # Каталог уже открыл клиента. Прогрев не обновляет токен и не сохраняет сеанс.
        if not isinstance(track_id, str) or not TRACK_ID.fullmatch(track_id) or not self.lock.acquire(blocking=False):
            return False
        try:
            if self.session is None or self.client is None:
                return False
            expiry = self.session["expires_at"]
            if expiry is not None and expiry <= time.time() + 30:
                return False
            cached = self.warmed_stream
            if cached and cached[0] == track_id and cached[1] > time.monotonic():
                return True
            self.warmed_stream = None
            try:
                track = self._resolve_stream(self.client, track_id, WARM_STREAM_REQUEST_TIMEOUT, warm=True)
            except (MusicError, TypeError, AttributeError, KeyError):
                return False
            self.warmed_stream = track_id, time.monotonic() + WARM_STREAM_SECONDS, track
            return True
        finally:
            self.lock.release()

    def _take_warmed_stream(self, track_id):
        cached, self.warmed_stream = self.warmed_stream, None
        if cached and cached[0] == track_id and cached[1] > time.monotonic():
            return cached[2]
        return None

    def take_warmed_stream(self, track_id):
        with self.lock:
            return self._take_warmed_stream(track_id)

    def stream(self, track_id):
        if not isinstance(track_id, str) or not TRACK_ID.fullmatch(track_id):
            raise MusicError(400, "invalid_track_id")
        with self.lock:
            try:
                client = self._client()
            except self.errors:
                raise MusicError(502, "yandex_stream_failed") from None
            return self._take_warmed_stream(track_id) or self._resolve_stream(client, track_id, 8)

    def _resolve_stream(self, client, track_id, timeout, *, warm=False):
        try:
            tracks = client.tracks([track_id], timeout=timeout)
            if not tracks:
                raise MusicError(404, "track_not_found")
            track = tracks[0]
            variants = sorted((item for item in track.get_download_info(timeout=timeout)
                               if item.codec == "mp3" and item.preview is False),
                              key=lambda item: abs(item.bitrate_in_kbps - 192))
            # Необязательная подготовка пробует только предпочтительный вариант.
            for variant in variants[:1] if warm else variants:
                url = variant.get_direct_link(timeout=timeout)
                if not isinstance(url, str):
                    continue
                needs_relay = len(url) > DEVICE_MP3_URL_LIMIT
                if (yandex_mp3_url(url) if needs_relay else https_url(url, DEVICE_MP3_URL_LIMIT)):
                    metadata = track_metadata(track)
                    milliseconds = getattr(track, "duration_ms", None)
                    duration = (milliseconds + 999) // 1000 if type(milliseconds) is int and milliseconds > 0 else None
                    return {"url": url, "title": metadata["title"], "artist": metadata["artist"],
                            "duration_s": duration,
                            "cover_url": track_cover_url(track), "yandex_mp3_relay": needs_relay}
            raise MusicError(409, "full_mp3_not_available")
        except self.errors:
            raise MusicError(502, "yandex_stream_failed") from None
