"""Контракт API VK, выдача трека устройству и фильтрация HLS."""

from contextlib import contextmanager
from email.message import Message
from http.client import HTTPConnection, IncompleteRead
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.parse import parse_qs, urlsplit
from urllib.request import Request, urlopen

import music_portal_check
from music_portal import MusicPortal
from music_vk import VKMusic, VKMusicRedirect, media_url
from music_vk_relay import HLS, VKRelay
from music_yandex import MusicError


TRACK = {"owner_id": 321, "id": 12, "title": "Композиция", "artist": "Автор"}
CDN = "https://cs9-18v4.vkuseraudio.ru/s/v1/ac/signed"
TOKEN = "fixture-authorized-vk-audio-token"


def hls_body(data, length=None):
    response = io.BytesIO(data)
    response.headers = Message()
    response.headers["Content-Length"] = str(len(data) if length is None else length)
    return response


class API:
    def __init__(self):
        self.calls = []
        self.url = CDN + "/clip.mp3"

    def __call__(self, request, timeout):
        path = urlsplit(request.full_url)
        assert path.netloc == "api.vk.com" and path.scheme == "https" and not path.query and timeout == 8
        fields = {key: items[0] for key, items in parse_qs(request.data.decode()).items()}
        name = path.path.rsplit("/", 1)[-1]
        self.calls.append((name, fields))
        if fields["access_token"] != TOKEN:
            data = {"error": {"error_code": 15, "error_msg": "not permitted"}}
        elif name == "users.get":
            data = {"response": [{"id": 321, "first_name": "Владелец"}]}
        elif name == "audio.getPlaylists":
            data = {"response": {"items": [{"owner_id": 321, "id": 16, "title": "Плейлист"}]}}
        elif name == "audio.getById":
            data = {"response": [dict(TRACK, url=self.url)]}
        else:
            data = {"response": {"count": 2, "items": [dict(TRACK, url=self.url)]}}
        return io.BytesIO(json.dumps(data).encode())


class RelayFixture:
    origin = "https://petbox.example"

    @contextmanager
    def stream(self, source):
        assert source == CDN + "/index.m3u8"
        yield io.BytesIO(b"synthetic MP3")


class VKMusicTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "vk.json"
        self.api = API()
        self.vk = VKMusic(self.path, self.api)
        self.request = music_portal_check.MusicPortalTest.request.__get__(self)

    @contextmanager
    def portal(self, relay=None):
        with MusicPortal(("127.0.0.1", 0), object(), "o" * 32, "d" * 32, self.vk, relay) as server:
            worker = threading.Thread(target=server.serve_forever)
            worker.start()
            try:
                yield server
            finally:
                server.shutdown()
                worker.join()

    def test_owner_access_persistence_catalogue_and_direct_selection(self):
        with self.portal() as server:
            request = lambda path, *args, **kwargs: self.request(server, path, *args, **kwargs)
            self.assertEqual(request("/api/providers"), (200, ["yandex", "vk"]))
            self.assertEqual(request("/api/vk/import", {"token": TOKEN}, auth="device")[0], 401)
            self.assertEqual(request("/api/vk/import", {"token": "fixture-invalid-vk-audio-token"})[0], 401)
            self.assertFalse(self.path.exists())
            self.assertEqual(request("/api/vk/import", {"token": TOKEN}),
                             (200, {"state": "connected", "account": "Владелец"}))
            self.assertEqual(VKMusic(self.path, self.api).status()["state"], "connected")
            page = request("/api/vk/library")[1]
            self.assertEqual(page, {"tracks": [{"id": "321_12", "title": "Композиция", "artist": "Автор"}],
                                    "playlists": [{"id": "16", "title": "Плейлист"}], "next": 1})
            self.assertEqual(request("/api/vk/library?playlist=16")[0], 200)
            self.assertEqual(self.api.calls[-1][1]["album_id"], "16")
            self.assertEqual(request("/api/vk/library?q=track")[0], 200)
            self.assertEqual(self.api.calls[-1][0], "audio.search")
            status, queued = request("/api/vk/play", {"id": "321_12"})
            self.assertEqual(status, 200)
            self.assertNotIn("url", queued)
            self.assertEqual(request("/device/selection", auth="device"),
                             (200, dict(queued, url=self.api.url)))
            self.assertEqual(request("/api/vk/disconnect", {}), (204, b""))
            self.assertFalse(self.path.exists())
            self.assertEqual(request("/device/selection", auth="device")[0], 204)

    def test_signed_hls_grant(self):
        self.vk.import_token(TOKEN)
        self.api.url = CDN + "/index.m3u8"
        with self.portal() as server:
            self.assertEqual(self.request(server, "/api/vk/play", {"id": "321_12"})[0], 503)
        with self.portal(RelayFixture()) as server:
            self.assertEqual(self.request(server, "/api/vk/play", {"id": "321_12"})[0], 200)
            code = server.relay_access["code"]
            path = "/device/vk-audio/" + code
            self.assertEqual(self.request(server, path, auth=None)[0], 404)
            status, selection = self.request(server, "/device/selection", auth="device")
            self.assertEqual((status, selection["url"]), (200, RelayFixture.origin + path))
            self.assertNotIn("vkuseraudio.ru", selection["url"])
            self.assertEqual(self.request(server, path, auth=None), (200, b"synthetic MP3"))
            with self.assertRaises(MusicError):
                server.relay_source(code, "192.0.2.1")
            server.expires = time.monotonic() - 1
            self.assertEqual(self.request(server, path, auth=None)[0], 404)

    def test_mp3_grant_uses_server_cdn_connection(self):
        self.vk.import_token(TOKEN)
        audio = b"\xff\xfb\xb0\x64" + b"\x00" * 64
        with self.portal(RelayFixture()) as server:
            self.assertEqual(self.request(server, "/api/vk/play", {"id": "321_12"})[0], 200)
            status, selection = self.request(server, "/device/selection", auth="device")
            self.assertEqual(status, 200)
            path = urlsplit(selection["url"]).path
            self.assertTrue(path.startswith("/device/vk-audio/"))
            with patch("music_portal.open_vk_mp3", return_value=io.BytesIO(audio)) as open_stream:
                self.assertEqual(self.request(server, path, auth=None), (200, audio))
                open_stream.assert_called_once_with(self.api.url)

    def test_mp3_redirect_rejects_foreign_cdn(self):
        redirect = VKMusicRedirect()
        origin = Request(CDN + "/track.mp3", headers={"Range": "bytes=500-"})
        target = "https://vd1.okcdn.ru/?sig=x&expires=1&id=2"
        request = redirect.redirect_request(origin, None, 302, "Found", {}, target)
        self.assertEqual((request.full_url, request.get_header("Range")), (target, "bytes=500-"))
        with self.assertRaises(MusicError):
            redirect.redirect_request(origin, None, 302, "Found", {}, "https://other.example/track.mp3")

    def test_device_distinguishes_ffmpeg_failure_from_end_of_vk_stream(self):
        self.vk.import_token(TOKEN)
        self.api.url = CDN + "/index.m3u8"
        audio = b"fixture VK audio"
        for result, payload in ((0, audio), (1, audio), (-9, b"")):
            with self.subTest(exit=result):
                @contextmanager
                def fake_ffmpeg(_args, **_kwargs):
                    yield SimpleNamespace(stdout=io.BytesIO(payload), wait=lambda timeout: result,
                                          poll=lambda: result, kill=lambda: None)

                with (patch("music_vk_relay.shutil.which", return_value="ffmpeg"),
                      patch("music_vk_relay.subprocess.Popen", side_effect=fake_ffmpeg)):
                    relay = VKRelay("https://petbox.example", "ffmpeg")
                    with self.portal(relay) as server:
                        self.assertEqual(self.request(server, "/api/vk/play", {"id": "321_12"})[0], 200)
                        _, selection = self.request(server, "/device/selection", auth="device")
                        conn = HTTPConnection("127.0.0.1", server.server_port, timeout=5)
                        try:
                            conn.request("GET", urlsplit(selection["url"]).path)
                            response = conn.getresponse()
                            if not payload:
                                self.assertEqual(response.status, 502)
                                self.assertEqual(json.loads(response.read()), {"error": "vk_track_unavailable"})
                                continue
                            self.assertEqual(response.status, 200)
                            self.assertEqual(response.version, 11)
                            self.assertEqual(response.getheader("Transfer-Encoding"), "chunked")
                            self.assertIsNone(response.getheader("Content-Length"))
                            if result:
                                with self.assertRaises(IncompleteRead) as truncated:
                                    response.read()
                                self.assertEqual(truncated.exception.partial, payload)
                            else:
                                self.assertEqual(response.read(), payload)
                        finally:
                            conn.close()

    def test_disallowed_streams(self):
        self.vk.import_token(TOKEN)
        for url in (f"{CDN}/clip.mp3?access_token={TOKEN}", f"{CDN}/{TOKEN}/clip.mp3",
                    "https://vkuseraudio.ru.example.com/clip.mp3", "http://cs.vkuseraudio.ru/clip.mp3",
                    "https://cs.vkuseraudio.ru:8443/clip.mp3", "https://192.0.2.1/clip.mp3",
                    "https://someone@cs.vkuseraudio.ru/clip.mp3"):
            self.api.url = url
            with self.subTest(url=url), self.assertRaises(MusicError):
                self.vk.stream("321_12")

    def test_hls_rewriting_and_denials(self):
        src = CDN + "/index.m3u8"
        hls = HLS(src)
        master = b'#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=64000\nsub/index.m3u8\n'
        self.assertIn(b"/1/index.m3u8", hls.manifest(src, master))
        playlist = (b'#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI="track.key"\n#EXTINF:4,\n'
                    b'track.ts\n#EXT-X-ENDLIST\n')
        rewritten = hls.manifest(src, playlist)
        self.assertIn(b'URI="/2/key.bin"', rewritten)
        self.assertIn(b"/3/segment.ts", rewritten)
        self.assertTrue(media_url(hls.urls[2][0]))
        for denied in (b'METHOD=SAMPLE-AES', b'URI="https://127.0.0.1/key"',
                       b'URI="http://cs.vkuseraudio.ru/key"', b'KEYFORMAT="com.apple.streamingkeydelivery"',
                       b'URI="https://cs.vkuseraudio.ru/key?access_token=secret"'):
            extra = (playlist.replace(b"METHOD=AES-128", denied) if denied.startswith(b"METHOD=") else
                     playlist.replace(b'URI="track.key"', denied + b',URI="track.key"'))
            with self.subTest(denied=denied), self.assertRaises(ValueError):
                hls.manifest(src, extra)

    def test_hls_retries_one_temporary_failure_and_only_returns_complete_segment(self):
        source = CDN + "/index.m3u8"
        segment = CDN + "/track.ts"
        audio = b"complete audio segment"
        for first in (HTTPError(segment, 502, "temporary", {}, io.BytesIO()),
                      hls_body(b"truncated", length=len(audio)), ConnectionResetError()):
            with self.subTest(first=type(first)):
                calls = []

                def opener(url, timeout):
                    self.assertEqual(url, segment)
                    self.assertGreater(timeout, 0)
                    self.assertLessEqual(timeout, 6)
                    calls.append(url)
                    if len(calls) == 1:
                        if isinstance(first, OSError):
                            raise first
                        return first
                    return hls_body(audio)

                hls = HLS(source, opener)
                self.assertEqual(hls.resource(hls.path(segment, "segment.ts")), (audio, "application/octet-stream"))
                self.assertEqual(calls, [segment, segment])

    def test_hls_does_not_retry_forbidden_or_exhausted_deadline(self):
        source = CDN + "/index.m3u8"
        segment = CDN + "/track.ts"
        for status, elapsed in ((403, 0), (502, 7)):
            with self.subTest(status=status):
                clock = 0
                calls = []

                def reject(url, timeout):
                    nonlocal clock
                    calls.append((url, timeout))
                    clock += elapsed
                    raise HTTPError(url, status, "unavailable", {}, io.BytesIO())

                with patch("music_vk_relay.time.monotonic", side_effect=lambda: clock):
                    hls = HLS(source, reject)
                    with self.assertRaises(OSError):
                        hls.resource(hls.path(segment, "segment.ts"))
                self.assertEqual(calls, [(segment, 6)])

    def test_hls_uses_remaining_deadline_and_does_not_repeat_second_failure(self):
        source = CDN + "/index.m3u8"
        segment = CDN + "/track.ts"
        clock = 0
        timeouts = []

        def truncate(_url, timeout):
            nonlocal clock
            timeouts.append(timeout)
            clock += 5 if len(timeouts) == 1 else 0
            return hls_body(b"truncated", length=100)

        with patch("music_vk_relay.time.monotonic", side_effect=lambda: clock):
            hls = HLS(source, truncate)
            with self.assertRaises(OSError):
                hls.resource(hls.path(segment, "segment.ts"))
        self.assertEqual(timeouts, [6, 2])

    def test_ffmpeg_receives_permanent_hls_rejection_as_403(self):
        source = CDN + "/index.m3u8"
        calls = []

        def reject(url, timeout):
            self.assertLessEqual(timeout, 6)
            calls.append(url)
            raise HTTPError(url, 403, "forbidden", {}, io.BytesIO())

        @contextmanager
        def fake_ffmpeg(args, **_kwargs):
            endpoint = args[args.index("-i") + 1]
            with self.assertRaises(HTTPError) as denied:
                urlopen(endpoint, timeout=2)
            self.assertEqual(denied.exception.code, 403)
            denied.exception.close()
            yield SimpleNamespace(stdout=io.BytesIO(), poll=lambda: 0, kill=lambda: None)

        with (patch("music_vk_relay.shutil.which", return_value="ffmpeg"),
              patch("music_vk_relay.HLS", side_effect=lambda url: HLS(url, reject)),
              patch("music_vk_relay.subprocess.Popen", side_effect=fake_ffmpeg)):
            relay = VKRelay("https://petbox.example", "ffmpeg")
            with relay.stream(source):
                pass
        self.assertEqual(calls, [source])

    def test_mp3_seek_range_can_start_while_first_cdn_request_waits(self):
        started = threading.Event()
        release = threading.Event()
        first_received = []

        def open_cdn(request, timeout):
            first = request.get_header("Range") == "bytes=0-"
            if first:
                started.set()
                if not release.wait(5):
                    raise TimeoutError("original request was not released")
            body = io.BytesIO(b"first" if first else b"tail")
            body.status = 206
            body.headers = {"Content-Length": "5" if first else "4"}
            return body

        @contextmanager
        def fake_ffmpeg(args, **_kwargs):
            endpoint = args[args.index("-i") + 1]

            def first_request():
                request = Request(endpoint, headers={"Range": "bytes=0-"})
                with urlopen(request, timeout=5) as response:
                    first_received.append(response.read())

            first = threading.Thread(target=first_request)
            first.start()
            try:
                self.assertTrue(started.wait(2))
                request = Request(endpoint, headers={"Range": "bytes=500-"})
                with urlopen(request, timeout=2) as response:
                    self.assertEqual((response.status, response.read()), (206, b"tail"))
            finally:
                release.set()
                first.join()
            self.assertEqual(first_received, [b"first"])
            yield SimpleNamespace(stdout=io.BytesIO(), poll=lambda: 0, kill=lambda: None)

        with patch("music_vk_relay.shutil.which", return_value="ffmpeg"), \
                patch("music_vk.build_opener", return_value=SimpleNamespace(open=open_cdn)), \
                patch("music_vk_relay.subprocess.Popen", side_effect=fake_ffmpeg):
            relay = VKRelay("https://petbox.example", "ffmpeg")
            with relay.seek_stream(CDN + "/track.mp3", False, 32):
                pass

    @unittest.skipUnless(os.environ.get("PETBOX_TEST_FFMPEG"), "FFmpeg unavailable")
    def test_hls_transcodes_with_ffmpeg(self):
        ffmpeg = os.environ["PETBOX_TEST_FFMPEG"]
        tmp = self.path.parent
        key = tmp / "key.bin"
        key.write_bytes(b"0123456789abcdef")
        key_info = tmp / "keys.txt"
        key_info.write_text("key.bin\n" + str(key) + "\n", encoding="utf-8")
        subprocess.run([ffmpeg, "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i", "sine=frequency=440",
                        "-t", "2", "-c:a", "aac", "-hls_time", "1", "-hls_key_info_file", str(key_info),
                        "-f", "hls", str(tmp / "index.m3u8")], check=True)
        requests = []

        def open_cdn(url, timeout):
            self.assertTrue(media_url(url))
            requests.append(url)
            return hls_body((tmp / urlsplit(url).path.rsplit("/", 1)[-1]).read_bytes())

        relay = VKRelay("https://petbox.example", ffmpeg)
        with patch("music_vk_relay.HLS", side_effect=lambda url: HLS(url, open_cdn)):
            with relay.stream(CDN + "/index.m3u8") as response:
                audio = response.read()
        self.assertGreater(len(audio), 16000)
        self.assertEqual(audio[:3], b"ID3")
        self.assertIn(CDN + "/key.bin", requests)


if __name__ == "__main__":
    unittest.main()
