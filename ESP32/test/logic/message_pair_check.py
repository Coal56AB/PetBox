"""Проверка HTTP-контракта согласия пары на временном локальном архиве."""

import base64
import concurrent.futures
import functools
import http.client
import io
import json
import sys
import tempfile
import threading
import unittest
import wave
from pathlib import Path


sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server"))
sys.dont_write_bytecode = True
from Messages import message_server as server_module


def example_wav():
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as audio:
        audio.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        audio.writeframes(b"\x11\x00" * 160)
    return buffer.getvalue()


class PairCheck(unittest.TestCase):
    def setUp(self):
        data = tempfile.TemporaryDirectory()
        self.addCleanup(data.cleanup)
        self.directory = Path(data.name)
        self.archive = server_module.Archive(self.directory)
        self.server = server_module.BoundedHttpServer(("127.0.0.1", 0), server_module.Handler)
        self.server.archive = self.archive
        self.server.devices = {
            "a": {"peer": "b", "token": "token-a", "inbox": "test/a"},
            "b": {"peer": "a", "token": "token-b", "inbox": "test/b"},
            "c": {"peer": "d", "token": "token-c", "inbox": "test/c"},
            "d": {"peer": "c", "token": "token-d", "inbox": "test/d"},
        }
        thread = threading.Thread(target=self.server.serve_forever)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def request(self, device, method, path, body=None, revision=None):
        token = base64.b64encode(f"{device}:token-{device}".encode()).decode()
        headers = {"Authorization": f"Basic {token}"}
        if isinstance(body, dict):
            headers["Content-Type"] = "application/json"
            body = json.dumps(body).encode()
        if isinstance(body, bytes) and path.endswith("/audio"):
            headers["Content-Type"] = "audio/wav"
        if revision is not None:
            headers["X-PetBox-Pair-Revision"] = str(revision)
        conn = http.client.HTTPConnection(*self.server.server_address, timeout=5)
        try:
            conn.request(method, path, body=body, headers=headers)
            response = conn.getresponse()
            payload = response.read()
            if response.getheader("Content-Type").startswith("application/json"):
                payload = json.loads(payload)
            return response.status, payload
        finally:
            conn.close()

    def consent(self, device, revision, allow=True):
        return self.request(device, "PUT", "/pair", {"revision": revision, "consent": allow})

    @staticmethod
    def message(id):
        return {"version": 1, "id": id, "sender_id": "a", "recipient_id": "b", "type": "message",
                "audio_id": id, "duration_ms": 10, "created_at": 1}

    def test_strict_lifecycle(self):
        get_a = functools.partial(self.request, "a", "GET")
        get_b = functools.partial(self.request, "b", "GET")
        post = functools.partial(self.request, "a", "POST", "/messages")
        put = functools.partial(self.request, "a", "PUT")
        self.assertEqual(get_a("/pair"), (200, {"peer": "b", "revision": 0, "consent": False, "peer_consent": False}))
        self.assertEqual(self.request("unknown", "GET", "/pair")[0], 401)
        self.assertEqual(get_b("/messages")[0], 403)
        self.assertEqual(self.consent("a", 0)[1]["peer_consent"], False)
        self.assertEqual(self.consent("b", 0), (409, {"peer": "a", "revision": 1, "consent": False, "peer_consent": True}))
        self.assertEqual(post(self.message("memo"), 1)[0], 403)
        self.assertEqual(self.consent("b", 1)[1]["revision"], 2)
        wav = example_wav()
        self.assertEqual(put("/messages/memo/audio", wav)[0], 400)
        self.assertEqual(put("/messages/memo/audio", wav, 1)[0], 409)
        self.assertEqual(put("/messages/memo/audio", wav, 2)[0], 201)
        self.assertEqual(post(self.message("memo"), 2)[0], 201)
        self.assertEqual(post(self.message("memo"), 2)[0], 200)
        self.assertEqual(get_b("/messages/memo/audio"), (200, wav))
        self.assertEqual(put("/messages/pending/audio", wav, 2)[0], 201)

        self.assertEqual(self.consent("a", 2, False)[1]["revision"], 3)
        self.assertEqual(self.consent("b", 2)[0], 409)
        for path in ("/messages", "/messages/memo", "/messages/memo/audio"):
            self.assertEqual(get_b(path)[0], 403)
        self.assertEqual(post(self.message("pending"), 2)[0], 403)
        self.assertEqual(self.request("b", "POST", "/messages/memo/received")[0], 403)
        self.server.archive = server_module.Archive(self.directory)
        self.assertEqual(get_a("/pair")[1]["revision"], 3)
        self.assertEqual(self.consent("b", 3)[1]["revision"], 4)
        self.assertEqual(self.consent("a", 4)[1]["revision"], 5)
        self.assertEqual(get_b("/messages/memo/audio"), (200, wav))
        self.assertEqual(post(self.message("pending"), 2)[0], 409)
        self.assertEqual(post(self.message("pending"), 5), (409, {"error": "audio_revision"}))
        self.assertEqual(put("/messages/pending/audio", wav, 2)[0], 409)
        self.assertEqual(put("/messages/pending/audio", wav, 5)[0], 200)
        self.assertEqual(post(self.message("pending"), 5)[0], 201)
        self.assertEqual(self.request("b", "POST", "/messages/pending/received")[0], 200)
        self.assertEqual(post(self.message("pending"), 5), (200, {"id": "pending", "state": "device_saved"}))
        self.consent("c", 0)
        self.consent("d", 1)
        self.assertEqual(self.request("c", "GET", "/messages/pending/audio")[0], 404)
        with self.archive.database() as db:
            rows = db.execute("SELECT topic,body FROM outbox ORDER BY seq").fetchall()
        self.assertEqual([(row["topic"], row["body"]) for row in rows],
                         [("test/" + topic, server_module.PAIR_SIGNAL if pairing else server_module.CHANGE_SIGNAL)
                          for topic, pairing in (("b", True), ("a", True), ("b", False), ("a", False), ("b", True),
                                                 ("a", True), ("b", True), ("b", False), ("a", False),
                                                 ("d", True), ("c", True))])

    def test_concurrent_revision(self):
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda device: self.consent(device, 0), ("a", "b")))
        self.assertEqual(sorted(status for status, _ in results), [200, 409])
        self.assertTrue(all(body["revision"] == 1 for _, body in results))
        self.assertEqual(self.request("a", "GET", "/messages")[0], 403)

    def test_pair_notification_survives_restart_and_matches_peer_topic(self):
        self.assertEqual(self.consent("a", 0)[0], 200)
        self.assertEqual(self.consent("a", 1)[0], 200)
        self.assertEqual(self.consent("b", 0)[0], 409)
        self.assertEqual(self.consent("b", 1)[0], 200)
        self.assertEqual(self.consent("a", 2, False)[0], 200)
        failed = threading.Event()
        attempts = []

        def unavailable(topic, signal):
            attempts.append((topic, signal))
            failed.set()
            return False

        self.server.archive.publish_pending(unavailable, failed)
        self.assertEqual(attempts, [("test/b", server_module.PAIR_SIGNAL)])
        self.server.archive = server_module.Archive(self.directory)

        stopped = threading.Event()
        published = []

        def capture(topic, signal):
            published.append((topic, signal))
            if len(published) == 3:
                stopped.set()
            return True

        worker = threading.Thread(target=self.server.archive.publish_pending, args=(capture, stopped))
        worker.start()
        worker.join(timeout=3)
        stopped.set()
        worker.join()
        self.assertEqual(published, [(topic, server_module.PAIR_SIGNAL) for topic in ("test/b", "test/a", "test/b")])
        with self.server.archive.database() as db:
            self.assertEqual(db.execute("SELECT COUNT(*) FROM outbox").fetchone()[0], 0)

    def test_failed_mqtt_topic_does_not_block_other_topics(self):
        archive = self.server.archive
        with archive.database(write=True) as db:
            db.executemany("INSERT INTO outbox(topic,body) VALUES(?, ?)", [
                ("test/b", server_module.PAIR_SIGNAL),
                ("test/b", server_module.CHANGE_SIGNAL),
                ("test/d", server_module.CHANGE_SIGNAL),
            ])
        stopped = threading.Event()
        attempts = []

        def publish(topic, signal):
            attempts.append((topic, signal))
            if len(attempts) >= 4:
                stopped.set()
            return len(attempts) > 1

        worker = threading.Thread(target=archive.publish_pending, args=(publish, stopped))
        worker.start()
        try:
            worker.join(timeout=5)
        finally:
            stopped.set()
            worker.join()
        self.assertEqual(attempts, [
            ("test/b", server_module.PAIR_SIGNAL),
            ("test/d", server_module.CHANGE_SIGNAL),
            ("test/b", server_module.PAIR_SIGNAL),
            ("test/b", server_module.CHANGE_SIGNAL),
        ])
        with archive.database() as db:
            self.assertEqual(db.execute("SELECT COUNT(*) FROM outbox").fetchone()[0], 0)

    def test_legacy_config(self):
        self.server.archive = server_module.Archive(self.directory, consent_required=False)
        self.assertEqual(self.request("a", "PUT", "/messages/memo/audio", example_wav())[0], 201)
        self.assertEqual(self.request("a", "POST", "/messages", self.message("memo"))[0], 201)
        self.assertEqual(self.consent("a", 0, False)[1]["revision"], 1)
        self.assertEqual(self.request("b", "GET", "/messages/memo")[0], 403)

    def test_strict_migration(self):
        self.server.archive = server_module.Archive(self.directory, consent_required=False)
        wav = example_wav()
        self.assertEqual(self.request("a", "PUT", "/messages/old/audio", wav)[0], 201)
        self.assertEqual(self.request("a", "POST", "/messages", self.message("old"))[0], 201)
        # Прежняя очередь хранила полное тело сообщения.
        with self.archive.database(write=True) as db:
            db.execute("UPDATE outbox SET body = ?", (b'{"text":"private"}',))
        self.server.archive = server_module.Archive(self.directory)
        self.assertEqual(self.request("b", "GET", "/messages/old/audio")[0], 403)
        self.consent("a", 0)
        self.consent("b", 1)
        self.assertEqual(self.request("b", "GET", "/messages/old/audio"), (200, wav))
        with self.archive.database() as db:
            self.assertEqual(db.execute("SELECT body FROM outbox").fetchone()[0],
                             b'{"event":"messages_changed"}')


if __name__ == "__main__":
    unittest.main()
