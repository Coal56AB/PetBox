"""Поток MP3 из HLS VK и перемотка MP3 через локальный фильтр сетевых запросов."""

from contextlib import contextmanager
from http.client import IncompleteRead
from http.server import BaseHTTPRequestHandler, HTTPServer, ThreadingHTTPServer
import logging
import os
import re
import shutil
import socket
from ssl import SSLEOFError
import subprocess
import threading
import time
from urllib.parse import urljoin, urlsplit
from urllib.error import HTTPError, URLError
from urllib.request import Request, build_opener

from music_vk import NoRedirect, media_url
from music_yandex import MusicError, https_url, open_yandex_mp3, yandex_mp3_url


MANIFEST_LIMIT = 256 * 1024
SEGMENT_LIMIT = 16 * 1024 * 1024
PLAYBACK_SECONDS = 900
RESOURCE_SECONDS = 7
RESOURCE_IO_SECONDS = 6
TEMPORARY_HTTP = {500, 502, 503, 504}
TEMPORARY_IO = (ConnectionError, IncompleteRead, SSLEOFError, TimeoutError)
URI = re.compile(r'(?<=[,:])URI="([^"]*)"')
URI_TAGS = {"#EXT-X-KEY", "#EXT-X-MAP", "#EXT-X-MEDIA", "#EXT-X-I-FRAME-STREAM-INF"}


class HLS:
    def __init__(self, source, opener=None):
        self.opener = opener or build_opener(NoRedirect()).open
        self.urls = []
        self.ids = {}
        self.path(source, "index.m3u8")

    def path(self, url, name):
        if not media_url(url) or len(self.urls) >= 4096:
            raise ValueError("Invalid HLS resource")
        key = (url, name)
        if key not in self.ids:
            self.ids[key] = len(self.urls)
            self.urls.append(key)
        return f"/{self.ids[key]}/{name}"

    def manifest(self, url, data):
        lines = data.decode("utf-8").splitlines()
        if not lines or lines[0] != "#EXTM3U":
            raise ValueError("Invalid HLS manifest")
        if "#EXT-X-ENDLIST" not in lines and not any(line.startswith("#EXT-X-STREAM-INF:") for line in lines):
            raise ValueError("HLS playback requires VOD")
        result = []
        next_manifest = False
        for line in lines:
            line = line.strip()
            if not line:
                continue
            if not line.startswith("#"):
                name = "index.m3u8" if next_manifest else "segment.ts"
                result.append(self.path(urljoin(url, line), name))
                next_manifest = False
                continue
            tag = line.partition(":")[0]
            if tag in {"#EXT-X-DEFINE", "#EXT-X-SESSION-KEY", "#EXT-X-SESSION-DATA", "#EXT-X-CONTENT-STEERING"}:
                raise ValueError("Unsupported HLS tag")
            if tag == "#EXT-X-KEY" and (
                    not re.search(r'(?:[:,])METHOD=(?:AES-128|NONE)(?:,|$)', line) or
                    ("KEYFORMAT=" in line and not re.search(r'(?:[:,])KEYFORMAT="identity"(?:,|$)', line))):
                raise ValueError("Unsupported HLS key")
            if tag in URI_TAGS:
                name = {"#EXT-X-KEY": "key.bin", "#EXT-X-MAP": "init.mp4"}.get(tag, "index.m3u8")
                if line.count("URI=") > 1 or line.count("URI=") != len(URI.findall(line)):
                    raise ValueError("Invalid HLS URI attribute")
                line = URI.sub(lambda match: 'URI="' + self.path(urljoin(url, match[1]), name) + '"', line)
            elif "URI=" in line:
                raise ValueError("Unsupported HLS URI")
            next_manifest = next_manifest or tag == "#EXT-X-STREAM-INF"
            result.append(line)
        return ("\n".join(result) + "\n").encode("utf-8")

    def _read_resource(self, url, maximum, deadline):
        timeout = min(RESOURCE_IO_SECONDS, deadline - time.monotonic())
        if timeout <= 0:
            raise TimeoutError("HLS resource deadline")
        with self.opener(url, timeout=timeout) as result:
            lengths = result.headers.get_all("Content-Length", [])
            if len(lengths) > 1 or (lengths and not re.fullmatch(r"[0-9]{1,10}", lengths[0])):
                raise ValueError("Invalid HLS resource length")
            length = int(lengths[0]) if lengths else None
            if length is not None and length > maximum:
                raise ValueError("HLS resource limit exceeded")
            data = bytearray()
            while time.monotonic() < deadline:
                block = result.read1(65536)
                if time.monotonic() >= deadline:
                    break
                if not block:
                    if not data or (length is not None and len(data) != length):
                        raise IncompleteRead(b"")
                    return data
                data.extend(block)
                if len(data) > maximum:
                    raise ValueError("HLS resource limit exceeded")
        raise TimeoutError("HLS resource deadline")

    def _fetch_resource(self, url, maximum):
        # Обе попытки делят один срок. Повтор получает только его остаток.
        deadline = time.monotonic() + RESOURCE_SECONDS
        for _attempt in range(2):
            try:
                return self._read_resource(url, maximum, deadline)
            except HTTPError as error:
                error.close()
                if error.code not in TEMPORARY_HTTP:
                    raise
            except URLError as error:
                reason = error.reason
                temporary_dns = isinstance(reason, socket.gaierror) and reason.errno == socket.EAI_AGAIN
                if not temporary_dns and not isinstance(reason, TEMPORARY_IO):
                    raise
            except TEMPORARY_IO:
                pass
            if time.monotonic() >= deadline:
                break
        raise OSError("Temporary HLS resource failure")

    def resource(self, path):
        match = re.fullmatch(r"/([0-9]{1,4})/([a-z0-9.]+)", path)
        if match is None:
            raise ValueError("Invalid proxy path")
        url, name = self.urls[int(match[1])]
        if match[2] != name:
            raise ValueError("Invalid resource type")
        maximum = MANIFEST_LIMIT if name.endswith(".m3u8") else SEGMENT_LIMIT
        data = self._fetch_resource(url, maximum)
        if name.endswith(".m3u8"):
            return self.manifest(url, data), "application/vnd.apple.mpegurl"
        return data, "application/octet-stream"


class HLSHandler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def do_GET(self):
        try:
            data, kind = self.server.hls.resource(self.path)
        except (IndexError, ValueError):
            self.send_error(404)
            return
        except HTTPError as error:
            self.send_error(error.code if 400 <= error.code < 500 else 502)
            return
        except OSError:
            self.send_error(502)
            return
        try:
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            self.close_connection = True


class MP3Handler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def do_GET(self):
        if self.path != "/track.mp3":
            self.send_error(404)
            return
        byte_range = self.headers.get("Range")
        if byte_range and not re.fullmatch(r"bytes=[0-9]+-[0-9]*", byte_range):
            self.send_error(416)
            return
        try:
            with self.server.open_source(byte_range) as response:
                self.send_response(response.status)
                self.send_header("Content-Type", "audio/mpeg")
                for name in ("Content-Range", "Content-Length", "Accept-Ranges"):
                    if response.headers.get(name):
                        self.send_header(name, response.headers[name])
                self.end_headers()
                while True:
                    block = response.read1(65536)
                    if not block:
                        break
                    self.wfile.write(block)
        except HTTPError as error:
            error.close()
            self.send_error(502)
        except MusicError:
            self.send_error(502)
        except OSError:
            self.close_connection = True


class VKRelayOutput:
    """Distinguish a valid MP3 ending from a stopped encoder."""

    def __init__(self, process):
        self.process = process

    def _checked_end(self):
        try:
            code = self.process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            raise MusicError(502, "vk_track_unavailable") from None
        if code:
            logging.getLogger(__name__).warning("VK MP3 relay exited with status %d", code)
            raise MusicError(502, "vk_track_unavailable")

    def read1(self, size):
        data = self.process.stdout.read1(size)
        if not data:
            self._checked_end()
        return data

    def read(self, size=-1):
        data = self.process.stdout.read(size)
        if size < 0 or len(data) < size:
            self._checked_end()
        return data


class VKRelay:
    def __init__(self, origin, ffmpeg):
        if not media_url_origin(origin):
            raise ValueError("VK media origin must be a public HTTPS origin")
        self.origin = origin.rstrip("/")
        self.ffmpeg = shutil.which(ffmpeg)
        if self.ffmpeg is None:
            raise ValueError("FFmpeg executable required for VK HLS")
        # Прежний поток может закрываться, пока PetBox открывает следующий трек.
        self.playing = threading.BoundedSemaphore(2)

    def stream(self, source):
        return self._stream(source, hls=True, position_s=0)

    def seek_stream(self, source, hls, position_s):
        return self._stream(source, hls, position_s)

    def seek_yandex_stream(self, source, position_s):
        return self._stream(source, False, position_s, yandex=True)

    @contextmanager
    def _stream(self, source, hls, position_s, *, yandex=False):
        valid = yandex_mp3_url(source) if yandex else media_url(source, web_mp3=not hls)
        if not valid:
            raise MusicError(404, "yandex_stream_failed" if yandex else "vk_track_unavailable")
        if not self.playing.acquire(blocking=False):
            raise MusicError(503, "yandex_player_busy" if yandex else "vk_player_busy")
        try:
            handler = HLSHandler if hls else MP3Handler
            server_type = HTTPServer if hls else ThreadingHTTPServer
            path = "/0/index.m3u8" if hls else "/track.mp3"
            with server_type(("127.0.0.1", 0), handler) as server:
                if hls:
                    server.hls = HLS(source)
                elif yandex:
                    server.open_source = lambda byte_range: open_yandex_mp3(source, byte_range)
                else:
                    opener = build_opener(NoRedirect()).open

                    def open_source(byte_range):
                        headers = {"Range": byte_range} if byte_range else {}
                        return opener(Request(source, headers=headers), timeout=8)

                    server.open_source = open_source
                thread = threading.Thread(target=server.serve_forever, daemon=True)
                thread.start()
                try:
                    port = server.server_port
                    args = [self.ffmpeg, "-nostdin", "-loglevel", "error", "-protocol_whitelist", "http,tcp,crypto",
                            "-analyzeduration", "1000000",
                            "-rw_timeout", "8000000"]
                    if position_s and not hls:
                        args += ["-ss", str(position_s)]
                    args += ["-i", f"http://127.0.0.1:{port}{path}"]
                    # HLS input seeking rounds to a segment boundary. Decode to the requested point.
                    if position_s and hls:
                        args += ["-ss", str(position_s)]
                    args += ["-vn", "-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3", "pipe:1"]
                    env = dict(os.environ, no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
                    with subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                          stderr=subprocess.DEVNULL, env=env) as process:
                        timer = threading.Timer(PLAYBACK_SECONDS, process.kill)
                        timer.daemon = True
                        timer.start()
                        try:
                            yield process.stdout if yandex else VKRelayOutput(process)
                        finally:
                            timer.cancel()
                            if process.poll() is None:
                                process.kill()
                finally:
                    server.shutdown()
                    thread.join()
        finally:
            self.playing.release()


def media_url_origin(url):
    if not https_url(url, 384):
        return False
    parts = urlsplit(url)
    try:
        return parts.path in ("", "/") and not parts.query and parts.port != 0
    except ValueError:
        return False
