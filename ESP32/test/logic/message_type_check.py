"""Проверка выбора типа входящего сообщения на сервере PetBox."""

import concurrent.futures
import io
import json
import sys
import tempfile
import unittest
import wave
from pathlib import Path

from message_pair_check import server_module


def original_wav():
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        stream.writeframes(b"\x18\x00" * 160)
    return buffer.getvalue()


class MessageTypeCheck(unittest.TestCase):
    def setUp(self):
        data = tempfile.TemporaryDirectory()
        self.addCleanup(data.cleanup)
        self.directory = Path(data.name)
        self.calls = self.directory / "recognizer.calls"
        self.wav = original_wav()

    def command(self, output="Луна, с днём рождения!"):
        code = ("import sys,pathlib;"
                f"assert sys.stdin.buffer.read() == {self.wav!r};"
                "with_open=pathlib.Path(sys.argv[1]).open('ab');"
                "with_open.write(b'x');with_open.close();"
                f"sys.stdout.buffer.write({output.encode('utf-8')!r})")
        return [sys.executable, "-c", code, str(self.calls)]

    def archive(self, command=None, tts=None):
        return server_module.Archive(self.directory, tts_command=tts, stt_command=command)

    @staticmethod
    def active(archive):
        archive.update_pair("one", "two", 0, True)
        archive.update_pair("two", "one", 1, True)

    @staticmethod
    def message(id, kind="auto", text=None, audio=True):
        draft = {"version": 1, "id": id, "sender_id": "one", "recipient_id": "two",
                 "created_at": 1, "type": kind, "text": text,
                 "audio_id": id if audio else None, "duration_ms": 10 if audio else 0}
        return server_module.validate_metadata(json.dumps(draft).encode(), "one", "two")

    def save_audio(self, archive, message):
        archive.stage_audio(message["id"], "one", "two", self.wav, 2)
        return archive.store(message, "test/two", 2)

    def stored(self, archive, id):
        return archive.state(id, "two", "one")["message"]

    def test_explicit_text_and_manual_type(self):
        archive = self.archive(self.command())
        self.active(archive)
        for id, kind, text, expected in (
            ("wish", "auto", "  Луна, С днём рождения!  ", "wish"),
            ("ordinary", "auto", "Позвони после работы.", "message"),
            ("negated", "auto", "Я не желаю спорить.", "message"),
            ("manual_message", "message", "Поздравляю!", "message"),
            ("manual_wish", "wish", "Забери ключи.", "wish"),
        ):
            message = self.message(id, kind, text, audio=id != "wish")
            if message["audio_id"]:
                self.save_audio(archive, message)
            else:
                self.assertEqual(archive.store(message, "test/two", 2), (True, "server_saved"))
            stored = self.stored(archive, id)
            self.assertEqual((stored["type"], stored["text"]), (expected, text))
        self.save_audio(archive, self.message("manual_audio", "wish"))
        self.assertEqual(self.stored(archive, "manual_audio")["type"], "wish")
        self.assertFalse(self.calls.exists())

    def test_recognition_once_with_repeat_restart_and_consent(self):
        archive = self.archive(self.command())
        self.active(archive)
        message = self.message("voice")
        archive.stage_audio("voice", "one", "two", self.wav, 2)
        with self.assertRaises(server_module.RequestError) as stale:
            archive.store(message, "test/two", 1)
        self.assertEqual(stale.exception.status, 409)
        self.assertFalse(self.calls.exists())
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda _: archive.store(message, "test/two", 2), range(2)))
        self.assertEqual(sorted(results), [(False, "server_saved"), (True, "server_saved")])
        self.assertEqual(self.stored(archive, "voice")["type"], "wish")
        self.assertIsNone(self.stored(archive, "voice")["text"])
        self.assertEqual(archive.download("voice", "two", "one").read_bytes(), self.wav)
        archive.received("voice", "two", "one")

        reopened = self.archive(self.command("Обычный разговор"))
        self.assertEqual(reopened.store(message, "test/two", 2), (False, "device_saved"))
        with self.assertRaises(server_module.RequestError) as changed:
            reopened.store(self.message("voice", "wish"), "test/two", 2)
        self.assertEqual(changed.exception.status, 409)
        reopened.update_pair("two", "one", 2, False)
        with self.assertRaises(server_module.RequestError) as revoked:
            reopened.store(message, "test/two", 2)
        self.assertEqual(revoked.exception.status, 403)
        self.assertEqual(self.calls.read_bytes(), b"x")

    def test_recognition_failures_keep_wav(self):
        archive = self.archive()
        self.active(archive)
        self.save_audio(archive, self.message("unconfigured"))
        self.assertEqual(self.stored(archive, "unconfigured")["type"], "message")
        original_timeout = server_module.STT_TIMEOUT
        server_module.STT_TIMEOUT = 0.4
        try:
            for id, script in (
                ("timeout", "import time; time.sleep(20)"),
                ("encoding", r"import sys; sys.stdout.buffer.write(b'\xff')"),
                ("size", "print('x'*2000)"),
                ("exit", "raise SystemExit(4)"),
            ):
                archive = self.archive([sys.executable, "-c", script])
                self.save_audio(archive, self.message(id))
                self.assertEqual(self.stored(archive, id)["type"], "message")
                self.assertEqual(archive.download(id, "two", "one").read_bytes(), self.wav)
        finally:
            server_module.STT_TIMEOUT = original_timeout

    def test_synthesis_and_old_ordinary_retry(self):
        code = f"import sys; assert sys.stdin.buffer.read(); sys.stdout.buffer.write({self.wav!r})"
        archive = self.archive(self.command(), [sys.executable, "-c", code])
        self.active(archive)
        message = self.message("tts", text="Хорошего дня!", audio=False)
        self.assertEqual(archive.store(message, "test/two", 2), (True, "server_saved"))
        self.assertEqual(self.stored(archive, "tts")["type"], "wish")
        self.assertEqual(archive.download("tts", "two", "one").read_bytes(), self.wav)
        self.assertEqual(self.archive().store(message, "test/two", 2), (False, "server_saved"))
        self.assertFalse(self.calls.exists())
        # Прежняя версия сохраняла auto как обычный тип вместе с исходным WAV.
        self.save_audio(archive, self.message("old", "message"))
        self.assertEqual(archive.store(self.message("old"), "test/two", 2), (False, "server_saved"))
        self.assertFalse(self.calls.exists())


if __name__ == "__main__":
    unittest.main()
