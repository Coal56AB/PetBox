"""Локальный журнал голосового шлюза без записи звука и реплик на диск."""

from collections import deque
from datetime import datetime, timezone
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from threading import Lock, Thread
import time


def timestamp():
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


class VoiceMonitor:
    def __init__(self, address, model, asr_model, llama_endpoint):
        self.started = time.monotonic()
        self.started_at = timestamp()
        self.listen = f"https://{address[0]}:{address[1]}/speech"
        self.model = model
        self.asr_model = asr_model
        self.model_port = llama_endpoint[0]
        self.events = deque(maxlen=50)
        self.lock = Lock()
        self.requests = self.errors = 0
        self.active = None
        self.last_peer = self.last_seen = None

    def begin(self, peer):
        with self.lock:
            self.requests += 1
            self.last_peer, self.last_seen = peer, timestamp()
            self.active = self.requests
            return {"id": self.requests, "time": self.last_seen, "timings": {}}

    def finish(self, event):
        with self.lock:
            self.events.append(event)
            self.active = None
            if event.get("error"):
                self.errors += 1

    def model_ready(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.model_port, timeout=0.4)
        try:
            connection.request("GET", "/health")
            return connection.getresponse().status == 200
        except (OSError, http.client.HTTPException):
            return False
        finally:
            connection.close()

    def snapshot(self):
        with self.lock:
            events = list(self.events)
            status = {
                "started_at": self.started_at,
                "uptime_seconds": int(time.monotonic() - self.started),
                "listen": self.listen,
                "asr_model": self.asr_model,
                "last_peer": self.last_peer,
                "last_seen": self.last_seen,
                "requests": self.requests,
                "errors": self.errors,
                "active": self.active,
            }
        status["model_ready"] = self.model_ready()
        return {"events": events, "model": self.model, "status": status}


class MonitorHandler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(2)

    def log_message(self, _format, *_args):
        pass

    def do_GET(self):
        port = self.server.server_port
        if self.headers.get("Host") not in (f"127.0.0.1:{port}", f"localhost:{port}"):
            self.send_error(403)
            return
        if self.path == "/":
            content = self.server.page
            media = "text/html; charset=utf-8"
        elif self.path == "/events":
            content = json.dumps(self.server.monitor.snapshot(), ensure_ascii=False).encode("utf-8")
            media = "application/json; charset=utf-8"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.end_headers()
        self.wfile.write(content)


def start_monitor(port, monitor):
    page = Path(__file__).with_name("voice_monitor.html").read_bytes()
    server = ThreadingHTTPServer(("127.0.0.1", port), MonitorHandler)
    server.monitor = monitor
    server.page = page
    worker = Thread(target=server.serve_forever, daemon=True)
    worker.start()
    return server
