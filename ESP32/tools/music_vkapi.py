"""Подключение музыкального портала к локальной службе VKAPI."""

import json
import re
import threading
from urllib.error import HTTPError
from urllib.parse import urlencode, urlsplit
from urllib.request import ProxyHandler, Request, build_opener

from music_vk import MAX_RESPONSE, NoRedirect, TRACK_ID, media_url
from music_yandex import MusicError, https_url


class VKAPI:
    def __init__(self, origin, token, opener=None):
        try:
            address = urlsplit(origin)
            valid = (address.scheme == "http" and address.hostname in {"127.0.0.1", "::1"} and
                     address.port and address.netloc in {f"127.0.0.1:{address.port}", f"[::1]:{address.port}"} and
                     address.path in {"", "/"} and not address.query and not address.fragment)
        except ValueError:
            valid = False
        if not valid or not re.fullmatch(r"[A-Za-z0-9._~-]{32,128}", token or ""):
            raise ValueError("VKAPI requires an HTTP loopback origin with a port and a 32–128 character token")
        self.origin = origin.rstrip("/")
        self.authorization = "Bearer " + token
        self.opener = opener or build_opener(ProxyHandler({}), NoRedirect()).open
        self.lock = threading.Lock()
        self.session = None

    def _request(self, path, *, post=False, payload=None, **query):
        url = self.origin + path
        if query:
            url += "?" + urlencode(query)
        headers = {"Authorization": self.authorization}
        body = b"" if post else None
        if payload is not None:
            headers["Content-Type"] = "application/json"
            body = json.dumps(payload).encode("ascii")
        request = Request(url, body, headers=headers)
        try:
            with self.opener(request, timeout=8) as response:
                body = response.read(MAX_RESPONSE + 1)
            if len(body) > MAX_RESPONSE:
                raise ValueError
            result = json.loads(body)
            if not isinstance(result, dict):
                raise ValueError
        except HTTPError as error:
            error.close()
            status = error.code if error.code in {400, 401, 404, 409, 429, 503} else 502
            raise MusicError(status, "vk_request_failed") from None
        except (OSError, ValueError):
            raise MusicError(502, "vk_connection_failed") from None
        return result

    def _login(self, path, post=False, payload=None):
        with self.lock:
            result = self._request(path, post=post, payload=payload)
            state = result.get("state")
            if state == "pending":
                url, expires = result.get("verification_url"), result.get("expires_in")
                if https_url(url, 511) and type(expires) is int and 0 <= expires <= 900:
                    return {"state": "pending", "verification_url": url, "user_code": "", "expires_in": expires}
            elif state in ("code_required", "code_submitted"):
                expires = result.get("expires_in")
                if type(expires) is int and 1 <= expires <= 900:
                    return {"state": state, "expires_in": expires,
                            "incorrect_code": result.get("incorrect_code") is True}
            elif state in ("connected", "disconnected", "expired", "failed", "loading"):
                if state != "loading":
                    self.session = state == "connected"
                if self.session and isinstance(result.get("account"), str):
                    return {"state": state, "account": result["account"]}
                return {"state": state}
            raise MusicError(502, "vk_connection_failed")

    def begin_login(self):
        return self._login("/login/start", post=True)

    def status(self):
        return self._login("/login/status")

    def cancel_login(self):
        return self._login("/login/cancel", post=True)

    def submit_code(self, code):
        return self._login("/login/code", post=True, payload={"code": code})

    def disconnect(self):
        if self._login("/logout", post=True)["state"] != "disconnected":
            raise MusicError(502, "vk_connection_failed")

    def import_token(self, _token):
        raise MusicError(405, "vk_token_import_unavailable")

    def library(self, playlist, offset, limit, query=None):
        args = {"offset": offset, "limit": limit}
        if playlist:
            args["playlist"] = playlist
        if query:
            args["query"] = query
        result = self._request("/library", **args)
        tracks, playlists, next_offset = (result.get(key) for key in ("tracks", "playlists", "next"))
        if (not self._valid_rows(tracks, ("id", "title", "artist")) or
                not self._valid_rows(playlists, ("id", "title")) or
                (next_offset is not None and (type(next_offset) is not int or next_offset <= offset))):
            raise MusicError(502, "vk_request_failed")
        return {"tracks": tracks, "playlists": playlists, "next": next_offset}

    @staticmethod
    def _valid_rows(rows, fields):
        return isinstance(rows, list) and all(
            isinstance(row, dict) and all(isinstance(row.get(field), str) for field in fields) for row in rows
        )

    def stream(self, track_id):
        if not isinstance(track_id, str) or not TRACK_ID.fullmatch(track_id):
            raise MusicError(400, "invalid_track")
        track = self._request("/stream", track_id=track_id)
        url = track.get("url")
        explicit_mp3 = track.get("hls") is False
        if (not self._valid_rows([track], ("id", "title", "artist")) or track["id"] != track_id or
                not media_url(url, web_mp3=explicit_mp3)):
            raise MusicError(404, "vk_track_unavailable")
        path = urlsplit(url).path.lower()
        if (path.endswith(".mp3") or (path == "/" and explicit_mp3)) and len(url) <= 511:
            return {key: value for key, value in track.items() if key != "hls"}
        if path.endswith(".m3u8"):
            return dict(track, hls=True)
        raise MusicError(404, "vk_track_unavailable")
