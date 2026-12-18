"""Подключение аккаунта VK, каталог и разрешение аудиопотока."""

import json
from html import unescape
import re
import threading
from urllib.parse import parse_qsl, urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

from music_cover import cover_url
from music_yandex import MusicError, https_url, write_session


TRACK_ID = re.compile(r"-?[1-9][0-9]{0,18}_[1-9][0-9]{0,18}")
ACCESS_TOKEN = re.compile(r"[A-Za-z0-9._~-]{20,800}")
MAX_RESPONSE = 2 * 1024 * 1024


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *_args, **_kwargs):
        return None


class VKMusicRedirect(HTTPRedirectHandler):
    def http_error_308(self, req, fp, code, msg, headers):
        return self.http_error_302(req, fp, 307, msg, headers)

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not media_url(newurl, web_mp3=True):
            raise MusicError(502, "vk_track_unavailable")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def open_vk_mp3(url, byte_range=None):
    if not media_url(url, web_mp3=True):
        raise MusicError(502, "vk_track_unavailable")
    headers = {"Range": byte_range} if byte_range else {}
    return build_opener(VKMusicRedirect()).open(Request(url, headers=headers), timeout=8)


def media_url(url, *, web_mp3=False):
    if not https_url(url, 2048):
        return False
    try:
        parts = urlsplit(url)
        names = {key.casefold() for key, _ in parse_qsl(parts.query)}
        known_cdn = parts.hostname.endswith(".vkuseraudio.ru")
        if web_mp3 and parts.path == "/" and re.fullmatch(r"vd[0-9]+\.okcdn\.ru", parts.hostname):
            known_cdn = {"sig", "expires", "id"} <= names and len(url) <= 511
        return (parts.port in (None, 443) and known_cdn and
                not names.intersection({"access_token", "oauth_token"}))
    except ValueError:
        return False


def track_metadata(track):
    return {"id": f'{track["owner_id"]}_{track["id"]}',
            "title": track.get("title") or "Без названия", "artist": track.get("artist") or ""}


def track_cover_url(track):
    for key in ("cover_url", "coverUrl"):
        value = track.get(key)
        if isinstance(value, str) and cover_url(unescape(value)):
            return unescape(value)
    album = track.get("album")
    for thumb in (album.get("thumb") if isinstance(album, dict) else None, track.get("thumb")):
        if isinstance(thumb, dict):
            for key in ("photo_300", "photo_270", "photo_600", "photo_135", "photo_120", "photo_68"):
                value = thumb.get(key)
                image = cover_url(unescape(value)) if isinstance(value, str) else None
                if image:
                    return image
    return None


class VKMusic:
    def __init__(self, path, opener=None):
        self.path = path
        self.opener = opener or build_opener(NoRedirect()).open
        self.lock = threading.Lock()
        try:
            self.session = json.loads(path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            self.session = None

    def _api(self, method, token, **fields):
        request = Request("https://api.vk.com/method/" + method,
                          urlencode(dict(fields, v="5.131", access_token=token)).encode("ascii"))
        try:
            with self.opener(request, timeout=8) as response:
                body = response.read(MAX_RESPONSE + 1)
                if len(body) > MAX_RESPONSE:
                    raise ValueError
                result = json.loads(body)
            if "response" in result:
                return result["response"]
            if result.get("error", {}).get("error_code") in (5, 7, 15, 27, 28, 201):
                raise MusicError(401, "vk_access_denied")
        except (OSError, ValueError, TypeError, AttributeError):
            raise MusicError(502, "vk_connection_failed") from None
        raise MusicError(502, "vk_request_failed")

    def _session(self):
        with self.lock:
            if self.session is None:
                raise MusicError(401, "vk_login_required")
            return self.session

    def import_token(self, token):
        if not isinstance(token, str) or not ACCESS_TOKEN.fullmatch(token):
            raise MusicError(400, "invalid_vk_token")
        with self.lock:
            # Проверка доступа к аудио предшествует сохранению сессии.
            self._api("audio.get", token, count=1)
            users = self._api("users.get", token)
            if not isinstance(users, list) or not users or type(users[0].get("id")) is not int:
                raise MusicError(502, "vk_request_failed")
            user = users[0]
            account = " ".join(str(user.get(key, "")) for key in ("first_name", "last_name")).strip()
            session = {"token": token, "owner": user["id"], "account": account or str(user["id"])}
            write_session(self.path, session)
            self.session = session
            return {"state": "connected", "account": session["account"]}

    def status(self):
        with self.lock:
            if self.session is None:
                return {"state": "disconnected"}
            return {"state": "connected", "account": self.session["account"]}

    def disconnect(self):
        with self.lock:
            self.path.unlink(missing_ok=True)
            self.session = None

    def library(self, playlist, offset, limit, query=None):
        session = self._session()
        token = session["token"]
        owner = session["owner"]
        limit = max(1, limit)
        if query:
            page = self._api("audio.search", token, q=query, offset=offset, count=limit)
        else:
            fields = {"owner_id": owner, "count": limit, "offset": offset}
            if playlist:
                if not re.fullmatch(r"[1-9][0-9]{0,18}", playlist):
                    raise MusicError(400, "invalid_query")
                fields["album_id"] = playlist
            page = self._api("audio.get", token, **fields)
        lists = []
        if not playlist and not offset and not query:
            try:
                playlists = self._api("audio.getPlaylists", token, owner_id=owner, count=100)
                lists = [{"id": str(item["id"]), "title": item["title"]} for item in playlists["items"]
                         if item.get("owner_id") == owner and type(item.get("id")) is int and item["id"] > 0]
            except MusicError:
                # Токен может давать доступ только к списку аудиозаписей.
                pass
        count = len(page["items"])
        tracks = [track_metadata(item) for item in page["items"] if not item.get("is_restricted")]
        return {"playlists": lists, "tracks": tracks,
                "next": offset + count if count and offset + count < page["count"] else None}

    def stream(self, track_id):
        if not isinstance(track_id, str) or not TRACK_ID.fullmatch(track_id):
            raise MusicError(400, "invalid_track")
        session = self._session()
        page = self._api("audio.getById", session["token"], audios=track_id)
        if isinstance(page, dict):
            page = page.get("items")
        if not isinstance(page, list) or len(page) != 1 or track_metadata(page[0])["id"] != track_id:
            raise MusicError(404, "vk_track_unavailable")
        track = page[0]
        url = track.get("url")
        if track.get("is_restricted") or not media_url(url) or session["token"] in url:
            raise MusicError(404, "vk_track_unavailable")
        path = urlsplit(url).path.lower()
        metadata = dict(track_metadata(track), url=url, duration_s=track.get("duration"),
                        cover_url=track_cover_url(track))
        if path.endswith(".mp3") and len(url) <= 511:
            return metadata
        if path.endswith(".m3u8"):
            return dict(metadata, hls=True)
        raise MusicError(404, "vk_track_unavailable")
