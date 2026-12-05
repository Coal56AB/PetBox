from contextlib import contextmanager
from http.client import HTTPConnection, HTTPResponse
import importlib.util
import io
import json
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from urllib.parse import quote

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from music_portal import MusicPortal, basic
from music_cover import fetch_cover
from music_vk import track_cover_url as vk_cover_url
from music_yandex import YandexMusic


class Client:
    def __init__(self):
        self.ready = False
        self.code_requests = 0
        self.polls = 0
        self.variant_requests = []
        self.session = None
        self.preview = True
        self.cover_uri = None

    def factory(self, token=None):
        self.session = token
        return self

    def request_device_code(self, **args):
        assert args["client_id"] == "test-client"
        self.code_requests += 1
        return SimpleNamespace(verification_url="https://ya.ru/device", user_code="ABC123",
                               device_code="private-device-code", interval=1, expires_in=180)

    def poll_device_token(self, code, client_id, secret):
        assert (code, client_id, secret) == ("private-device-code", "test-client", "test-secret")
        self.polls += 1
        if self.ready:
            return SimpleNamespace(access_token="private-oauth-token", refresh_token="refresh-private", expires_in=3600)
        return None

    def init(self, **_):
        if self.session not in ("private-oauth-token", "own-valid-music-oauth-token"):
            raise OSError("unauthorized")
        self.me = SimpleNamespace(account=SimpleNamespace(login="owner-music"))
        return self

    def users_playlists_list(self, **_):
        return [SimpleNamespace(kind=42, title="Моя музыка")]

    def users_likes_tracks(self, **_):
        return SimpleNamespace(tracks=[SimpleNamespace(track_id="17:3", track=None),
                                       SimpleNamespace(track_id="18:3", track=None)])

    def users_playlists(self, playlist, **_):
        assert playlist == "42"
        return SimpleNamespace(tracks=[SimpleNamespace(track_id="18:3", track=None)])

    def search(self, text, type_, page, **_):
        assert type_ == "track"
        if text != "Зимнее солнце" or page > 1:
            return SimpleNamespace(tracks=None)
        tracks = self.tracks([f"{91 + page}:17"])
        return SimpleNamespace(tracks=SimpleNamespace(results=tracks, per_page=1, total=2))

    def tracks(self, ids, **_):
        return [SimpleNamespace(track_id=id_, title="Зимнее солнце", artists=[SimpleNamespace(name="Артист")],
                                duration_ms=184400, cover_uri=self.cover_uri,
                                get_download_info=self.download_info) for id_ in ids]

    def download_info(self, **_):
        def direct(variant):
            self.variant_requests.append(variant)
            return "https://cdn.example/track.mp3"

        return [SimpleNamespace(codec="mp3", preview=True, bitrate_in_kbps=128,
                                get_direct_link=lambda **_: direct("preview")),
                SimpleNamespace(codec="aac", preview=False, bitrate_in_kbps=192,
                                get_direct_link=lambda **_: direct("aac")),
                SimpleNamespace(codec="mp3", preview=self.preview, bitrate_in_kbps=192,
                                get_direct_link=lambda **_: direct("full"))]


@contextmanager
def portal(provider):
    with MusicPortal(("127.0.0.1", 0), provider, "o" * 32, "d" * 32) as server:
        worker = Thread(target=server.serve_forever)
        worker.start()
        try:
            yield server
        finally:
            server.shutdown()
            worker.join()


class MusicPortalTest(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "state.json"
        self.client = Client()
        self.provider = self.make_provider()

    def make_provider(self):
        return YandexMusic(self.path, "test-client", "test-secret", self.client.factory)

    def request(self, server, path, body=None, auth="owner", media="application/json"):
        headers = {}
        if auth == "owner":
            headers["Authorization"] = basic("owner", "o" * 32).decode()
        elif auth == "device":
            headers["Authorization"] = basic("petbox", "d" * 32).decode()
        if body is not None:
            headers["Content-Type"] = media
        conn = HTTPConnection("127.0.0.1", server.server_port, timeout=5)
        try:
            conn.request("GET" if body is None else "POST", path,
                         None if body is None else json.dumps(body).encode(), headers)
            response = conn.getresponse()
            data = response.read()
            value = json.loads(data) if data and response.headers.get_content_type() == "application/json" else data
            return response.status, value
        finally:
            conn.close()

    def connect(self, server):
        code = self.request(server, "/api/yandex/login", {})
        self.assertEqual(code[0], 200)
        self.assertEqual(code[1]["user_code"], "ABC123")
        self.assertNotIn("device_code", code[1])
        again = self.request(server, "/api/yandex/login", {})
        self.assertEqual(again[1]["state"], "pending")
        self.assertEqual(self.client.code_requests, 1)
        self.assertEqual(self.client.polls, 0)
        self.provider.next_poll = 0
        self.assertEqual(self.request(server, "/api/yandex/status")[1]["state"], "pending")
        self.client.ready = True
        self.provider.next_poll = 0
        self.assertEqual(self.request(server, "/api/yandex/status"), (200, {"state": "connected", "account": "owner-music"}))

    def test_owner_oauth_library_queue_and_device_get(self):
        with portal(self.provider) as server:
            self.assertEqual(self.request(server, "/api/yandex/library")[0], 401)
            self.assertEqual(self.request(server, "/")[0], 200)
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)
            self.connect(server)
            self.assertEqual(self.make_provider().status()["state"], "connected")
            page = self.request(server, "/api/yandex/library?limit=1")[1]
            self.assertEqual((page["tracks"][0]["id"], page["next"]), ("17:3", 1))
            page = self.request(server, "/api/yandex/library?playlist=42")[1]
            self.assertEqual(page["tracks"][0]["id"], "18:3")
            self.assertEqual(self.request(server, "/api/yandex/play", {"id": "17:3"})[0], 409)
            self.assertEqual(self.client.variant_requests, [])
            self.client.preview = False
            status, queued = self.request(server, "/api/yandex/play", {"id": "17:3"})
            self.assertEqual(status, 200)
            self.assertNotIn("url", queued)
            self.assertEqual(self.client.variant_requests, ["full"])
            status, selection = self.request(server, "/device/selection?after=0", auth="device")
            self.assertEqual((status, selection),
                             (200, dict(queued, url="https://cdn.example/track.mp3", duration_s=185)))
            self.assertEqual(self.request(server, f"/device/selection?after={selection['revision']}", auth="device")[0], 204)
            self.assertEqual(self.request(server, "/api/yandex/disconnect", {})[0], 204)
            self.assertFalse(self.path.exists())
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)

    def test_owner_searches_catalog_and_plays_result_outside_library(self):
        with portal(self.provider) as server:
            search = "/api/yandex/search?q=" + quote("Зимнее солнце")
            self.assertEqual(self.request(server, search)[0], 401)
            self.connect(server)
            self.assertEqual(self.request(server, search, auth="device")[0], 401)
            self.assertEqual(self.request(server, search + "&page=-1")[0], 400)
            status, first = self.request(server, search)
            self.assertEqual((status, first["tracks"][0]["id"], first["next"]), (200, "91:17", 1))
            status, second = self.request(server, search + "&page=1")
            self.assertEqual((status, second["tracks"][0]["id"], second["next"]), (200, "92:17", None))
            self.assertEqual(self.request(server, "/api/yandex/search?q=absent")[1]["tracks"], [])
            self.client.preview = False
            status, queued = self.request(server, "/api/yandex/play", {"id": second["tracks"][0]["id"]})
            self.assertEqual(status, 200)
            self.assertNotIn("url", queued)
            self.assertEqual(self.request(server, "/device/selection", auth="device"),
                             (200, dict(queued, url="https://cdn.example/track.mp3", duration_s=185)))

    def test_scope_and_expiration(self):
        with portal(self.provider) as server:
            self.assertEqual(self.request(server, "/api/yandex/login", {}, auth="device")[0], 401)
            self.assertEqual(self.request(server, "/api/yandex/login", {}, media="text/plain")[0], 400)
            self.assertEqual(self.request(server, "/device/selection")[0], 401)
            self.assertEqual(self.request(server, "/device/selection?after=1&after=2", auth="device")[0], 400)
            with server.lock:
                server.selection = {"url": "secret"}
                server.revision = 8
                server.expires = time.monotonic() - 1
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)

    def test_device_cover_is_private_and_bound_to_selection(self):
        source = "https://avatars.yandex.net/get-music-content/42/200x200"
        image = b"\x00\xf8" * (96 * 96)
        with portal(self.provider) as server, patch("music_portal.fetch_cover", return_value=image) as load:
            self.connect(server)
            self.client.preview = False
            self.client.cover_uri = "avatars.yandex.net/get-music-content/42/%%"
            status, queued = self.request(server, "/api/yandex/play", {"id": "17:3"})
            self.assertEqual(status, 200)
            path = f"/device/cover?revision={queued['revision']}"
            status, selection = self.request(server, "/device/selection", auth="device")
            self.assertEqual(status, 200)
            self.assertTrue(selection["has_cover"])
            self.assertNotIn("cover_url", selection)
            load.assert_not_called()
            self.assertEqual(self.request(server, path)[0], 401)
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            load.assert_called_once_with(source)
            load.return_value = None
            status, queued = self.request(server, "/api/yandex/play", {"id": "18:3"})
            self.assertEqual(status, 200)
            self.assertEqual(self.request(server, path, auth="device")[0], 404)
            path = f"/device/cover?revision={queued['revision']}"
            self.assertEqual(self.request(server, path, auth="device")[0], 404)
            self.assertEqual(self.request(server, path, auth="device")[0], 404)
            self.assertEqual(load.call_count, 2)

    def test_vk_only_uses_track_and_album_art(self):
        cdn = "https://sun9-1.vkuserphoto.ru/impg/album.jpg"
        self.assertEqual(vk_cover_url({"album": {"thumb": {"photo_300": cdn}}}), cdn)
        self.assertEqual(vk_cover_url({"coverUrl": cdn + "?a=1&amp;b=2"}), cdn + "?a=1&b=2")
        self.assertIsNone(vk_cover_url({"artist": {"photo_300": cdn}}))
        self.assertIsNone(vk_cover_url({"coverUrl": "https://vkuserphoto.ru.example.org/album.jpg"}))

    def wait_for_selection(self, server, after=0):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            status, selection = self.request(server, f"/device/selection?after={after}", auth="device")
            if status == 200:
                return selection
            time.sleep(0.01)
        self.fail("device selection was not published")

    def test_device_library_and_play_commands(self):
        with portal(self.provider) as server:
            self.connect(server)
            self.client.preview = False
            tracks = "/device/tracks?first=1"
            play = "/device/play"
            self.assertEqual(self.request(server, tracks)[0], 401)
            self.assertEqual(self.request(server, play, {"index": 1})[0], 401)
            self.assertEqual(self.request(server, play, {"index": True}, auth="device")[0], 400)
            self.assertEqual(self.request(server, play, {"step": 2}, auth="device")[0], 400)
            self.assertEqual(self.request(server, tracks, auth="device"),
                             (200, {"first": 1, "total": 2, "selected": 0,
                                    "titles": ["Артист - Зимнее солнце"] * 2}))
            self.assertEqual(self.request(server, "/device/tracks?first=3", auth="device"),
                             (200, {"first": 3, "total": 2, "selected": 0, "titles": []}))

            started, release = Event(), Event()
            provider_stream = self.provider.stream

            def slow_stream(track_id):
                started.set()
                if not release.wait(2):
                    raise OSError("test stream was not released")
                return provider_stream(track_id)

            with patch.object(self.provider, "stream", side_effect=slow_stream):
                try:
                    self.assertEqual(self.request(server, play, {"index": 1}, auth="device")[0], 202)
                    self.assertTrue(started.wait(1))
                    self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)
                    self.assertEqual(self.request(server, play, {"step": 1}, auth="device")[0], 409)
                finally:
                    release.set()
                first = self.wait_for_selection(server)
            self.assertNotIn("preserve_state", first)
            self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 1)

            self.assertEqual(self.request(server, play, {"step": 1}, auth="device")[0], 202)
            second = self.wait_for_selection(server, first["revision"])
            self.assertTrue(second["preserve_state"])
            self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 2)

            with server.lock:
                server.expires = time.monotonic() - 1
            self.assertEqual(self.request(server, play, {"step": 0}, auth="device")[0], 202)
            restarted = self.wait_for_selection(server, second["revision"])
            self.assertTrue(restarted["preserve_state"])
            self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 2)

            self.assertEqual(self.request(server, play, {"step": 1}, auth="device")[0], 202)
            wrapped = self.wait_for_selection(server, restarted["revision"])
            self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 1)
            self.assertEqual(self.request(server, play, {"step": -1}, auth="device")[0], 202)
            self.wait_for_selection(server, wrapped["revision"])
            self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 2)

            for step, index in ((1, 1), (-1, 2)):
                browser = self.request(server, "/api/yandex/play", {"id": "91:17"})[1]
                self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 0)
                self.assertEqual(self.request(server, play, {"step": step}, auth="device")[0], 202)
                self.wait_for_selection(server, browser["revision"])
                self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], index)

    def test_device_seeks_only_seekable_selection(self):
        with portal(self.provider) as server:
            self.connect(server)
            self.client.preview = False
            play = "/device/play"
            self.assertEqual(self.request(server, play, {"seek": 25})[0], 401)
            for value in (True, -1, 1.5, 0x100000000):
                self.assertEqual(self.request(server, play, {"seek": value}, auth="device")[0], 400)
            self.assertEqual(self.request(server, play, {"seek": 25}, auth="device")[0], 409)
            self.assertEqual(self.request(server, "/api/yandex/play", {"id": "17:3"})[0], 200)
            self.assertEqual(self.request(server, play, {"seek": 25}, auth="device")[0], 409)

            track = dict(self.provider.stream("17:3"), seekable=True)
            with patch.object(server, "_resolve_track", return_value=track):
                first = self.request(server, "/api/yandex/play", {"id": "17:3"})[1]
            selection = self.request(server, "/device/selection", auth="device")[1]
            self.assertTrue(selection["seekable"])
            self.assertNotIn("position_s", selection)

            started, release = Event(), Event()

            def slow_seek(track_id, provider, position_s):
                self.assertEqual((track_id, provider, position_s), ("17:3", "yandex", 1000))
                started.set()
                if not release.wait(2):
                    raise OSError("test seek was not released")
                return dict(track, position_s=184)

            with patch.object(server, "_seek_track", side_effect=slow_seek):
                try:
                    self.assertEqual(self.request(server, play, {"seek": 1000}, auth="device")[0], 202)
                    self.assertTrue(started.wait(1))
                    self.assertEqual(self.request(server, f"/device/selection?after={first['revision']}",
                                                  auth="device")[0], 204)
                finally:
                    release.set()
                sought = self.wait_for_selection(server, first["revision"])
            self.assertEqual(sought["position_s"], 184)
            self.assertTrue(sought["preserve_state"])
            self.assertTrue(sought["seekable"])
            self.assertEqual(self.request(server, "/device/tracks", auth="device")[1]["selected"], 1)

    @unittest.skipUnless(importlib.util.find_spec("PIL"), "Pillow unavailable")
    def test_cover_is_square_little_endian_rgb565(self):
        from PIL import Image

        source = io.BytesIO()
        Image.new("RGB", (192, 96), (255, 0, 0)).save(source, format="PNG")
        url = "https://avatars.yandex.net/get-music-content/42/200x200"
        result = fetch_cover(url, opener=lambda *_args, **_kwargs: io.BytesIO(source.getvalue()))
        self.assertEqual(result, b"\x00\xf8" * (96 * 96))

    def test_rejected_post_returns_status_when_body_arrives_after_headers(self):
        with portal(self.provider) as server:
            for user, key, expected in (("petbox", "d" * 32, 401), ("owner", "o" * 32, 400)):
                with self.subTest(user=user), socket.create_connection(server.server_address, timeout=2) as link:
                    link.sendall(b"POST /api/yandex/login HTTP/1.1\r\nHost: localhost\r\n"
                                 b"Content-Type: text/plain\r\nContent-Length: 2\r\nAuthorization: " +
                                 basic(user, key) + b"\r\n\r\n")
                    response = HTTPResponse(link)
                    response.begin()
                    self.assertEqual(response.status, expected)
                    link.sendall(b"{}")
                    response.read()

    def test_owner_token_import_without_refresh_credentials(self):
        self.provider.client_id = self.provider.client_secret = None
        with portal(self.provider) as server:
            self.assertEqual(self.request(server, "/api/yandex/login", {})[0], 503)
            self.assertEqual(self.request(server, "/api/yandex/import", {"token": "short"})[0], 400)
            self.assertEqual(self.request(server, "/api/yandex/import", {"token": "nevervalid-music-oauth-token"})[0], 401)
            self.assertFalse(self.path.exists())
            body = {"token": "own-valid-music-oauth-token"}
            self.assertEqual(self.request(server, "/api/yandex/import", body, auth="device")[0], 401)
            status, account = self.request(server, "/api/yandex/import", body)
            self.assertEqual((status, account), (200, {"state": "connected", "account": "owner-music"}))
            self.assertIsNone(self.provider.session["refresh_token"])
            self.assertEqual(self.make_provider().status(), account)
            self.assertEqual(self.request(server, "/api/yandex/library")[0], 200)
            self.assertEqual(self.request(server, "/api/yandex/import", {"token": "invalid-music-oauth-token"})[0], 401)
            self.assertEqual(self.make_provider().status(), account)


if __name__ == "__main__":
    unittest.main()
