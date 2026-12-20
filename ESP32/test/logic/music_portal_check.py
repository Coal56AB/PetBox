from contextlib import contextmanager
from email.message import Message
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
from unittest.mock import Mock, patch
from urllib.parse import quote
from urllib.request import Request

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from music_portal import MusicPortal, basic
from music_assistant_login import MusicAssistantYandex
from music_cover import fetch_cover
from music_vk import VKMusic, track_cover_url as vk_cover_url
from music_yandex import MusicError, YandexMusic, YandexMusicRedirect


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
        if type_ == "artist":
            return SimpleNamespace(artists=None)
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
def portal(provider, last_yandex_path=None, **options):
    with MusicPortal(("127.0.0.1", 0), provider, "o" * 32, "d" * 32,
                     last_yandex_path=last_yandex_path, **options) as server:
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

    def test_long_yandex_mp3_uses_the_yandex_relay(self):
        source = "https://api.music.yandex.net/get-mp3?signature=" + "a" * 1024
        audio = b"\xff\xfb\xb0\x64" + b"\x00" * 64
        relay = SimpleNamespace(origin="https://music.example", seek_yandex_stream=Mock())
        with portal(self.provider, vk_relay=relay) as server:
            self.connect(server)
            track = {"url": source, "title": "Track", "artist": "Artist", "duration_s": 185,
                     "yandex_mp3_relay": True}
            endpoint = "/device/selection?provider=yandex"
            with patch.object(self.provider, "stream", return_value=track):
                server.select("17:3")
                status, selection = self.request(server, endpoint, auth="device")
                self.assertEqual(status, 200)
                self.assertTrue(selection["seekable"])
                path = selection["url"].removeprefix(relay.origin)
                self.assertTrue(path.startswith("/device/yandex-audio/"))
                self.assertLess(len(selection["url"]), 128)
                self.assertEqual(self.request(server, path.replace("yandex-audio", "vk-audio"), auth=None)[0], 404)
                with patch("music_portal.open_yandex_mp3", return_value=io.BytesIO(audio)) as open_stream:
                    self.assertEqual(self.request(server, path, auth=None), (200, audio))
                    open_stream.assert_called_once_with(source)

                status, _ = self.request(server, "/device/play", {"provider": "yandex", "seek": 999}, auth="device")
                self.assertEqual(status, 202)
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    status, sought = self.request(server, f"{endpoint}&after={selection['revision']}", auth="device")
                    if status == 200 and sought.get("position_s") is not None:
                        break
                    time.sleep(0.01)
                self.assertEqual((status, sought["position_s"], sought["preserve_state"]), (200, 184, True))
                relay.seek_yandex_stream.return_value = io.BytesIO(audio)
                self.assertEqual(self.request(server, sought["url"].removeprefix(relay.origin), auth=None),
                                 (200, audio))
                relay.seek_yandex_stream.assert_called_once_with(source, 184)
                self.assertEqual(self.request(server, path, auth=None)[0], 404)

    def test_yandex_cdn_redirect_keeps_get_and_rejects_foreign_host(self):
        redirect = YandexMusicRedirect()
        redirect.parent = SimpleNamespace(open=Mock(return_value="audio"))
        request = Request("https://api.music.yandex.net/get-mp3", headers={"Range": "bytes=500-"})
        request.timeout = 8
        headers = Message()
        link = "https://strm-test.strm.yandex.net/track"
        headers["Location"] = link
        self.assertEqual(redirect.http_error_308(request, io.BytesIO(), 308, "Permanent Redirect", headers), "audio")
        request = redirect.parent.open.call_args.args[0]
        self.assertEqual((request.full_url, request.get_method()), (link, "GET"))
        self.assertEqual(request.get_header("Range"), "bytes=500-")
        headers.replace_header("Location", "https://strm.yandex.net.example/track")
        with self.assertRaises(MusicError):
            redirect.http_error_308(request, io.BytesIO(), 308, "Permanent Redirect", headers)

    def test_playback_metadata_reuses_loaded_catalog(self):
        with portal(self.provider) as server:
            self.connect(server)
            self.provider.library(limit=1)
            with patch.object(self.client, "tracks", wraps=self.client.tracks) as query:
                self.assertEqual(self.provider.playback_metadata("17:3")["duration_s"], 185)
                query.assert_not_called()
                self.assertEqual(self.provider.playback_metadata("18:3")["duration_s"], 185)
                query.assert_called_once_with(["18:3"], timeout=8)
            self.provider.disconnect()
            with self.assertRaises(MusicError) as error:
                self.provider.playback_metadata("17:3")
            self.assertEqual(error.exception.status, 401)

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

    def test_device_service_login(self):
        begin = "/device/login"
        poll = begin + "?provider=yandex"
        vk = begin + "?provider=vk"
        body = {"provider": "yandex"}
        with portal(self.provider) as server:
            self.assertEqual(self.request(server, begin, body)[0], 401)
            self.assertEqual(self.request(server, poll, auth=None)[0], 401)
            self.assertEqual(self.request(server, begin, body | {"token": "ignored"}, auth="device")[0], 400)
            status, code = self.request(server, begin, body, auth="device")
            self.assertEqual(status, 200)
            self.assertEqual(code["state"], "pending")
            self.assertEqual(code["verification_url"], "https://ya.ru/device")
            self.assertEqual(code["user_code"], "ABC123")
            self.assertGreater(code["expires_in"], 0)
            self.assertEqual(set(code), {"state", "verification_url", "user_code", "expires_in"})
            self.assertEqual(self.request(server, begin, body, auth="device")[1]["state"], "pending")
            self.assertEqual(self.client.code_requests, 1)
            self.provider.deadline = 0
            self.assertEqual(self.request(server, poll, auth="device"), (200, {"state": "expired"}))
            self.assertEqual(self.request(server, begin, body, auth="device")[1]["state"], "pending")
            self.client.ready = True
            self.provider.next_poll = 0
            self.assertEqual(self.request(server, poll, auth="device"), (200, {"state": "connected"}))
            self.assertEqual(self.request(server, begin, body, auth="device"), (200, {"state": "connected"}))
            self.assertEqual(self.request(server, vk, auth="device"), (200, {"state": "unavailable"}))
            server.providers["vk"] = SimpleNamespace(status=lambda: {"state": "connected", "account": "owner-vk"})
            self.assertEqual(self.request(server, vk, auth="device"), (200, {"state": "connected"}))

    @unittest.skipUnless(importlib.util.find_spec("cryptography"), "optional Music Assistant dependency")
    def test_device_yandex_qr_imports_only_new_session_for_each_portal(self):
        from cryptography.fernet import Fernet

        instance = "yandex_music--fixture"
        fixture_path = Path(self.directory.name)
        first_settings, second_settings = (fixture_path / f"assistant-{name}.json" for name in ("first", "second"))
        first = MusicAssistantYandex(self.path, None, None, client_factory=self.client.factory,
            base_url="http://127.0.0.1:8095", bearer="first-key", settings_path=first_settings)
        second = MusicAssistantYandex(fixture_path / "second-session.json", None, None,
            client_factory=Client().factory, base_url="http://127.0.0.1:8096", bearer="second-key",
            settings_path=second_settings)
        key = Fernet.generate_key()

        def save_settings(path, token):
            envelope = Fernet(key).encrypt(token.encode()).decode()
            path.write_text(json.dumps({"encryption_key": key.decode(), "providers": {
                instance: {"domain": "yandex_music", "setup_data": {"token": "_encrypted_" + envelope}},
            }}), encoding="utf-8")

        def commands(flow_id, finished=False):
            def invoke(command, **args):
                if command == "config/providers":
                    return [{"domain": "yandex_music", "instance_id": instance}]
                if command == "config/providers/reconfigure":
                    self.assertEqual(args, {"instance_id": instance})
                    return {"flow_id": flow_id, "step_id": "user"}
                if command == "config/flows/abort":
                    self.assertEqual(args, {"flow_id": flow_id})
                    return {}
                if command == "config/flows/get" and finished:
                    return {"type": "done", "result": {"instance_id": instance}}
                self.assertEqual(command, "config/flows/submit")
                self.assertEqual(args, {"flow_id": flow_id, "values": {"method": "qr", "remember_session": True}})
                return {"type": "progress", "image": flow_id, "expires_at": time.time() + 180}
            return invoke

        first.login._command = commands("first", finished=True)
        second.login._command = commands("second")
        first.login.decode = second.login.decode = lambda image: "https://passport.yandex.ru/" + image
        token = "own-valid-music-oauth-token"
        save_settings(first_settings, "existing-first-token")
        save_settings(second_settings, token)
        begin, poll = "/device/login", "/device/login?provider=yandex"
        body = {"provider": "yandex"}
        with (portal(first) as first_server, portal(second) as second_server,
              patch("music_assistant_login.SAVE_SETTLE_SECONDS", 0)):
            status, state = self.request(first_server, begin, body, auth="device")
            self.assertEqual(status, 200)
            self.assertEqual(state["state"], "pending")
            self.assertEqual(state["verification_url"], "https://passport.yandex.ru/first")
            self.assertEqual(state["user_code"], "")
            self.assertEqual(self.request(second_server, poll, auth="device"), (200, {"state": "expired"}))
            self.assertEqual(self.request(first_server, poll, auth="device")[1]["state"], "pending")
            save_settings(first_settings, "existing-first-token")
            self.assertEqual(self.request(first_server, poll, auth="device")[1]["state"], "pending")
            self.assertFalse(self.path.exists())
            save_settings(first_settings, token)
            self.assertEqual(self.request(first_server, poll, auth="device"), (200, {"state": "connected"}))
            self.assertEqual(json.loads(self.path.read_text())["access_token"], token)
            self.assertEqual(self.request(second_server, begin, body, auth="device")[1]["verification_url"],
                             "https://passport.yandex.ru/second")
            self.assertEqual(self.request(second_server, "/device/logincancel", body, auth="device")[0], 204)
            self.assertEqual(self.request(second_server, poll, auth="device"), (200, {"state": "expired"}))
            self.assertFalse(second.path.exists())

    def test_device_disconnect_for_both_providers(self):
        vk_path = self.path.with_name("vk.json")
        vk_path.write_text(json.dumps({"token": "test-token", "owner": 42, "account": "owner-vk"}),
                           encoding="utf-8")
        last_track = self.path.with_suffix(".last-track")
        path = "/device/disconnect"
        yandex = {"provider": "yandex"}
        vk = {"provider": "vk"}
        with portal(self.provider, last_track) as server:
            server.providers["vk"] = VKMusic(vk_path)
            self.connect(server)
            self.client.preview = False
            self.assertEqual(self.request(server, "/api/yandex/play", {"id": "17:3"})[0], 200)
            self.assertTrue(last_track.exists())
            self.assertEqual(self.request(server, path, yandex, auth=None)[0], 401)
            self.assertEqual(self.request(server, path, yandex)[0], 401)
            self.assertEqual(self.request(server, path + "?provider=yandex", yandex, auth="device")[0], 400)
            self.assertEqual(self.request(server, path, {"provider": "all"}, auth="device")[0], 400)
            self.assertEqual(self.request(server, path + "?provider=yandex", auth="device")[0], 404)
            self.assertTrue(self.path.exists())

            disconnected = (200, {"state": "disconnected"})
            self.assertEqual(self.request(server, path, vk, auth="device"), disconnected)
            self.assertFalse(vk_path.exists())
            providers = "/device/providers"
            self.assertEqual(self.request(server, providers, auth="device"), (200, {"yandex": True, "vk": False}))
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 200)
            self.assertEqual(self.request(server, path, yandex, auth="device"), disconnected)
            self.assertFalse(self.path.exists())
            self.assertIsNone(json.loads(last_track.read_text(encoding="utf-8")))
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)
            self.assertEqual(self.request(server, path, yandex, auth="device"), disconnected)
            self.assertEqual(self.request(server, providers, auth="device"), (200, {"yandex": False, "vk": False}))

    def test_yandex_restores_track_after_restart_without_opening_stream(self):
        state = self.path.with_suffix(".last-track")
        endpoint = "/device/selection?provider=yandex"
        self.client.preview = False
        self.client.cover_uri = "avatars.yandex.net/get-music-content/42/%%"
        image = b"\x00\xf8" * (96 * 96)
        with portal(self.provider, state) as server:
            self.connect(server)
            status, picked = self.request(server, "/api/yandex/play", {"id": "17:3"})
            self.assertEqual(status, 200)
            server.expires = 0
            status, idle = self.request(server, endpoint, auth="device")
            self.assertEqual((status, idle["revision"]), (200, picked["revision"]))
            self.assertTrue(idle["remembered"])
            self.assertTrue(idle["has_cover"])
            self.assertNotIn("url", idle)
        self.client.variant_requests.clear()
        with portal(self.make_provider(), state) as server, patch("music_portal.fetch_cover", return_value=image) as load:
            self.assertEqual(self.request(server, endpoint, auth="device"), (200, idle))
            self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)
            cover = f"/device/cover?revision={idle['cover_revision']}"
            self.assertEqual(self.request(server, cover, auth="device"), (200, image))
            load.assert_called_once_with("https://avatars.yandex.net/get-music-content/42/200x200")
            self.assertEqual(self.client.variant_requests, [])
            status, _ = self.request(server, "/device/play", {"provider": "yandex", "step": 0}, auth="device")
            self.assertEqual(status, 202)
            active = self.wait_for_selection(server, after=picked["revision"])
            self.assertEqual(active["title"], idle["title"])
            self.assertEqual(active["url"], "https://cdn.example/track.mp3")
            self.assertEqual(self.client.variant_requests, ["full"])

    def test_startup_warm_uses_current_track_once_without_selecting(self):
        state = self.path.with_suffix(".last-track")
        endpoint = "/device/tracks?first=1&provider=yandex&warm=1"
        self.client.preview = False
        with portal(self.provider, state) as server:
            self.connect(server)
            self.assertEqual(self.request(server, endpoint, auth=None)[0], 401)
            initial = self.path.read_bytes()
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["warm_ready"]), (200, True))
            self.assertEqual(self.client.variant_requests, ["full"])
            self.assertEqual(server.revision, 0)
            self.assertIsNone(server.selection)
            self.assertFalse(state.exists())
            self.assertEqual(self.path.read_bytes(), initial)
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["warm_ready"]), (200, True))
            self.assertEqual(self.client.variant_requests, ["full"])
            self.assertEqual(self.request(server, "/api/yandex/play", {"id": "17:3"})[0], 200)
            self.assertEqual(self.client.variant_requests, ["full"])
            self.assertEqual(self.request(server, "/api/yandex/play", {"id": "18:3"})[0], 200)
            self.assertEqual(self.client.variant_requests, ["full", "full"])
            server.expires = 0
            saved = dict(server.last_tracks["yandex"])
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["warm_ready"], page["prepared_ready"]), (200, False, True))
            self.assertIsNone(self.provider.warmed_stream)
            revision = server.revision
            self.assertGreater(revision, saved["revision"])
            self.assertEqual(server.last_tracks["yandex"], dict(saved, revision=revision))
            selection = self.request(server, "/device/selection?provider=yandex", auth="device")[1]
            self.assertTrue(selection["prepared"])
            self.assertTrue(selection["preserve_state"])
            self.assertEqual(selection["url"], "https://cdn.example/track.mp3")
            self.assertEqual(self.client.variant_requests, ["full", "full", "full"])
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["prepared_ready"], server.revision), (200, True, revision))
            self.assertEqual(self.client.variant_requests, ["full", "full", "full"])
            self.provider.disconnect()
            self.assertIsNone(self.provider.warmed_stream)

    def test_startup_warm_failure_and_expiry_do_not_block_catalog(self):
        endpoint = "/device/tracks?first=1&provider=yandex&warm=1"
        self.client.preview = True
        with portal(self.provider) as server:
            self.connect(server)
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["warm_ready"]), (200, False))
            self.assertIsNone(self.provider.warmed_stream)
            self.assertEqual(self.client.variant_requests, [])
            self.client.preview = False
            status, page = self.request(server, endpoint, auth="device")
            self.assertEqual((status, page["warm_ready"]), (200, True))
            warmed = self.provider.warmed_stream
            self.provider.warmed_stream = (warmed[0], time.monotonic() - 1, warmed[2])
            self.provider.stream("17:3")
            self.assertEqual(self.client.variant_requests, ["full", "full"])
            self.provider.warm_stream("17:3")
            self.provider.stream("18:3")
            self.assertIsNone(self.provider.warmed_stream)
            self.assertEqual(self.client.variant_requests, ["full"] * 4)
            self.assertEqual(self.request(server, endpoint.replace("1&", "2&", 1), auth="device")[0], 400)

    def test_startup_prepared_preserves_saved_playlist_and_relay(self):
        state = self.path.with_suffix(".last-track")
        relay = SimpleNamespace(origin="https://music.example")
        track = {"url": "https://api.music.yandex.net/get-mp3?signature=test", "title": "Track", "artist": "Artist",
                 "duration_s": 185, "yandex_mp3_relay": True}
        endpoint = "/device/selection?provider=yandex"
        warm = "/device/tracks?first=1&provider=yandex&warm=1"
        with portal(self.provider, state, vk_relay=relay) as server:
            self.connect(server)
            with patch.object(self.provider, "stream", return_value=track):
                previous = server.select("18:3", playlist=1)
        provider = self.make_provider()
        with portal(provider, state, vk_relay=relay) as server:
            with patch.object(provider, "_resolve_stream", return_value=track):
                status, page = self.request(server, warm, auth="device")
            self.assertEqual((status, page["prepared_ready"]), (200, True))
            selection = self.request(server, endpoint + f"&after={previous['revision']}", auth="device")[1]
            self.assertTrue(selection["prepared"])
            self.assertTrue(selection["preserve_state"])
            self.assertTrue(selection["seekable"])
            self.assertEqual(selection["playlist"], 1)
            self.assertEqual(server.last_tracks["yandex"]["playlist_id"], "42")
            self.assertEqual(server.selection_track_id, "18:3")
            self.assertTrue(selection["url"].startswith(relay.origin + "/device/yandex-audio/"))
            self.assertEqual(server.relay_source(selection["url"].rsplit("/", 1)[1], "127.0.0.1", yandex=True),
                             (track["url"], 0, False))
            self.assertLessEqual(server.expires - time.monotonic(), 60)
            self.assertIn(selection["prepared_ttl_s"], range(1, 61))
            with server.lock:
                server.expires = time.monotonic() + 5.5
            shortened = self.request(server, endpoint, auth="device")[1]
            self.assertIn(shortened["prepared_ttl_s"], range(1, 6))
            with server.lock:
                server.expires = time.monotonic() - 1
            expired = self.request(server, endpoint, auth="device")[1]
            self.assertTrue(expired["remembered"])
            self.assertNotIn("prepared_ttl_s", expired)
            self.assertNotIn("url", expired)

    def test_startup_prepared_never_overwrites_pending_play(self):
        warm = "/device/tracks?first=1&provider=yandex&warm=1"
        self.client.preview = False
        with portal(self.provider) as server:
            self.connect(server)
            previous = server.select("17:3")
            take = self.provider.take_warmed_stream
            command = None

            def concurrent_play(track_id):
                nonlocal command
                result = take(track_id)
                command = server.device_play(index=2, provider="yandex")
                return result

            with patch.object(self.provider, "take_warmed_stream", side_effect=concurrent_play):
                status, page = self.request(server, warm, auth="device")
            self.assertEqual((status, page["prepared_ready"]), (200, False))
            selection = self.wait_for_selection(server, after=previous["revision"])
            self.assertEqual(server.selection_track_id, "18:3")
            self.assertNotIn("prepared", selection)
            self.assertEqual(server.device_play_status(command)["state"], "ready")

    def test_device_seek_restores_persisted_track_and_playlist_after_restart(self):
        state = self.path.with_suffix(".last-track")
        relay = SimpleNamespace(origin="https://music.example", seek_yandex_stream=Mock())
        track = {"url": "https://api.music.yandex.net/get-mp3?signature=test", "title": "Track", "artist": "Artist",
                 "duration_s": 185, "cover_url": "https://avatars.yandex.net/get-music-content/42/200x200"}
        endpoint = "/device/selection?provider=yandex"
        with portal(self.provider, state, vk_relay=relay) as server:
            self.connect(server)
            with patch.object(self.provider, "stream", return_value=track):
                selected = server.select("18:3", playlist=1)
            old = self.request(server, endpoint, auth="device")[1]
            self.assertEqual(old["playlist"], 1)
        provider = self.make_provider()
        with portal(provider, state, vk_relay=relay) as server, patch.object(provider, "stream", return_value=track) as stream:
            self.assertIsNone(server.selection)
            self.assertEqual(self.request(server, "/device/play", {"seek": 8}, auth="device")[0], 409)
            self.assertEqual(self.request(server, "/device/play", {"provider": "yandex", "seek": 8})[0], 401)
            status, _ = self.request(server, "/device/play", {"provider": "yandex", "seek": 8}, auth="device")
            self.assertEqual(status, 202)
            self.wait_for_selection(server, after=selected["revision"])
            restored = self.request(server, endpoint, auth="device")[1]
            self.assertEqual((restored["position_s"], restored["title"], restored["playlist"]), (8, old["title"], 1))
            self.assertEqual(restored["cover_revision"], old["cover_revision"])
            self.assertTrue(restored["preserve_state"])
            self.assertTrue(restored["seekable"])
            self.assertTrue(restored["url"].startswith(relay.origin + "/device/yandex-audio/"))
            stream.assert_called_once_with("18:3")
            self.assertEqual(server.last_tracks["yandex"]["playlist_id"], "42")

    def test_device_seek_restores_vk_cursor_and_rejects_live_queue_reset(self):
        state = self.path.with_suffix(".vk-last-track")
        relay = SimpleNamespace(origin="https://music.example")
        track = {"url": "https://audio.vkuseraudio.ru/track.mp3", "title": "Track", "artist": "VK", "duration_s": 120}
        vk = SimpleNamespace(session=True, stream=Mock(return_value=track))
        with portal(self.provider, vk=vk, vk_relay=relay, last_vk_path=state) as server:
            old = server.select("-5_1", "vk")
        vk.stream.reset_mock()
        with portal(self.provider, vk=vk, vk_relay=relay, last_vk_path=state) as server:
            status, _ = self.request(server, "/device/play", {"provider": "vk", "seek": 500}, auth="device")
            self.assertEqual(status, 202)
            sought = self.wait_for_selection(server, after=old["revision"])
            self.assertEqual(sought["position_s"], 119)
            self.assertTrue(sought["preserve_state"])
            vk.stream.assert_called_once_with("-5_1")
            server.selection["queue_reset"] = True
            self.assertEqual(self.request(server, "/device/play", {"provider": "vk", "seek": 8}, auth="device")[0], 409)

    def test_device_seek_rejects_persisted_queue_reset_after_restart(self):
        state = self.path.with_suffix(".last-track")
        relay = SimpleNamespace(origin="https://music.example")
        with portal(self.provider, state, vk_relay=relay) as server:
            self.connect(server)
            server._prepare_queue_start("yandex", server.revision, None, "17:3", "Track")
            self.assertIsNone(server.last_tracks["yandex"]["duration_s"])
        provider = self.make_provider()
        with portal(provider, state, vk_relay=relay) as server, patch.object(provider, "stream") as stream:
            self.assertIsNone(server.selection)
            self.assertEqual(self.request(server, "/device/play", {"provider": "yandex", "seek": 8}, auth="device")[0], 409)
            stream.assert_not_called()

    def test_remembered_cover_migrates_metadata_without_stream(self):
        state = self.path.with_suffix(".last-track")
        state.write_text(json.dumps({"track_id": "17:3", "title": "Artist - Track", "revision": 17,
                                     "playlist_id": None, "duration_s": 185}), encoding="utf-8")
        with portal(self.provider) as server:
            self.connect(server)
        self.client.cover_uri = "avatars.yandex.net/get-music-content/42/%%"
        source = "https://avatars.yandex.net/get-music-content/42/200x200"
        image = b"\x00\xf8" * (96 * 96)
        with portal(self.make_provider(), state) as server, patch("music_portal.fetch_cover", return_value=image) as load:
            status, idle = self.request(server, "/device/selection?provider=yandex", auth="device")
            self.assertEqual((status, idle["remembered"], idle["has_cover"], idle["cover_revision"]),
                             (200, True, True, 17))
            self.assertNotIn("url", idle)
            load.assert_not_called()
            self.assertEqual(self.request(server, "/device/cover?revision=17", auth="device"), (200, image))
            load.assert_called_once_with(source)
            self.assertEqual(self.client.variant_requests, [])
        stored = json.loads(state.read_text(encoding="utf-8"))
        self.assertEqual(stored["cover_source"], source)
        self.assertNotIn("url", stored)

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
            status, queued = self.request(server, "/api/yandex/play", {"id": "17:3"})
            self.assertEqual(status, 200)
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            path = f"/device/cover?revision={queued['revision']}"
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            load.assert_called_once_with(source)
            load.return_value = None
            self.client.cover_uri = "avatars.yandex.net/get-music-content/43/%%"
            status, queued = self.request(server, "/api/yandex/play", {"id": "18:3"})
            self.assertEqual(status, 200)
            self.assertEqual(self.request(server, path, auth="device")[0], 404)
            path = f"/device/cover?revision={queued['revision']}"
            self.assertEqual(self.request(server, path, auth="device")[0], 503)
            load.return_value = image
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            self.assertEqual(self.request(server, path, auth="device"), (200, image))
            self.assertEqual(load.call_count, 3)

    def test_device_cover_revision_survives_seek_until_track_changes(self):
        source = "https://avatars.yandex.net/get-music-content/42/200x200"
        image = b"\x00\xf8" * (96 * 96)
        path = "/device/selection?provider=yandex"
        with portal(self.provider) as server, patch("music_portal.fetch_cover", return_value=image) as load:
            track = {"url": "https://cdn.example/track.mp3", "title": "Песня",
                     "cover_url": source, "seekable": True}
            with patch.object(server, "_resolve_track", return_value=track):
                initial = server.select("17:3")
            first = self.request(server, path, auth="device")[1]
            cover = f"/device/cover?revision={initial['revision']}"
            self.assertEqual(first["cover_revision"], initial["revision"])
            self.assertEqual(self.request(server, cover, auth="device"), (200, image))

            with patch.object(server, "_seek_track", return_value=track):
                sought = server.select("17:3", position_s=10)
            self.assertNotEqual(initial["revision"], sought["revision"])
            selection = self.request(server, path, auth="device")[1]
            self.assertEqual(selection["cover_revision"], first["cover_revision"])
            renewed = f"/device/cover?revision={sought['revision']}"
            self.assertEqual(self.request(server, cover, auth="device"), (200, image))
            self.assertEqual(self.request(server, renewed, auth="device"), (200, image))
            legacy = self.request(server, "/device/selection", auth="device")[1]
            self.assertNotIn("cover_revision", legacy)
            load.assert_called_once_with(source)

            with patch.object(server, "_resolve_track", return_value=track):
                switched = server.select("18:3")
            selection = self.request(server, path, auth="device")[1]
            self.assertEqual(selection["cover_revision"], first["cover_revision"])
            self.assertNotEqual(selection["cover_revision"], switched["revision"])
            self.assertEqual(self.request(server, cover, auth="device"), (200, image))
            self.assertEqual(self.request(server, renewed, auth="device")[0], 404)

    def test_device_play_reuses_cover_revision_for_yandex_and_vk(self):
        image = b"\x00\xf8" * (96 * 96)
        vk = SimpleNamespace(session=True,
            library=lambda *_: {"tracks": [("-8_31", "VK - Утро")], "playlists": []})
        with portal(self.provider, vk=vk) as server, patch("music_portal.fetch_cover", return_value=image) as load:
            self.connect(server)
            for provider, track_id, source in (
                    ("yandex", "17:3", "https://avatars.yandex.net/get-music-content/42/200x200"),
                    ("vk", "-8_31", "https://sun9-1.vkuserphoto.ru/impg/album.jpg")):
                track = {"url": "https://cdn.example/track.mp3", "title": f"{provider} track",
                         "cover_url": source}
                with patch.object(server, "_resolve_track", return_value=track) as resolve:
                    initial = server.select(track_id, provider)
                    resolve.reset_mock()
                    selection = self.request(server, f"/device/selection?provider={provider}", auth="device")[1]
                    cover_revision = selection["cover_revision"]
                    self.assertEqual(self.request(server, f"/device/cover?revision={cover_revision}", auth="device"),
                                     (200, image))
                    server.expires = 0
                    command = server.device_play(provider=provider, step=0)
                    deadline = time.monotonic() + 2
                    while time.monotonic() < deadline:
                        status = server.device_play_status(command)
                        if status["state"] != "pending":
                            self.assertEqual(status["state"], "ready", status)
                            break
                        time.sleep(0.01)
                    else:
                        self.fail(f"{provider} Play command did not complete")
                    resolve.assert_called_once_with(track_id, provider)
                result_revision = status["revision"]
                self.assertGreater(result_revision, initial["revision"])
                self.assertEqual(server.last_tracks[provider]["cover_revision"], cover_revision)
                live_status, live = self.request(server, f"/device/selection?provider={provider}", auth="device")
                self.assertEqual(live_status, 200)
                self.assertEqual(live["cover_revision"], cover_revision)
                self.assertEqual(self.request(server, f"/device/cover?revision={cover_revision}", auth="device"),
                                 (200, image))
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

    def vk_catalog(self):
        playlist = {"id": "-8_30", "title": "Дорога"}
        first = {"id": "-8_31", "title": "Утро", "artist": "VK", "duration_s": 100,
                 "url": "https://audio.vkuseraudio.ru/first.mp3"}
        second = {"id": "-8_32", "title": "Вечер", "artist": "VK", "duration_s": 120,
                  "url": "https://audio.vkuseraudio.ru/second.mp3"}

        def library(playlist_id, _offset, _limit, *, query=""):
            if query:
                self.assertIsNone(playlist_id)
                self.assertEqual(query, "Вечер")
                tracks = [second]
            elif playlist_id is None:
                tracks = [first]
            else:
                self.assertEqual(playlist_id, playlist["id"])
                tracks = [first, second]
            return {"tracks": tracks, "playlists": [playlist]}

        tracks_by_id = {row["id"]: row for row in (first, second)}
        return SimpleNamespace(session=True, library=Mock(side_effect=library),
                               stream=Mock(side_effect=tracks_by_id.__getitem__))

    def play_vk(self, server, **body):
        status, receipt = self.request(server, "/device/play", dict(body, provider="vk"), auth="device")
        self.assertEqual(status, 202)
        path = f"/device/play?command={receipt['command']}"
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            status, result = self.request(server, path, auth="device")
            self.assertEqual(status, 200)
            if result["state"] != "pending":
                self.assertEqual(result["state"], "ready", result)
                return result["revision"]
            time.sleep(0.01)
        self.fail("VK command did not complete")

    def test_vk_voice_search_binds_ticket_to_provider_and_consumes_it_once(self):
        vk = self.vk_catalog()
        with portal(self.provider, vk=vk) as server:
            self.connect(server)
            route = "/api/vk/resolve"
            body = {"query": "Вечер"}
            self.assertEqual(self.request(server, route, body, auth="device")[0], 401)
            vk.library.assert_not_called()
            vk.session = False
            self.assertEqual(self.request(server, route, body), (401, {"error": "provider_login_required"}))
            vk.library.assert_not_called()
            vk.session = True
            status, result = self.request(server, route, body)
            self.assertEqual(status, 200)
            self.assertEqual((result["state"], result["title"], result["artist"]), ("ready", "Вечер", "VK"))
            vk.library.assert_called_with(None, 0, 20, query="Вечер")
            vk.stream.assert_not_called()

            ticket = result["ticket"]
            self.assertEqual(self.request(server, "/device/play", {"provider": "yandex", "ticket": ticket},
                                          auth="device"), (404, {"error": "ticket_not_found"}))
            revision = self.play_vk(server, ticket=ticket)
            vk.stream.assert_called_once_with("-8_32")
            self.assertEqual(self.request(server, f"/api/vk/current?revision={revision}"),
                             (200, {"title": "VK - Вечер", "duration_s": 120}))
            self.assertEqual(self.request(server, f"/api/vk/current?revision={revision - 1}"), (200, None))
            self.assertEqual(self.request(server, f"/api/yandex/current?revision={revision}"), (200, None))
            self.assertEqual(self.request(server, "/device/play", {"provider": "vk", "ticket": ticket},
                                          auth="device"), (404, {"error": "ticket_not_found"}))
            vk.stream.assert_called_once_with("-8_32")

    def test_vk_playlist_reset_keeps_first_track_ready_without_stream_until_play(self):
        vk = self.vk_catalog()
        with portal(self.provider, vk=vk) as server:
            for body in ({"query": "Дорога", "kind": "playlist"}, {"playlist_id": "-8_30"}):
                with self.subTest(body=body):
                    status, result = self.request(server, "/api/vk/resolve", body)
                    self.assertEqual(status, 200)
                    self.assertEqual((result["state"], result["title"], result["playlist_title"]),
                                     ("ready", "Утро", "Дорога"))
            vk.stream.assert_not_called()
            self.play_vk(server, ticket=result["ticket"])
            last_revision = self.play_vk(server, step=1)
            selection_path = "/device/selection?provider=vk&after="
            status, last = self.request(server, selection_path + str(last_revision - 1), auth="device")
            self.assertEqual(status, 200)
            self.assertEqual((last["title"], last["playlist"]), ("VK - Вечер", 1))
            self.assertEqual([call.args[0] for call in vk.stream.call_args_list], ["-8_31", "-8_32"])

            reset_revision = self.play_vk(server, index=1, playlist=1, idle=True)
            self.assertGreater(reset_revision, last_revision)
            status, idle = self.request(server, selection_path + str(last_revision), auth="device")
            self.assertEqual(status, 200)
            self.assertEqual((idle["revision"], idle["title"], idle["playlist"], idle["remembered"]),
                             (reset_revision, "VK - Утро", 1, True))
            self.assertNotIn("url", idle)
            self.assertEqual(self.request(server, f"/device/selection?provider=all&after={last_revision}",
                                          auth="device"), (204, b""))
            self.assertEqual(vk.stream.call_count, 2)

            self.play_vk(server, step=0)
            status, resumed = self.request(server, selection_path + str(reset_revision), auth="device")
            self.assertEqual(status, 200)
            self.assertEqual((resumed["title"], resumed["playlist"]), ("VK - Утро", 1))
            self.assertEqual(resumed["url"], "https://audio.vkuseraudio.ru/first.mp3")
            self.assertEqual([call.args[0] for call in vk.stream.call_args_list], ["-8_31", "-8_32", "-8_31"])

    def test_vk_remembers_track_seeks_and_skips_failed_candidates_in_both_directions(self):
        state = self.path.with_suffix(".vk-last-track")
        ids = ("-5_1", "-5_2", "-5_3")
        rows = [{"id": track_id, "title": f"Трек {number}", "artist": "VK", "duration_s": 120,
                 "url": "https://audio.vkuseraudio.ru/track.mp3"} for number, track_id in enumerate(ids, 1)]
        calls = []

        def stream(track_id):
            calls.append(track_id)
            if track_id == ids[1]:
                raise MusicError(404, "vk_track_unavailable")
            return rows[ids.index(track_id)]

        vk = SimpleNamespace(session=True, stream=stream,
                             library=lambda *_: {"tracks": rows, "playlists": []},
                             disconnect=lambda: setattr(vk, "session", False))
        relay = SimpleNamespace(origin="https://music.example")

        def play(server, **body):
            command = server.device_play(provider="vk", **body)
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline:
                status = server.device_play_status(command)
                if status["state"] != "pending":
                    self.assertEqual(status["state"], "ready")
                    return server.device_selection(status["revision"] - 1, "box", "vk", pending=True)
                time.sleep(0.01)
            self.fail("VK command did not complete")

        with portal(self.provider, vk=vk, vk_relay=relay, last_vk_path=state) as server:
            first = play(server, index=1)
            self.assertTrue(first["seekable"])
            failure = play(server, step=1)
            self.assertEqual((failure["title"], failure["failed"], failure["queue_total"]), ("VK - Трек 2", True, 3))
            self.assertNotIn("url", failure)
            self.assertTrue(server.device_selection(0, "box", "vk")["remembered"])
            self.assertEqual(play(server, step=1)["title"], "VK - Трек 3")
            self.assertTrue(play(server, step=-1)["failed"])
            self.assertEqual(play(server, step=-1)["title"], "VK - Трек 1")
            sought = play(server, seek=500)
            self.assertEqual(sought["position_s"], 119)
            code = sought["url"].rsplit("/", 1)[-1]
            self.assertEqual(server.relay_source(code, "box"), (rows[0]["url"], 119, False))
            with self.assertRaises(MusicError):
                server.relay_source(code, "another-box")

        with portal(self.provider, vk=vk, last_vk_path=state) as server:
            calls.clear()
            remembered = server.device_selection(0, "box", "vk")
            self.assertTrue(remembered["remembered"])
            self.assertEqual(remembered["title"], "VK - Трек 1")
            self.assertNotIn("url", remembered)
            self.assertEqual(calls, [])
            self.assertEqual(play(server, step=0)["title"], remembered["title"])
            self.assertEqual(calls, [ids[0]])
            server.disconnect("vk")
            self.assertIsNone(server.device_selection(0, "box", "vk"))
            self.assertIsNone(json.loads(state.read_text(encoding="utf-8")))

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

    def test_explicit_device_provider_and_command_status(self):
        with portal(self.provider) as server:
            self.connect(server)
            self.client.preview = False
            providers = "/device/providers"
            play = "/device/play"
            server.providers["vk"] = SimpleNamespace(session=None)
            self.assertEqual(self.request(server, providers)[0], 401)
            self.assertEqual(self.request(server, providers, auth="device"),
                             (200, {"yandex": True, "vk": False}))
            self.assertEqual(self.request(server, "/device/tracks?provider=vk", auth="device"),
                             (401, {"error": "provider_login_required"}))
            self.assertEqual(self.request(server, play, {"index": 1, "provider": "vk"}, auth="device"),
                             (401, {"error": "provider_login_required"}))

            def submit(**body):
                status, receipt = self.request(server, play, dict(body, provider="yandex"),
                                               auth="device")
                self.assertEqual(status, 202)
                return f"{play}?command={receipt['command']}"

            def completion(path):
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    status, result = self.request(server, path, auth="device")
                    self.assertEqual(status, 200)
                    if result["state"] != "pending":
                        return result
                    time.sleep(0.01)
                self.fail("device command did not complete")

            command = submit(index=1)
            self.assertEqual(self.request(server, command)[0], 401)
            selection = self.wait_for_selection(server)
            self.assertEqual(completion(command), {"state": "ready", "revision": selection["revision"]})
            selected = self.request(server, "/device/selection?provider=all", auth="device")[1]
            self.assertEqual(selected["provider"], "yandex")
            self.assertEqual(self.request(server, "/device/selection?provider=vk", auth="device")[0], 204)
            self.assertEqual(completion(submit(index=99)), {"state": "error", "error": "track_not_found"})
            self.assertEqual(self.request(server, play, {"shuffle": True}, auth="device")[0], 400)
            shuffled = completion(submit(shuffle=True))
            self.assertEqual(shuffled["state"], "ready")
            selection = self.wait_for_selection(server, selection["revision"])
            self.assertEqual(shuffled["revision"], selection["revision"])
            self.assertTrue(selection["preserve_state"])
            self.assertEqual(self.request(server, "/device/tracks?provider=yandex", auth="device")[1]["selected"], 2)

    def test_device_playlist_commands_stay_in_selected_list(self):
        playlist = "/device/playlists?provider=yandex"
        tracks = "/device/tracks?provider=yandex"
        play = "/device/play"
        listing = SimpleNamespace(tracks=[SimpleNamespace(track_id="90:3", track=None),
                                          SimpleNamespace(track_id="91:3", track=None)])
        with portal(self.provider) as server, patch.object(self.client, "users_playlists", return_value=listing):
            self.connect(server)
            self.client.preview = False
            self.assertEqual(self.request(server, playlist)[0], 401)
            self.assertEqual(self.request(server, playlist, auth="device"),
                             (200, {"first": 1, "total": 1, "selected": 0, "titles": ["Моя музыка"]}))
            self.assertEqual(self.request(server, tracks + "&playlist=0", auth="device")[0], 400)
            self.assertEqual(self.request(server, tracks + "&playlist=2", auth="device")[0], 404)
            self.assertEqual(self.request(server, tracks + "&playlist=1", auth="device")[1]["total"], 2)

            def select(previous, **command):
                status, receipt = self.request(server, play, dict(command, provider="yandex"), auth="device")
                self.assertEqual(status, 202)
                path = f"{play}?command={receipt['command']}"
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    result = self.request(server, path, auth="device")[1]
                    if result["state"] != "pending":
                        self.assertEqual(result["state"], "ready")
                        break
                    time.sleep(0.01)
                selection = self.request(server, f"/device/selection?provider=yandex&after={previous}",
                                         auth="device")[1]
                self.assertEqual(selection["revision"], result["revision"])
                return selection

            with patch.object(server, "_resolve_track", side_effect=lambda *args: {
                    "url": "https://cdn.example/track.mp3", "title": args[0], "seekable": True}):
                selection = select(0, index=1, playlist=1)
                self.assertEqual(selection["playlist"], 1)
                self.assertEqual(selection["title"], "90:3")
                self.assertEqual(self.request(server, playlist, auth="device")[1]["selected"], 1)
                self.assertEqual(self.request(server, tracks, auth="device")[1]["selected"], 0)
                selection = select(selection["revision"], step=1)
                self.assertEqual(selection["title"], "91:3")
                selection = select(selection["revision"], step=0)
                self.assertEqual(selection["title"], "91:3")
                with patch.object(server, "_seek_track", return_value={
                        "url": "https://cdn.example/track.mp3", "title": "91:3", "seekable": True}):
                    selection = select(selection["revision"], seek=10)
                self.assertEqual(selection["playlist"], 1)
                self.assertEqual(selection["position_s"], 10)
                selection = select(selection["revision"], shuffle=True)
                self.assertEqual(selection["title"], "90:3")
                self.assertEqual(self.request(server, tracks + "&playlist=1", auth="device")[1]["selected"], 1)
                with patch.object(server, "_catalog", return_value=[("90:3", "90:3")]):
                    selection = select(selection["revision"], step=1)
                    self.assertEqual(selection["title"], "90:3")
                    self.assertEqual(selection["playlist"], 1)
                selection = select(selection["revision"], index=1)
                self.assertNotIn("playlist", selection)
                self.assertEqual(selection["title"], "17:3")
                self.assertEqual(self.request(server, playlist, auth="device")[1]["selected"], 0)

    def test_voice_resolves_before_device_plays_and_rejects_reuse(self):
        resolve = "/api/yandex/resolve"
        play = "/device/play"
        saved = [
            {"id": "41:3", "title": "Пепел и дым", "artist": "Асия"},
            {"id": "42:3", "title": "Тёплый дождь", "artist": "Асия"},
            {"id": "43:3", "title": "Снег", "artist": "Один"},
            {"id": "44:3", "title": "Снег", "artist": "Другой"},
        ]
        remote = [
            {"id": "51:7", "title": "Привет", "artist": "Похожие имена"},
            {"id": "52:7", "title": "Ночь", "artist": "Моя группа"},
        ]
        with portal(self.provider) as server:
            self.connect(server)
            with (patch.object(self.provider, "library", return_value={"tracks": saved, "playlists": []}),
                  patch.object(self.provider, "search", return_value={"tracks": remote}) as search,
                  patch.object(server, "_resolve_track", return_value={
                      "url": "https://cdn.example/track.mp3", "title": "Песня"}) as selected):
                self.assertEqual(self.request(server, resolve, {"query": "Асия"}, auth="device")[0], 401)
                self.assertEqual(self.request(server, resolve, {"query": 42})[0], 400)
                self.assertEqual(self.request(server, resolve, {"query": "-"})[0], 400)
                self.assertEqual(self.request(server, resolve, {"query": "Снег"}), (200, {"state": "ambiguous"}))
                for query, title in (("Асия", "Пепел и дым"), ("АСИЯ - Теплый дождь", "Тёплый дождь"),
                                     ("ТЁПЛЫЙ ДОЖДЬ «Асия»", "Тёплый дождь")):
                    status, result = self.request(server, resolve, {"query": query})
                    self.assertEqual(status, 200)
                    self.assertEqual(result["state"], "ready")
                    self.assertEqual(result["title"], title)
                    self.assertRegex(result["ticket"], r"^[0-9a-f]{32}$")
                search.assert_not_called()
                self.assertEqual(self.request(server, resolve, {"query": "Превет"}), (200, {"state": "missing"}))
                status, result = self.request(server, resolve, {"query": "Моя группа Ночь"})
                self.assertEqual(status, 200)
                self.assertEqual(result["state"], "ready")
                search.assert_called_with("Моя группа Ночь", 0)
                selected.assert_not_called()
                self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)

                command = {"provider": "yandex", "ticket": result["ticket"]}
                self.assertEqual(self.request(server, play, command)[0], 401)
                status, receipt = self.request(server, play, command, auth="device")
                self.assertEqual(status, 202)
                self.assertIn("command", receipt)
                self.wait_for_selection(server)
                selected.assert_called_once_with("52:7", "yandex")
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    status, result = self.request(server, play, command, auth="device")
                    if status != 409:
                        break
                    time.sleep(0.01)
                self.assertEqual((status, result), (404, {"error": "ticket_not_found"}))

    def test_voice_artist_search_falls_back_to_first_available_exact_artist_track(self):
        resolve = "/api/yandex/resolve"
        artist = SimpleNamespace(id=81, name="Кино")
        related = SimpleNamespace(id=82, name="Кино и другое")
        same_name = SimpleNamespace(id=83, name="КИНО!")
        unavailable, preferred, wrong_artist = self.client.tracks(["92:3", "93:3", "94:3"])
        unavailable.artists = [artist]
        unavailable.available = False
        preferred.artists = [artist]
        preferred.available = True
        wrong_artist.artists = [related]
        wrong_artist.available = True
        with portal(self.provider) as server:
            self.connect(server)
            track_search = self.client.search
            results = [related, artist, artist]

            def search(query, *, type_, page, **options):
                if type_ == "artist":
                    self.assertTrue(options["nocorrect"])
                    return SimpleNamespace(artists=SimpleNamespace(results=results))
                if query == "Кино":
                    namesake = self.client.tracks(["95:3", "96:3"])
                    for item in namesake:
                        item.title = query
                    return SimpleNamespace(tracks=SimpleNamespace(results=namesake, per_page=20, total=2))
                return track_search(query, type_=type_, page=page, **options)

            with (patch.object(self.client, "search", side_effect=search) as find,
                  patch.object(self.client, "artists_tracks", create=True, return_value=SimpleNamespace(
                      tracks=[unavailable, wrong_artist, preferred])) as load):
                status, result = self.request(server, resolve, {"query": "Кино"})
                self.assertEqual(status, 200)
                self.assertEqual((result["state"], result["artist"]), ("ready", "Кино"))
                self.assertIn("ticket", result)
                self.assertEqual(server.resolve_tickets[result["ticket"]][1], "93:3")
                self.assertEqual([call.kwargs["type_"] for call in find.call_args_list], ["track", "artist"])
                load.assert_called_once_with("81", page=0, page_size=20, timeout=8)
                self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)

                results.append(same_name)
                self.assertEqual(self.request(server, resolve, {"query": "Кино"}),
                                 (200, {"state": "ambiguous"}))
                self.assertEqual(load.call_count, 1)
                results[:] = [related]
                self.assertEqual(self.request(server, resolve, {"query": "Кино"}),
                                 (200, {"state": "ambiguous"}))
                self.assertEqual(load.call_count, 1)

    def test_voice_artist_phonetics_suggest_ambiguous_spelling_without_playing(self):
        resolve = "/api/yandex/resolve"
        tracks = [{"id": "41:3", "title": "Песня", "artist": "pyrokinesis"}]
        with portal(self.provider) as server:
            self.connect(server)
            with (patch.object(self.provider, "library", return_value={"tracks": tracks, "playlists": []}),
                  patch.object(self.provider, "search", return_value={"tracks": []}) as search,
                  patch.object(server, "_resolve_track") as play):
                for phrase in ("пирокинезис", "пирокинезиса", "pyrokinesis"):
                    self.assertEqual(self.request(server, resolve, {"query": phrase})[1]["state"], "ready")
                for phrase in ("прикинезиса", "пирекине́зиса"):
                    status, result = self.request(server, resolve, {"query": phrase})
                    self.assertEqual(status, 200)
                    self.assertEqual((result["state"], result["artist"]), ("suggestion", "pyrokinesis"))
                    self.assertRegex(result["ticket"], r"^[a-f0-9]{32}$")
                search.assert_not_called()
                self.assertEqual(self.request(server, resolve, {"query": "тезиса"}), (200, {"state": "missing"}))
                play.assert_not_called()
                self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)

    def test_voice_artist_search_queries_transliterated_stem(self):
        resolve = "/api/yandex/resolve"
        artist = SimpleNamespace(id=81, name="pyrokinesis")
        track = self.client.tracks(["92:3"])[0]
        track.artists = [artist]
        track.available = True
        with portal(self.provider) as server:
            self.connect(server)
            track_search = self.client.search
            names = [artist]

            def search(query, *, type_, page, **options):
                if type_ == "artist":
                    results = names if query == "prikinezis" else []
                    return SimpleNamespace(artists=SimpleNamespace(results=results))
                return track_search(query, type_=type_, page=page, **options)

            with (patch.object(self.client, "search", side_effect=search) as find,
                  patch.object(self.client, "artists_tracks", create=True,
                               return_value=SimpleNamespace(tracks=[track])) as load):
                self.assertEqual(self.request(server, resolve, {"query": "прикинезиса"})[1]["state"],
                                 "suggestion")
                self.assertEqual([call.args[0] for call in find.call_args_list],
                                 ["прикинезиса", "прикинезиса", "prikinezis"])
                names.append(SimpleNamespace(id=82, name="Pyrokinesis"))
                self.assertEqual(self.request(server, resolve, {"query": "прикинезиса"}),
                                 (200, {"state": "ambiguous"}))
                self.assertEqual(load.call_count, 1)

    def test_voice_playlist_ticket_plays_first_track_and_keeps_scope(self):
        resolve = "/api/yandex/resolve"
        play = "/device/play"
        lists = [{"id": "42", "title": "Пустой"}, {"id": "43", "title": "pyrokinesis"},
                 {"id": "44", "title": "Ночные поездки"}, {"id": "45", "title": "Дорога"},
                 {"id": "46", "title": "ДОРОГА!"}, {"id": "47", "title": "Дальние поездки"},
                 {"id": "48", "title": "Дальние поездны"}]
        saved = [{"id": "17:3", "title": "Другая песня", "artist": "Другой артист"}]
        in_list = [{"id": "90:3", "title": "Первая", "artist": "Один"},
                   {"id": "91:3", "title": "Вторая", "artist": "Другой"}]

        def library(playlist, *_):
            tracks = {None: saved, "43": in_list, "44": saved, "46": in_list}.get(playlist, [])
            return {"playlists": lists, "tracks": tracks}

        def command(server, **body):
            status, response = self.request(server, play, dict(body, provider="yandex"), auth="device")
            self.assertEqual(status, 202)
            path = f"{play}?command={response['command']}"
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline:
                status, result = self.request(server, path, auth="device")
                if status == 200 and result["state"] == "ready":
                    return result["revision"]
                time.sleep(0.01)
            self.fail("device command did not complete")

        with portal(self.provider) as server:
            self.connect(server)
            with (patch.object(self.provider, "library", side_effect=library),
                  patch.object(self.provider, "search") as search,
                  patch.object(self.provider, "search_artist_track") as artist,
                  patch.object(server, "_resolve_track", side_effect=lambda track, _: {
                      "url": "https://cdn.example/track.mp3", "title": track}) as select):
                for phrase in ("Другой артист", "Пустой"):
                    self.assertEqual(self.request(server, resolve, {"query": phrase, "kind": "playlist"}),
                                     (200, {"state": "missing"}))
                for phrase in ("Дорога", "Дальние поезди"):
                    self.assertEqual(self.request(server, resolve, {"query": phrase, "kind": "playlist"}),
                                     (200, {"state": "ambiguous"}))
                status, result = self.request(server, resolve, {"query": "перокинезиса", "kind": "playlist"})
                self.assertEqual(status, 200)
                self.assertEqual((result["state"], result["playlist_title"], result["title"]),
                                 ("suggestion", "pyrokinesis", "Первая"))
                self.assertRegex(result["ticket"], r"^[a-f0-9]{32}$")
                suggestion = result["ticket"]
                result = self.request(server, resolve, {"query": "пирокинезиса", "kind": "playlist"})[1]
                self.assertEqual((result["state"], result["playlist_title"]), ("suggestion", "pyrokinesis"))
                status, result = self.request(server, resolve, {"query": "ночные поезди", "kind": "playlist"})
                self.assertEqual((status, result["state"], result["playlist_title"]),
                                 (200, "suggestion", "Ночные поездки"))
                status, result = self.request(server, resolve, {"query": "PYROKINESIS", "kind": "playlist"})
                self.assertEqual((status, result["state"]), (200, "ready"))
                self.assertEqual(self.request(server, resolve, {"playlist_id": "46"}, auth="device")[0], 401)
                for body in ({"playlist_id": 46}, {"playlist_id": "46", "query": "Дорога"}):
                    self.assertEqual(self.request(server, resolve, body)[0], 400)
                for playlist_id in ("42", "999"):
                    self.assertEqual(self.request(server, resolve, {"playlist_id": playlist_id}),
                                     (200, {"state": "missing"}))
                status, result = self.request(server, resolve, {"playlist_id": "46"})
                self.assertEqual((status, result["state"], result["playlist_title"], result["title"]),
                                 (200, "ready", "ДОРОГА!", "Первая"))
                exact = result["ticket"]
                search.assert_not_called()
                artist.assert_not_called()
                select.assert_not_called()
                self.assertEqual(self.request(server, "/device/selection", auth="device")[0], 204)
                revision = command(server, ticket=suggestion)
                selection = self.request(server, "/device/selection?provider=yandex", auth="device")[1]
                self.assertEqual((selection["revision"], selection["playlist"], selection["title"]),
                                 (revision, 2, "90:3"))
                command(server, step=1)
                selection = self.request(server, "/device/selection?provider=yandex", auth="device")[1]
                self.assertEqual((selection["playlist"], selection["title"]), (2, "91:3"))
                command(server, step=-1)
                selection = self.request(server, "/device/selection?provider=yandex", auth="device")[1]
                self.assertEqual((selection["playlist"], selection["title"]), (2, "90:3"))
                command(server, ticket=exact)
                selection = self.request(server, "/device/selection?provider=yandex", auth="device")[1]
                self.assertEqual((selection["playlist"], selection["title"]), (5, "90:3"))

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
