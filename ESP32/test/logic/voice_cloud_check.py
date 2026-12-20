import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
from pathlib import Path
import struct
import sys
import threading
import unittest
from unittest.mock import patch
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server" / "VoiceGateway"))
import voice_cloud
from Messages.message_server import RequestError


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.path, self.headers, body))
        status, response = self.server.response
        self.send_response(status)
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


class FixtureConnection(voice_cloud.ResponseSocket, http.client.HTTPConnection):
    pass


def fixture_wav(pcm=b"\x01\x00\x02\x00" * 800):
    output = io.BytesIO()
    with wave.open(output, "wb") as target:
        target.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        target.writeframes(pcm)
    return output.getvalue()


class CloudVoiceTest(unittest.TestCase):
    def setUp(self):
        self.server = HTTPServer(("127.0.0.1", 0), Fixture)
        self.server.requests = []
        self.server.response = (200, b"")
        worker = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.01})
        worker.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(self.server.shutdown)
        endpoint = patch.object(voice_cloud, "CloudConnection", side_effect=lambda *args, **kwargs:
                                FixtureConnection(*self.server.server_address, **kwargs))
        self.connection = endpoint.start()
        self.addCleanup(endpoint.stop)
        with patch.dict(voice_cloud.os.environ, {"PETBOX_TEST_KEY": "fixture"}):
            self.cloud = voice_cloud.CloudVoice({"key_env": "PETBOX_TEST_KEY"})

    def test_speech_multipart_and_normalization(self):
        self.server.response = (200, json.dumps({"text": "Включи «Ёлочку»!"}).encode())
        self.assertEqual(self.cloud.recognize(fixture_wav()), "включи ёлочку")
        path, headers, body = self.server.requests[-1]
        self.assertEqual(path, "/v1/audio/transcriptions")
        self.assertEqual(headers["Authorization"], "Bearer fixture")
        self.assertEqual(headers.get_content_type(), "multipart/form-data")
        self.assertIn(b'name="language"\r\n\r\nru', body)
        self.assertIn(b"name=\"file\"; filename=\"speech.wav\"", body)
        self.assertIn(fixture_wav(), body)

    def test_groq_transcription_uses_its_own_host_key_and_model(self):
        with patch.dict(voice_cloud.os.environ, {"GROQ_API_KEY": "groq-fixture"}):
            groq = voice_cloud.GroqTranscription({})
        self.server.response = (200, json.dumps({"text": "Таймер на пять минут."}).encode())
        self.assertEqual(groq.recognize(fixture_wav()), "таймер на пять минут")
        self.assertEqual(self.connection.call_args.args[0], "api.groq.com")
        path, headers, body = self.server.requests[-1]
        self.assertEqual(path, "/openai/v1/audio/transcriptions")
        self.assertEqual(headers["Authorization"], "Bearer groq-fixture")
        self.assertIn(b'name="model"\r\n\r\nwhisper-large-v3-turbo', body)
        self.server.response = (429, b"{}")
        with self.assertRaisesRegex(RequestError, "^stt_cloud_failed$"):
            groq.recognize(fixture_wav())

    def test_cloud_rejects_constant_pcm_before_request(self):
        for pcm in (bytes(32000), b"\x1e\x00" * 16000):
            self.assertEqual(self.cloud.recognize(fixture_wav(pcm)), "")
        self.assertEqual(self.server.requests, [])

    def test_chat_translates_local_prompt_to_remote_schema(self):
        self.server.response = (200, b'{"choices": []}')
        result = self.cloud.chat({"model": "local", "max_tokens": 128, "chat_template_kwargs": {}, "messages": []})
        self.assertEqual(json.loads(result), {"choices": []})
        path, _, body = self.server.requests[-1]
        payload = json.loads(body)
        self.assertEqual(path, "/v1/chat/completions")
        self.assertEqual(payload, {"model": "gpt-4o-mini", "max_completion_tokens": 128, "messages": []})

    def test_hosted_web_search_uses_question_and_keeps_citations(self):
        self.cloud.web_search_model = "gpt-4.1-mini"
        self.server.response = (200, json.dumps({"status": "completed", "output": [
            {"type": "web_search_call"},
            {"type": "message", "role": "assistant", "content": [
                {"type": "output_text", "text": "Релиз в мае.", "annotations": [
                    {"type": "url_citation", "url": "https://example.com/news", "title": "Издатель"},
                    {"type": "url_citation", "url": "javascript:alert(1)", "title": "Недопустимый адрес"},
                ]},
            ]},
        ]}).encode())
        answer, sources = self.cloud.search("Когда выйдет игра?", (("Поговорим об игре", "Давай."),))
        self.assertEqual(answer, "Релиз в мае.")
        self.assertEqual(sources, [{"url": "https://example.com/news", "title": "Издатель"}])
        path, _, body = self.server.requests[-1]
        self.assertEqual(path, "/v1/responses")
        payload = json.loads(body)
        self.assertEqual(payload["tools"], [{"type": "web_search"}])
        self.assertEqual(payload["tool_choice"], "required")
        self.assertEqual(payload["input"][-1], {"role": "user", "content": "Когда выйдет игра?"})
        self.assertFalse(payload["store"])
        self.assertEqual(self.connection.call_args.kwargs["timeout"], voice_cloud.SEARCH_TIMEOUT_SECONDS)

    def test_hosted_web_search_rejects_incomplete_output(self):
        self.server.response = (200, b'{"status":"incomplete","output":[]}')
        with self.assertRaisesRegex(RequestError, "^web_search_failed$"):
            self.cloud.search("контрольный запрос")

    def test_synthesis_converts_pcm_for_board(self):
        self.server.response = (200, struct.pack("<hhh", 300, 600, 900) * 5)
        audio, duration = self.cloud.synthesize("Привет")
        with wave.open(io.BytesIO(audio), "rb") as wav:
            self.assertEqual((wav.getframerate(), wav.getnchannels(), wav.getsampwidth()), (16000, 1, 2))
            self.assertEqual(wav.getnframes(), 10)
            self.assertEqual(struct.unpack("<hh", wav.readframes(2)), (400, 800))
        self.assertEqual(duration, 10 / 16000)
        path, _, body = self.server.requests[-1]
        self.assertEqual(path, "/v1/audio/speech")
        self.assertEqual(json.loads(body)["response_format"], "pcm")

    def test_synthesis_extends_pcm_limit_only_when_requested(self):
        self.server.response = (200, struct.pack("<hhh", 300, 600, 900) * (21 * 8000))
        with self.assertRaisesRegex(RequestError, "^tts_failed$"):
            self.cloud.synthesize("Длинный ответ")
        audio, duration = self.cloud.synthesize("Длинный ответ", max_seconds=60)
        self.assertEqual(duration, 21)
        with wave.open(io.BytesIO(audio), "rb") as wav:
            self.assertEqual(wav.getnframes(), 21 * 16000)
            self.assertEqual(struct.unpack("<hh", wav.readframes(2)), (400, 800))

    def test_upstream_errors_are_bounded_and_do_not_disclose_body(self):
        self.server.response = (401, b"provider diagnostic")
        with self.assertRaisesRegex(RequestError, "^stt_cloud_failed$"):
            self.cloud.recognize(fixture_wav())
        self.server.response = (200, b"x" * (voice_cloud.MAX_TEXT_BYTES + 1))
        with self.assertRaisesRegex(RequestError, "^model_cloud_failed$"):
            self.cloud.chat({"max_tokens": 128})
        self.server.response = (200, b"x")
        with self.assertRaisesRegex(RequestError, "^tts_failed$"):
            self.cloud.synthesize("Привет")


if __name__ == "__main__":
    unittest.main()
