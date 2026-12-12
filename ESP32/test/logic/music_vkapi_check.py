"""Контракт между HTTPS-порталом PetBox и локальным VKAPI."""

from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
import time
import unittest
from urllib.parse import parse_qs, urlsplit

import music_portal_check
from music_portal import MusicPortal
from music_vkapi import VKAPI


TOKEN = "fixture-vkapi-token-0123456789-abcdef"
QR = "https://id.vk.com/qr/fixture"
TRACK = {"id": "42_12", "title": "Композиция", "artist": "Автор"}
PLAYLIST = {"id": "42_16", "title": "Плейлист"}
STREAM = "https://cs1.vkuseraudio.ru/fixture.mp3"
WEB_STREAM = "https://vd742.okcdn.ru/?id=fixture&expires=1234&sig=signature"


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def _reply(self, result, status=200):
        body = json.dumps(result).encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self._handle()

    def do_POST(self):
        self._handle()

    def _handle(self):
        if self.headers.get("Authorization") != "Bearer " + TOKEN:
            return self._reply({"error": "authorization_required"}, 401)
        route = urlsplit(self.path)
        query = parse_qs(route.query)
        self.server.calls.append((self.command, route.path, query))
        if self.command == "POST":
            states = {"/login/start": {"state": "loading"}, "/login/cancel": {"state": "disconnected"},
                      "/logout": {"state": "disconnected"}}
            if route.path in states:
                self.server.login = states[route.path]
                return self._reply(self.server.login)
            if route.path == "/login/code" and self.server.login["state"] == "code_required":
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if body == {"code": "012345"}:
                    self.server.login = {"state": "code_submitted", "expires_in": 50}
                else:
                    self.server.login = {"state": "code_required", "expires_in": 50, "incorrect_code": True}
                return self._reply(self.server.login)
        elif route.path == "/login/status":
            return self._reply(self.server.login)
        elif self.server.login["state"] != "connected":
            return self._reply({"error": "vk_login_required"}, 401)
        elif route.path == "/library":
            return self._reply({"tracks": [TRACK], "playlists": [PLAYLIST], "next": None})
        elif route.path == "/stream" and query.get("track_id") == [TRACK["id"]]:
            return self._reply(dict(TRACK, **getattr(self.server, "stream", {"url": STREAM})))
        return self._reply({"error": "not_found"}, 404)


@contextmanager
def serve(server):
    with server:
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            yield server
        finally:
            server.shutdown()
            worker.join()


class VKAPITest(unittest.TestCase):
    request = music_portal_check.MusicPortalTest.request

    def test_device_play_checks_vk_session_before_first_account_poll(self):
        with serve(ThreadingHTTPServer(("127.0.0.1", 0), Fixture)) as service:
            service.login = {"state": "loading"}
            service.calls = []
            vk = VKAPI(f"http://127.0.0.1:{service.server_port}", TOKEN)
            with serve(MusicPortal(("127.0.0.1", 0), object(), "o" * 32, "d" * 32, vk)) as portal:
                self.assertEqual(portal.device_providers(), {"yandex": False})
                self.assertIsNone(vk.session)
                service.login = {"state": "connected"}
                status, command = self.request(portal, "/device/play", {"provider": "vk", "index": 1}, auth="device")
                self.assertEqual(status, 202)
                for _ in range(60):
                    status, outcome = self.request(portal, f'/device/play?command={command["command"]}', auth="device")
                    self.assertEqual(status, 200)
                    if outcome["state"] != "pending":
                        break
                    time.sleep(0.01)
                self.assertEqual(outcome["state"], "ready")
                self.assertEqual(portal.device_selection(0, provider="vk")["url"], STREAM)

    def test_device_login_cancel_and_playback(self):
        with serve(ThreadingHTTPServer(("127.0.0.1", 0), Fixture)) as service:
            service.login = {"state": "disconnected"}
            service.calls = []
            vk = VKAPI(f"http://127.0.0.1:{service.server_port}", TOKEN)
            with serve(MusicPortal(("127.0.0.1", 0), object(), "o" * 32, "d" * 32, vk)) as portal:
                def device(path, body=None):
                    return self.request(portal, path, body, auth="device")

                provider = {"provider": "vk"}
                login = "/device/login"
                poll = login + "?provider=vk"
                self.assertEqual(self.request(portal, login, provider, auth="owner")[0], 401)
                self.assertEqual(device(login, provider), (200, {"state": "loading"}))
                self.assertEqual(device("/device/logincancel", provider), (204, b""))
                self.assertEqual(device(poll), (200, {"state": "expired"}))
                self.assertEqual(device(login, provider), (200, {"state": "loading"}))
                service.login = {"state": "pending", "verification_url": QR, "expires_in": 120}
                self.assertEqual(device(poll), (200, dict(service.login, user_code="")))
                service.login = {"state": "connected", "account": "Владелец"}
                self.assertEqual(device(poll), (200, {"state": "connected"}))
                self.assertEqual(device("/device/providers"), (200, {"yandex": False, "vk": True}))
                self.assertEqual(device("/device/tracks?provider=vk")[1]["titles"], ["Автор - Композиция"])
                self.assertEqual(device("/device/playlists?provider=vk")[1]["titles"], ["Плейлист"])
                self.assertEqual(device("/device/tracks?provider=vk&playlist=1")[0], 200)
                self.assertIn(("GET", "/library", {"offset": ["0"], "limit": ["100"], "playlist": ["42_16"]}),
                              service.calls)
                status, command = device("/device/play", dict(provider, index=1, playlist=1))
                self.assertEqual(status, 202)
                for _ in range(60):
                    status, outcome = device(f'/device/play?command={command["command"]}')
                    self.assertEqual(status, 200)
                    if outcome["state"] != "pending":
                        break
                    time.sleep(0.01)
                self.assertEqual(outcome["state"], "ready")
                self.assertEqual(device("/device/selection?provider=vk")[1]["url"], STREAM)
                self.assertEqual(device("/device/disconnect", provider), (200, {"state": "disconnected"}))
                self.assertEqual(device("/device/tracks?provider=vk")[0], 401)

    def test_requires_local_origin(self):
        for origin in ("http://example.test:8090", "http://127.0.0.1:8090/path",
                       "http://user@127.0.0.1:8090", "http://127.0.0.1:8090?x=y"):
            with self.subTest(origin=origin), self.assertRaises(ValueError):
                VKAPI(origin, TOKEN)

    def test_signed_web_mp3_without_extension(self):
        with serve(ThreadingHTTPServer(("127.0.0.1", 0), Fixture)) as service:
            service.login = {"state": "connected"}
            service.calls = []
            vk = VKAPI(f"http://127.0.0.1:{service.server_port}", TOKEN)
            service.stream = {"url": WEB_STREAM, "hls": False}
            self.assertEqual(vk.stream(TRACK["id"]), dict(TRACK, url=WEB_STREAM))
            for url, hls in ((WEB_STREAM, True), (WEB_STREAM.replace("vd742.", "other."), False),
                             (WEB_STREAM.replace("sig=", "token="), False),
                             (WEB_STREAM + "&access_token=secret", False)):
                with self.subTest(url=url, hls=hls), self.assertRaises(music_portal_check.MusicError):
                    service.stream = {"url": url, "hls": hls}
                    vk.stream(TRACK["id"])

    def test_device_submits_vk_code_and_keeps_attempt_on_wrong_code(self):
        with serve(ThreadingHTTPServer(("127.0.0.1", 0), Fixture)) as service:
            service.login = {"state": "code_required", "expires_in": 60}
            service.calls = []
            vk = VKAPI(f"http://127.0.0.1:{service.server_port}", TOKEN)
            with serve(MusicPortal(("127.0.0.1", 0), object(), "o" * 32, "d" * 32, vk)) as portal:
                submit = "/device/logincode"
                poll = "/device/login?provider=vk"
                valid = {"provider": "vk", "code": "012345"}
                self.assertEqual(self.request(portal, submit, valid, auth="owner")[0], 401)
                for code in (123456, "12345", "１２３４５６", "1234567"):
                    self.assertEqual(self.request(portal, submit, dict(valid, code=code), auth="device")[0], 400)
                self.assertEqual(self.request(portal, poll, auth="device"),
                                 (200, dict(service.login, incorrect_code=False)))
                self.assertEqual(self.request(portal, submit, dict(valid, code="654321"), auth="device"),
                                 (200, {"state": "code_required", "expires_in": 50, "incorrect_code": True}))
                self.assertEqual(self.request(portal, submit, valid, auth="device"),
                                 (200, {"state": "code_submitted", "expires_in": 50, "incorrect_code": False}))
                service.login = {"state": "connected"}
                self.assertEqual(self.request(portal, poll, auth="device"), (200, service.login))


if __name__ == "__main__":
    unittest.main()
