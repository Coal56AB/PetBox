import base64
import io
import http.client
from email.message import Message
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, Mock, patch
from urllib.parse import quote
import wave


sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server" / "VoiceGateway"))
import voice_gateway as gateway
import voice_llm
from voice_piper import PiperSynthesizer
from voice_silero import GenderSynthesizer, synthesis_input
from voice_monitor import technical_trace
from voice_music import ACCOUNTS_HEADER, VoiceDecision, VoiceStep, command_from_model, correct_music_service, model_result


class SpeechStreamTest(unittest.TestCase):
    def test_persistent_voice_trace_contains_only_technical_fields(self):
        event = {"id": 7, "time": "2026-12-23T12:00:00Z", "dialogue_entry": "quiet_wake",
                 "request_bytes": 75776, "response_status": 408, "error": "speech_stream_timeout",
                 "timings": {"upload_ms": 15438}, "transcript": "private", "device_facts": {"name": "private"},
                 "model_raw": "private", "spoken_answer": "private"}
        trace = technical_trace(event)
        self.assertEqual(trace["request_bytes"], 75776)
        self.assertEqual(trace["error"], "speech_stream_timeout")
        self.assertEqual(trace["timings"], {"upload_ms": 15438})
        self.assertNotIn("private", json.dumps(trace))
        self.assertEqual(technical_trace({"error": "some secret detail"})["error"], "other")

    def setUp(self):
        self.started_recognition = threading.Event()
        self.chunks = []
        self.server = HTTPServer(("127.0.0.1", 0), gateway.SpeechHandler)
        self.server.vosk_model = object()
        self.server.conversations = gateway.Conversations()
        self.server.monitor = gateway.VoiceMonitor(self.server.server_address, "petbox", "vosk", None,
                                                   record_audio=True)
        recognizer = Mock()
        recognizer.AcceptWaveform.side_effect = self.accept
        recognizer.FinalResult.return_value = '{"text":"запусти таймер"}'
        self.server.recognizer_factory = Mock(return_value=recognizer)
        self.worker = threading.Thread(target=self.server.serve_forever)
        self.worker.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.worker.join)
        self.addCleanup(self.server.shutdown)

    def accept(self, pcm):
        self.chunks.append(pcm)
        self.started_recognition.set()
        return False

    def request(self, extra=b""):
        link = socket.create_connection(self.server.server_address, timeout=4)
        self.addCleanup(link.close)
        link.sendall(b"POST /speech HTTP/1.1\r\nHost: localhost\r\n"
                     b"Content-Type: application/vnd.petbox.pcm\r\nTransfer-Encoding: chunked\r\n"
                     + extra + b"\r\n")
        return link

    def response(self, link):
        response = http.client.HTTPResponse(link)
        self.addCleanup(response.close)
        response.begin()
        return response, response.read()

    def recovery_request(self, token, body=b"", extra=b""):
        link = socket.create_connection(self.server.server_address, timeout=4)
        self.addCleanup(link.close)
        headers = (b"X-PetBox-Voice-Recover: " + token.encode("ascii") + b"\r\n" +
                   b"X-PetBox-Voice-State: full\r\nX-PetBox-Conversation: new\r\n" +
                   b"X-PetBox-Reply: pcm16\r\nX-PetBox-Reply-Limit: 60\r\n" +
                   b"X-PetBox-Voice-Type: wish\r\nContent-Length: " + str(len(body)).encode("ascii") +
                   b"\r\n" + extra)
        link.sendall(b"POST /speech HTTP/1.1\r\nHost: localhost\r\n" +
                     b"Content-Type: " + gateway.STREAM_RECOVER_MEDIA.encode("ascii") + b"\r\n" +
                     headers + b"\r\n" + body)
        return link

    def test_name_wav_is_recognition_only(self):
        self.server.recognizer_factory.return_value.FinalResult.return_value = '{"text":"какаха."}'
        link = http.client.HTTPConnection(*self.server.server_address, timeout=4)
        self.addCleanup(link.close)
        pcm = gateway.pcm_wav(b"\x10\x00" * 16000)
        link.request("POST", "/speech", pcm, {"Content-Type": "application/vnd.petbox.name-wav"})
        response = link.getresponse()
        self.assertEqual(response.status, 200)
        self.assertEqual(response.read().decode(), "NAME какаха")
        self.assertIsNone(response.getheader(gateway.CONVERSATION_HEADER))
        self.assertFalse(self.server.conversations.active)

    def test_name_wav_rejects_empty_or_invalid_name(self):
        for candidate in ("", "hello", "слишком длинное имя", "имя 123"):
            with self.subTest(candidate=candidate):
                self.server.recognizer_factory.return_value.FinalResult.return_value = json.dumps({"text": candidate})
                link = http.client.HTTPConnection(*self.server.server_address, timeout=4)
                try:
                    link.request("POST", "/speech", gateway.pcm_wav(b"\x10\x00" * 16000),
                                 {"Content-Type": "application/vnd.petbox.name-wav"})
                    response = link.getresponse()
                    self.assertEqual(response.status, 422)
                    response.read()
                finally:
                    link.close()

    def test_silero_expressive_temperament_tts_is_opt_in(self):
        wav = gateway.pcm_wav(b"\x10\x00" * 16000)
        for enabled in (False, True):
            for gender in ("male", "female"):
                with self.subTest(enabled=enabled, gender=gender):
                    male, female = Mock(), Mock()
                    voice = male if gender == "male" else female
                    voice.synthesize.return_value = wav
                    self.server.piper = GenderSynthesizer(female, male, expressive_temperament=enabled)
                    link = http.client.HTTPConnection(*self.server.server_address, timeout=4)
                    self.addCleanup(link.close)
                    link.request("POST", "/speech", "Привет!".encode("utf-8"), {
                        "Content-Type": "application/vnd.petbox.tts", gateway.GENDER_HEADER: gender,
                        gateway.TEMPERAMENT_HEADER: "2"})
                    response = link.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), wav)
                    options = {"temperament": 2} if enabled and gender == "male" else {}
                    voice.synthesize.assert_called_once_with("Привет!", gender, **options)

    def test_silero_expressive_temperament_streamed_reply(self):
        self.server.cloud = Mock()
        self.server.cloud.chat.return_value = b'{"choices":[{"message":{"content":"Hello. Welcome."}}]}'
        self.server.llama_endpoint = None
        self.server.llama_model = "cloud-chat"
        self.server.recognizer_factory.return_value.FinalResult.return_value = '{"text":"расскажи короткую сказку"}'
        male, female = Mock(), Mock()
        pcm = b"\x01\x00" * 100
        male.stream_pcm.side_effect = lambda *args, **kwargs: iter([pcm])
        self.server.piper = GenderSynthesizer(female, male, expressive_temperament=True)
        link = self.request(b"X-PetBox-Gender: male\r\nX-PetBox-Temperament: 0\r\n"
                            b"X-PetBox-Reply: pcm16\r\nX-PetBox-Reply-Limit: 60\r\nX-PetBox-Reply-Stream: pcm16\r\n")
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload, pcm + bytes(4160) + pcm)
        self.assertEqual([call.kwargs for call in male.stream_pcm.call_args_list],
                         [{"temperament": 0}, {"temperament": 0}])
        female.stream_pcm.assert_not_called()

    def test_silero_expressive_temperament_preserves_rate(self):
        phrase = "Привет! Как здорово встретиться."
        normal = synthesis_input(phrase, 0.85)["ssml_text"]
        self.assertEqual(normal, '<speak><prosody rate="85%">Привет! Как здорово встретиться.</prosody></speak>')
        dry = synthesis_input(phrase, 0.85, 0)["ssml_text"]
        self.assertIn('rate="85%" pitch="-5%"', dry)
        self.assertIn('Привет.', dry)
        lively = synthesis_input(phrase, 0.85, 2)
        self.assertIn('rate="85%" pitch="+5%"', lively["ssml_text"])
        self.assertIn('*встретиться*', lively["ssml_text"])
        self.assertNotIn('**', lively["ssml_text"])
        self.assertEqual(lively["ssml_text"].count("*"), 2)
        self.assertEqual(lively["intensity"], 2)

    def test_recognition_starts_before_end_and_reply_keeps_command(self):
        link = self.request(b"X-PetBox-Reply: pcm16\r\n")
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n")
        self.assertTrue(self.started_recognition.wait(2))
        active = self.server.monitor.snapshot()["status"]
        self.assertEqual((active["active_phase"], active["active_bytes"]), ("upload", 4))
        link.sendall(b"0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(response.getheader(gateway.STREAM_CAPABILITY_HEADER), "pcm16")
        self.assertIsNone(response.getheader("X-PetBox-Reply"))
        self.assertEqual(response.getheader("Content-Type"), "text/plain; charset=utf-8")
        self.assertEqual(payload.decode(), "запусти таймер")
        self.assertEqual(self.chunks, [b"\x01\x00\x02\x00"])

    def test_piper_chunked_reply_starts_before_second_sentence(self):
        first = b"\x01\x00" * 100
        second = b"\x02\x00" * 100
        release = threading.Event()
        self.addCleanup(release.set)
        cloud = Mock()
        cloud.chat.return_value = b'{"choices":[{"message":{"content":"Hello. Welcome."}}]}'
        self.server.cloud = cloud
        self.server.llama_endpoint = None
        self.server.llama_model = "cloud-chat"
        self.server.recognizer_factory.return_value.FinalResult.return_value = '{"text":"расскажи короткую сказку"}'
        self.server.piper = Mock()

        def stream(text, gender):
            if text == "Hello.":
                yield first
            else:
                if not release.wait(3):
                    raise RuntimeError("second sentence blocked")
                yield second

        self.server.piper.stream_pcm.side_effect = stream
        link = self.request(b"X-PetBox-Reply: pcm16\r\nX-PetBox-Reply-Limit: 60\r\nX-PetBox-Reply-Stream: pcm16\r\n")
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
        response = http.client.HTTPResponse(link)
        self.addCleanup(response.close)
        response.begin()
        self.assertEqual(response.status, 200)
        self.assertTrue(response.chunked)
        self.assertEqual(response.read(len(first)), first)
        release.set()
        self.assertEqual(response.read(), bytes(4160) + second)
        self.server.piper.synthesize.assert_not_called()

    def model_provider(self, send):
        requests = []

        class Completion(BaseHTTPRequestHandler):
            def do_POST(self):
                prompt = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                requests.append(prompt)
                send(self, prompt)

            def log_message(self, *_args):
                pass

        upstream = HTTPServer(("127.0.0.1", 0), Completion)
        worker = threading.Thread(target=upstream.serve_forever)
        worker.start()
        self.addCleanup(upstream.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(upstream.shutdown)
        self.server.llama_endpoint = None
        self.server.llama_model = "fake-model"
        with patch.dict(os.environ, {"TEST_SSE_KEY": "fake-secret"}):
            self.server.llm = voice_llm.LlmPool([{
                "provider":"groq", "model":"fake-model", "key_env":"TEST_SSE_KEY", "free":True,
                "url":f"https://127.0.0.1:{upstream.server_port}/v1/chat/completions", "timeout":3}])
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"объясни почему небо голубое"}')
        self.server.piper = Mock()
        transport = patch.object(voice_llm, "CloudConnection", side_effect=lambda address, timeout: gateway.ModelConnection(address, timeout=timeout))
        transport.start()
        self.addCleanup(transport.stop)
        return requests

    @staticmethod
    def model_event(handler, text, finish=None):
        event = {"model":"fake-model", "choices":[{"delta":{"content":text}, "finish_reason":finish}]}
        handler.wfile.write(b"data: " + json.dumps(event).encode() + b"\n\n")
        handler.wfile.flush()

    @staticmethod
    def model_headers(handler):
        handler.send_response(200)
        handler.send_header("Content-Type", "text/event-stream; charset=utf-8")
        handler.end_headers()

    @staticmethod
    def model_buffered(handler, text):
        payload = json.dumps({"choices":[{"message":{"content":text}}]}).encode()
        handler.send_response(200)
        handler.send_header("Content-Type", "application/json")
        handler.send_header("Content-Length", str(len(payload)))
        handler.end_headers()
        handler.wfile.write(payload)

    def model_speech(self, streaming=True):
        headers = b"X-PetBox-Reply: pcm16\r\nX-PetBox-Conversation: new\r\n"
        if streaming:
            headers += b"X-PetBox-Reply-Limit: 60\r\nX-PetBox-Reply-Stream: pcm16\r\n"
        link = self.request(headers)
        self.model_link = link
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
        response = http.client.HTTPResponse(link)
        self.addCleanup(response.close)
        response.begin()
        return response

    def test_llm_sse_first_pcm_before_model_eof_and_full_history(self):
        release, finished = threading.Event(), threading.Event()
        first, second = b"\x01\x00" * 100, b"\x02\x00" * 100

        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Свет рас")
            self.model_event(handler, "сеивается.")
            self.model_event(handler, " ")
            if release.wait(2):
                self.model_event(handler, "Поэтому небо голубое.", "stop")
            finished.set()

        requests = self.model_provider(send)
        self.addCleanup(release.set)
        # Реальный Piper возвращает генератор с close().
        def synthesize(text, gender):
            yield first if text == "Свет рассеивается." else second
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertTrue(response.chunked)
        self.assertEqual(response.read(len(first)), first)
        self.assertFalse(finished.is_set())
        self.assertEqual(base64.b64decode(response.getheader("X-PetBox-Answer")).decode(), "ANSWER Свет рассеивается.")
        release.set()
        self.assertEqual(response.read(), bytes(4160) + second)
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Свет рассеивается. Поэтому небо голубое.")
        resumed = self.server.conversations.resume_pcm(token, 0)
        self.assertEqual(resumed[0], first + bytes(4160) + second)
        self.assertEqual(resumed[2].decode(), "ANSWER Свет рассеивается. Поэтому небо голубое.")
        self.assertEqual([prompt["stream"] for prompt in requests], [True])
        instructions = requests[0]["messages"][0]["content"]
        self.assertIn("сначала передай суть, затем содержательно объясни детали",instructions)
        self.assertIn("Не предваряй ответ словами «Коротко», «Детально»",instructions)

    def test_llm_sse_length_discards_unfinished_tail(self):
        pcm = b"\x03\x00" * 100
        spoken = []

        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Свет рассеивается. ")
            self.model_event(handler, "Небо голубое. ")
            self.model_event(handler, "Незавершённая третья мысль и", "length")

        self.model_provider(send)
        def synthesize(text, gender):
            spoken.append(text)
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(), pcm + bytes(4160) + pcm)
        self.assertEqual(spoken, ["Свет рассеивается.", "Небо голубое."])
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Свет рассеивается. Небо голубое.")

    def test_llm_sse_length_keeps_short_answer_without_punctuation(self):
        pcm = b"\x03\x00" * 100
        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Короткий ответ", "length")
        self.model_provider(send)
        def synthesize(text, gender):
            self.assertEqual(text, "Короткий ответ")
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(), pcm)
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Короткий ответ")

    def test_llm_sse_length_keeps_complete_final_sentence(self):
        pcm = b"\x03\x00" * 100
        spoken = []
        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Первая мысль. ")
            self.model_event(handler, "Вторая тоже закончена.", "length")
        self.model_provider(send)
        def synthesize(text, gender):
            spoken.append(text)
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(), pcm + bytes(4160) + pcm)
        self.assertEqual(spoken, ["Первая мысль.", "Вторая тоже закончена."])
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Первая мысль. Вторая тоже закончена.")

    def test_pcm_budget_finishes_cleanly_before_overlong_sentence(self):
        first = b"\x01\x00" * (25 * gateway.WAV_RATE)
        second = b"\x02\x00" * (30 * gateway.WAV_RATE)
        third = b"\x03\x00" * (15 * gateway.WAV_RATE)
        calls = []
        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Первая мысль. ")
            self.model_event(handler, "Вторая мысль. ")
            self.model_event(handler, "Третья мысль. ", "stop")
        self.model_provider(send)
        def synthesize(text, gender):
            calls.append(text)
            yield {"Первая мысль.":first,"Вторая мысль.":second,"Третья мысль.":third}[text]
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertTrue(response.chunked)
        expected = first + bytes(4160) + second
        self.assertEqual(response.read(), expected)
        self.assertEqual(calls, ["Первая мысль.", "Вторая мысль.", "Третья мысль."])
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Первая мысль. Вторая мысль.")
        resumed = self.server.conversations.resume_pcm(token, 0)
        self.assertEqual(resumed[0], expected)

    def test_llm_sse_broken_before_first_sentence_falls_back_without_duplication(self):
        pcm = b"\x02\x00" * 100

        def send(handler, prompt):
            if prompt["stream"]:
                self.model_headers(handler)
                self.model_event(handler, "Незавершённый текст")
            else:
                self.model_buffered(handler, "Готовый ответ.")

        requests = self.model_provider(send)
        def synthesize(text, gender):
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(), pcm)
        self.server.piper.stream_pcm.assert_called_once_with("Готовый ответ.", "female")
        self.assertEqual([prompt["stream"] for prompt in requests], [True, False])

    def test_llm_sse_unsupported_provider_retries_buffered(self):
        pcm = b"\x02\x00" * 100

        def send(handler, prompt):
            if prompt["stream"]:
                handler.send_response(415)
                handler.end_headers()
            else:
                self.model_buffered(handler, "Обычный ответ.")

        requests = self.model_provider(send)
        def synthesize(text, gender):
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        self.assertEqual(self.model_speech().read(), pcm)
        self.server.piper.stream_pcm.assert_called_once_with("Обычный ответ.", "female")
        self.assertEqual([prompt["stream"] for prompt in requests], [True, False])

    def test_llm_sse_broken_after_first_sentence_leaves_incomplete_pcm(self):
        pcm = b"\x03\x00" * 100

        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Первая фраза. ")

        requests = self.model_provider(send)
        def synthesize(text, gender):
            yield pcm
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(len(pcm)), pcm)
        with self.assertRaises(http.client.IncompleteRead):
            response.read()
        token = response.getheader(gateway.CONVERSATION_HEADER)
        self.assertIsNone(self.server.conversations.resume_pcm(token, 0))
        self.assertNotIn(token, self.server.conversations.active)
        self.assertEqual([prompt["stream"] for prompt in requests], [True])

    def test_llm_sse_old_client_uses_buffered_completion(self):
        pcm = b"\x04\x00" * 100
        requests = self.model_provider(lambda handler, prompt: self.model_buffered(handler, "Обычный ответ."))
        self.server.piper.synthesize.return_value = gateway.pcm_wav(pcm)
        response = self.model_speech(streaming=False)
        self.assertFalse(response.chunked)
        self.assertEqual(response.read(), pcm)
        self.assertEqual([prompt["stream"] for prompt in requests], [False])
        self.server.piper.stream_pcm.assert_not_called()

    def test_llm_sse_keeps_compound_action_on_buffered_path(self):
        decision = json.dumps({"steps":[{"action":"VOLUME_SET","index":50,"query":None},
                                         {"action":"TIMER_START","index":0,"query":None}], "answer":""})
        requests = self.model_provider(lambda handler, prompt: self.model_buffered(handler, decision))
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"поставь громкость на пять и запусти таймер"}')
        response = self.model_speech()
        self.assertEqual(response.read(), b"PLAN VOLUME SET 50;TIMER START")
        self.assertEqual([prompt["stream"] for prompt in requests], [False])
        self.assertIn("response_format", requests[0])
        self.server.piper.stream_pcm.assert_not_called()

    def test_llm_sse_client_cancel_keeps_complete_pcm(self):
        release = threading.Event()
        first, second = b"\x01\x00" * 100, b"\x02\x00" * 100

        def send(handler, prompt):
            self.model_headers(handler)
            self.model_event(handler, "Первая фраза. ")
            if release.wait(2):
                self.model_event(handler, "Вторая фраза.", "stop")

        requests = self.model_provider(send)
        self.addCleanup(release.set)
        def synthesize(text, gender):
            yield first if text == "Первая фраза." else second
        self.server.piper.stream_pcm.side_effect = synthesize
        response = self.model_speech()
        self.assertEqual(response.read(len(first)), first)
        token = response.getheader(gateway.CONVERSATION_HEADER)
        response.close()
        self.model_link.close()
        release.set()
        deadline = time.monotonic() + 2
        while not self.server.monitor.snapshot()["events"] and time.monotonic() < deadline:
            time.sleep(.01)
        resumed = self.server.conversations.resume_pcm(token, 100)
        self.assertEqual(resumed[0], bytes(4160) + second)
        self.assertEqual(self.server.conversations.active[token][1][-1][1], "Первая фраза. Вторая фраза.")
        self.assertEqual([prompt["stream"] for prompt in requests], [True])

    def test_hybrid_stream_uses_local_recognition_and_cloud_answer(self):
        pcm = b"\x01\x00\x02\x00"
        wav = gateway.pcm_wav(pcm)
        cloud = Mock()
        cloud.chat.return_value = b'{"choices":[{"message":{"content":"Hello."}}]}'
        cloud.synthesize.return_value = wav, 0.01
        self.server.cloud = cloud
        self.server.llama_endpoint = None
        self.server.llama_model = "cloud-chat"
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"расскажи короткую сказку"}'
        )
        link = self.request()
        link.sendall(b"4\r\n" + pcm + b"\r\n")
        self.assertTrue(self.started_recognition.wait(2))
        cloud.chat.assert_not_called()
        link.sendall(b"0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(response.getheader(gateway.STREAM_CAPABILITY_HEADER), "pcm16")
        self.assertIsNone(response.getheader("X-PetBox-Reply"))
        self.assertEqual(response.getheader("Content-Type"), "audio/wav")
        self.assertEqual(payload, wav)
        cloud.recognize.assert_not_called()
        cloud.chat.assert_called_once()
        self.assertIn("расскажи короткую сказку", cloud.chat.call_args.args[0]["messages"][-1]["content"])
        cloud.synthesize.assert_called_once_with("Hello.")

    def test_pcm_reply_preserves_caption_conversation_and_exact_audio(self):
        pcm = b"\x00\x80\xff\xff\x00\x00\xff\x7f" * 2048
        self.server.llama_endpoint = None
        self.server.llama_model = "test"
        self.server.tts_command = ["test"]
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"расскажи короткую сказку"}'
        )
        link = self.request(b"X-PetBox-Reply: pcm16\r\nX-PetBox-Conversation: new\r\n")
        with patch.object(gateway, "generate_answer", return_value="Жил кот."), \
                patch.object(gateway, "synthesize", return_value=(gateway.pcm_wav(pcm), 512)):
            link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
            response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(response.getheader("Content-Type"), "application/x-petbox-pcm16")
        self.assertEqual(response.getheader("Content-Length"), str(len(pcm)))
        self.assertEqual(response.getheader("X-PetBox-Reply"), "pcm16")
        self.assertEqual(response.getheader("X-PetBox-Voice-Type"), "message")
        self.assertEqual(base64.b64decode(response.getheader("X-PetBox-Answer")), "ANSWER Жил кот.".encode())
        self.assertRegex(response.getheader("X-PetBox-Conversation"), r"^[0-9a-f]{32}$")
        self.assertEqual(payload, pcm)

    def test_background_action_wav_wire_and_silent_rejection(self):
        pcm = b"\x01\x00" * 160
        wav = gateway.pcm_wav(pcm)
        self.server.llama_endpoint = None
        self.server.llama_model = "test"
        self.server.piper = Mock()
        for phrase, capability, synth_error, expected, spoken in (
                ("следующая", "wav", False, "следующий трек", True),
                ("поставь на паузу", "wav", False, "пауза музыки", True),
                ("можешь поставить на паузу", "wav", False, "пауза музыки", True),
                ("не ставь на паузу", "wav", False, "NO_COMMAND", False),
                ("поставь таймер на паузу", "wav", False, "NO_COMMAND", False),
                ("громкость семь", "wav", False, "PLAN VOLUME SET 70", True),
                ("следующая", None, False, "следующий трек", False),
                ("следующая", "pcm16", False, "следующий трек", False),
                ("следующая", "wav", True, "следующий трек", False),
                ("погода", "wav", False, "NO_COMMAND", False),
                ("петбокс", "wav", False, "HEARD:петбокс", False),
                ("не включай следующую", "wav", False, "NO_COMMAND", False)):
            with self.subTest(phrase=phrase, capability=capability, synth_error=synth_error):
                self.server.piper.synthesize.reset_mock()
                self.server.piper.synthesize.return_value = wav
                self.server.piper.synthesize.side_effect = ValueError("bad audio") if synth_error else None
                headers = {"Content-Type": "audio/wav", gateway.VOICE_MODE_HEADER: "music"}
                if capability is not None:
                    headers["X-PetBox-Action-Reply"] = capability
                if phrase == "петбокс":
                    headers[gateway.VOICE_WAKE_HEADER] = "transcript"
                link = http.client.HTTPConnection(*self.server.server_address, timeout=4)
                try:
                    with patch.object(gateway, "recognize", return_value=phrase),                             patch.object(gateway, "generate_answer", return_value="Сейчас сделаю!") as model:
                        link.request("POST", "/speech", wav, headers)
                        response = link.getresponse()
                        payload = response.read()
                    self.assertEqual(response.status, 200)
                    self.assertIsNone(response.getheader(gateway.CONVERSATION_HEADER))
                    if spoken:
                        self.assertEqual(response.getheader("Content-Type"), "audio/wav")
                        self.assertEqual(payload, wav)
                        self.assertEqual(base64.b64decode(response.getheader("X-PetBox-Answer")),
                                         ("ACTION " + expected).encode())
                    else:
                        self.assertEqual(response.getheader("Content-Type"), "text/plain; charset=utf-8")
                        self.assertEqual(payload, expected.encode())
                        self.assertIsNone(response.getheader("X-PetBox-Answer"))
                    self.assertEqual(self.server.piper.synthesize.called, spoken or synth_error)
                    self.assertEqual(model.called, spoken or synth_error)
                finally:
                    link.close()

    def test_long_pcm_reply_requires_both_exact_headers_and_stays_bounded(self):
        pcm = b"\x00\x80" * (60 * 16000)
        wav = gateway.pcm_wav(pcm)
        oversize = gateway.pcm_wav(pcm + b"\x01\x00")
        self.server.llama_endpoint = None
        self.server.llama_model = "test"
        self.server.tts_command = ["test"]
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"расскажи длинную сказку"}'
        )
        pcm_header = b"X-PetBox-Reply: pcm16\r\n"
        limit_header = b"X-PetBox-Reply-Limit: 60\r\n"
        for headers, audio, expected in (
                (b"", wav, False),
                (limit_header, wav, False),
                (pcm_header, wav, False),
                (pcm_header + limit_header * 2, wav, False),
                (pcm_header + b"X-PetBox-Reply-Limit: 61\r\n", wav, False),
                (pcm_header + limit_header, wav, True),
                (pcm_header + limit_header, oversize, False)):
            with self.subTest(headers=headers, audio_bytes=len(audio)):
                link = self.request(headers)
                with patch.object(gateway, "generate_answer", return_value="Жил кот."), \
                        patch.object(gateway, "synthesize", return_value=(audio, 60_000)):
                    link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
                    response, payload = self.response(link)
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("X-PetBox-Reply"), "pcm16" if expected else None)
                self.assertEqual(payload, pcm if expected else "ANSWER Жил кот.".encode())

    def test_stream_catalog_selects_track_and_reuses_snapshot(self):
        recognizer = self.server.recognizer_factory.return_value
        recognizer.FinalResult.return_value = '{"text":"включи последний трек"}'
        catalog = b"23;0;0;0\nFirst\x00Second\x00"
        header = b"X-PetBox-Voice-State: full\r\nX-PetBox-Conversation: new\r\n"
        header += f"X-PetBox-Music-Context: {len(catalog)}\r\n".encode()
        link = self.request(header)
        audio = b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n"
        link.sendall(f"{len(catalog):x}\r\n".encode() + catalog + b"\r\n" + audio)
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload, b"MUSIC SELECT 23 1")
        self.assertEqual(response.getheader(gateway.VOICE_STATE_HEADER), "ok")
        token = response.getheader(gateway.CONVERSATION_HEADER)
        link = self.request(f"X-PetBox-Voice-State: same\r\nX-PetBox-Conversation: {token}\r\n".encode())
        link.sendall(audio)
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload, b"MUSIC SELECT 23 1")
        self.assertEqual(self.chunks, [b"\x01\x00\x02\x00"] * 2)

    def test_gigaam_stream_keeps_transport_and_decodes_before_finish(self):
        self.server.recognizer_factory = None
        self.server.gigaam = Mock()
        recognizer = self.server.gigaam.stream.return_value
        def feed(pcm):
            self.accept(pcm)
            return ""

        recognizer.feed.side_effect = feed
        recognizer.finish.return_value = "запусти таймер"
        link = self.request()
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n")
        self.assertTrue(self.started_recognition.wait(2))
        recognizer.finish.assert_not_called()
        link.sendall(b"0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.getheader(gateway.STREAM_CAPABILITY_HEADER), "pcm16")
        self.assertEqual(payload.decode(), "запусти таймер")

    def test_long_stream_renews_snapshot_for_followup(self):
        recognizer = self.server.recognizer_factory.return_value
        recognizer.FinalResult.return_value = '{"text":"включи последний трек"}'
        token = "1" * 32
        catalog = {"generation": 23, "selected": 0, "order": "SINGLE", "playing": False,
                   "tracks": ["First", "Second"]}
        self.server.conversations.snapshots[token] = (120, Message(), catalog)
        headers = f"X-PetBox-Voice-State: same\r\nX-PetBox-Conversation: {token}\r\n".encode()
        now = [30]
        with patch.object(gateway.time, "monotonic", lambda: now[0]):
            link = self.request(headers)
            link.sendall(b"4\r\n\x01\x00\x02\x00\r\n")
            self.assertTrue(self.started_recognition.wait(2))
            now[0] = 170
            link.sendall(b"0\r\n\r\n")
            response, payload = self.response(link)
            self.assertEqual(response.status, 200)
            self.assertEqual(payload, b"MUSIC SELECT 23 1")
            now[0] = 175
            followup = self.request(headers)
            followup.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
            self.assertEqual(self.response(followup)[1], b"MUSIC SELECT 23 1")

    def test_stream_state_recovery_reuses_transcript_and_catalog_after_gateway_restart(self):
        conversation = "2" * 32
        catalog_wire = b"23;0;0;0\nFirst\x00Second\x00"
        self.server.conversations.snapshots[conversation] = (
            120, Message(), gateway.parse_context(catalog_wire))
        self.server.conversations.snapshots.clear()  # Имитирует потерю RAM при рестарте шлюза.
        self.server.recognizer_factory.return_value.FinalResult.return_value = (
            '{"text":"расскажи короткую сказку"}'
        )
        self.server.llama_endpoint = None
        self.server.llama_model = "test"
        self.server.tts_command = ["test"]
        answer_pcm = b"\x00\x80\xff\x7f" * 800
        stream_headers = (b"X-PetBox-Reply: pcm16\r\nX-PetBox-Reply-Limit: 60\r\n" +
                          b"X-PetBox-Voice-Type: wish\r\nX-PetBox-Voice-State: same\r\n" +
                          b"X-PetBox-Voice-Recover: 1\r\n" +
                          f"X-PetBox-Conversation: {conversation}\r\n".encode())
        with patch.object(gateway, "generate_answer", return_value="Жил кот.") as model, \
                patch.object(gateway, "synthesize", return_value=(gateway.pcm_wav(answer_pcm), 1)) as synth:
            link = self.request(stream_headers)
            link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
            response, payload = self.response(link)
            self.assertEqual(response.status, 200)
            self.assertEqual(response.getheader("Content-Type"), "text/plain")
            self.assertRegex(payload.decode("ascii"), r"^VOICE STATE REQUIRED [0-9a-f]{32}$")
            recovery_token = payload.decode("ascii").rsplit(" ", 1)[1]
            self.assertEqual(self.chunks, [b"\x01\x00\x02\x00"])
            self.assertFalse(model.called)
            self.assertFalse(synth.called)
            resume_headers = (f"X-PetBox-Music-Context: {len(catalog_wire)}\r\n" +
                              "X-PetBox-Name: %D0%A0%D1%8B%D0%B6%D0%B8%D0%BA\r\n" +
                              "X-PetBox-Schedules: 0900:0:20261205,-,-,-,-,-\r\n").encode("ascii")
            resumed, result = self.response(self.recovery_request(recovery_token, catalog_wire, resume_headers))
            self.assertEqual(resumed.status, 200)
            self.assertEqual(resumed.getheader("Content-Type"), gateway.REPLY_PCM_MEDIA)
            self.assertEqual(resumed.getheader(gateway.VOICE_TYPE_HEADER), "wish")
            self.assertEqual(resumed.getheader(gateway.VOICE_STATE_HEADER), "ok")
            self.assertRegex(resumed.getheader(gateway.CONVERSATION_HEADER), r"^[0-9a-f]{32}$")
            self.assertEqual(result, answer_pcm)
            self.assertEqual(self.chunks, [b"\x01\x00\x02\x00"])
            model.assert_called_once()
            synth.assert_called_once_with(["test"], "Жил кот.")
            _, snapshot, catalog = self.server.conversations.snapshots[resumed.getheader(gateway.CONVERSATION_HEADER)]
            self.assertEqual(catalog, gateway.parse_context(catalog_wire))
            self.assertEqual(gateway.local_facts(snapshot)["будильники"][0]["время"], "09:00")
            deadline = time.monotonic() + 2
            while len(self.server.monitor.snapshot()["events"]) < 2 and time.monotonic() < deadline:
                time.sleep(0.01)
            original_event, resumed_event = self.server.monitor.snapshot()["events"]
            self.assertEqual(original_event["transcript"], "расскажи короткую сказку")
            self.assertEqual(original_event["route"], "state_recovery")
            self.assertTrue(resumed_event["pcm_recovery"])
            self.assertEqual(resumed_event["recovery_for"], original_event["id"])
            self.assertEqual(resumed_event["transcript"], "расскажи короткую сказку")

    def test_stream_without_recovery_opt_in_keeps_missing_state_409(self):
        token = "5" * 32
        headers = (b"X-PetBox-Voice-State: same\r\n" +
                   f"X-PetBox-Conversation: {token}\r\n".encode())
        link = self.request(headers)
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 409)
        self.assertEqual(json.loads(payload), {"error": "voice_state_missing"})
        self.assertFalse(self.server.conversations.recoveries)

    def test_recovery_requires_auth_expires_and_is_single_use(self):
        auth = "Basic cGV0Ym94OmZpeHR1cmU="
        self.server.device_auth = auth.encode("ascii")
        token = self.server.conversations.retain_recovery("расскажи короткую сказку", "wish")

        unauthorized = self.recovery_request(token)
        response, _ = self.response(unauthorized)
        self.assertEqual(response.status, 401)
        self.assertIn(token, self.server.conversations.recoveries)

        expired = self.server.conversations.retain_recovery(
            "старый текст", "message", now=time.monotonic() - gateway.VOICE_RECOVERY_TTL_SECONDS - 1)
        headers = b"Authorization: " + auth.encode("ascii") + b"\r\n"
        response, _ = self.response(self.recovery_request(expired, extra=headers))
        self.assertEqual(response.status, 409)
        self.assertNotIn(expired, self.server.conversations.recoveries)

        malformed = self.server.conversations.retain_recovery("текст", "message")
        context_header = b"X-PetBox-Music-Context: 3\r\n"
        response, _ = self.response(self.recovery_request(malformed, b"bad", headers + context_header))
        self.assertEqual(response.status, 400)
        self.assertIn(malformed, self.server.conversations.recoveries)

        valid = self.server.conversations.retain_recovery("расскажи сказку", "wish")
        self.server.llama_endpoint = None
        self.server.llama_model = "test"
        self.server.tts_command = ["test"]
        with patch.object(gateway, "generate_answer", return_value="Жил кот."), \
                patch.object(gateway, "synthesize", return_value=(gateway.pcm_wav(b"\x01\x00" * 160), 1)):
            response, _ = self.response(self.recovery_request(valid, extra=headers))
            self.assertEqual(response.status, 200)
            self.assertNotIn(valid, self.server.conversations.recoveries)
            replay, _ = self.response(self.recovery_request(valid, extra=headers))
            self.assertEqual(replay.status, 409)

    def test_capability_probe_is_authenticated_and_keeps_journal_empty(self):
        auth = "Basic cGV0Ym94OmZpeHR1cmU="
        self.server.device_auth = auth.encode("ascii")

        def probe(headers, data=b""):
            client = http.client.HTTPConnection(*self.server.server_address, timeout=3)
            try:
                client.request("POST", "/speech", data, {"Content-Type": gateway.STREAM_PROBE_MEDIA, **headers})
                response = client.getresponse()
                return response.status, response.read()
            finally:
                client.close()

        self.assertEqual(probe({})[0], 401)
        self.assertEqual(probe({"Authorization": auth}, b"x")[0], 400)
        self.assertEqual(probe({"Authorization": auth}), (200, b"pcm16"))
        self.server.recognizer_factory = None
        self.assertEqual(probe({"Authorization": auth}), (200, b"wav"))
        self.server.gigaam = Mock()
        self.assertEqual(probe({"Authorization": auth}), (200, b"pcm16"))
        self.assertEqual(self.server.monitor.snapshot()["events"], [])
        self.assertFalse(self.started_recognition.is_set())

    def test_protected_gateway_rejects_before_reading_and_accepts_board(self):
        headers = b"Authorization: Basic cGV0Ym94OmZpeHR1cmU=\r\n"
        self.server.device_auth = b"Basic cGV0Ym94OmZpeHR1cmU="
        for bad in (b"", b"Authorization: Bearer wrong\r\n", headers + headers):
            with self.subTest(headers=bad):
                link = self.request(bad)
                response, payload = self.response(link)
                self.assertEqual(response.status, 401)
                self.assertEqual(json.loads(payload)["error"], "device_auth_required")
        self.assertFalse(self.started_recognition.is_set())
        self.assertEqual(self.server.monitor.snapshot()["events"], [])
        link = self.request(headers)
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload.decode(), "запусти таймер")

    def test_stream_accepts_more_than_wav_limit(self):
        link = self.request()
        pcm = b"\x00\x00" * gateway.WAV_RATE
        tail = b"\x2a\x00" * 800
        for _ in range(22):
            for offset in range(0, len(pcm), 8000):
                chunk = pcm[offset:offset + 8000]
                link.sendall(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n")
        link.sendall(f"{len(tail):x}\r\n".encode() + tail + b"\r\n0\r\n\r\n")
        self.assertEqual(self.response(link)[0].status, 200)
        self.server.shutdown()
        self.worker.join()
        self.assertEqual(sum(map(len, self.chunks)), 22 * len(pcm) + len(tail))
        with wave.open(io.BytesIO(self.server.monitor.recording(1)), "rb") as sound:
            self.assertEqual(sound.getnframes(), 22 * gateway.WAV_RATE + 800)
            sound.setpos(22 * gateway.WAV_RATE)
            self.assertEqual(sound.readframes(800), tail)

    def test_stream_incomplete_body_does_not_finalize(self):
        link = self.request()
        link.sendall(b"4\r\n\x01\x00\x02\x00\r\n")
        self.assertTrue(self.started_recognition.wait(2))
        link.shutdown(socket.SHUT_WR)
        response, payload = self.response(link)
        self.assertEqual(response.status, 400)
        self.assertEqual(json.loads(payload)["error"], "incomplete_body")
        self.server.recognizer_factory.return_value.FinalResult.assert_not_called()
        self.server.shutdown()
        self.worker.join()
        with wave.open(io.BytesIO(self.server.monitor.recording(1)), "rb") as sound:
            self.assertEqual(sound.readframes(2), b"\x01\x00\x02\x00")

    def test_bad_framing_never_feeds_recognizer(self):
        for body in (b"4\r\nabcdxx", b"4;x\r\nabcd\r\n", b"0\r\nx\r\n"):
            with self.subTest(body=body):
                link = self.request()
                link.sendall(body)
                response, payload = self.response(link)
                self.assertEqual(response.status, 400)
                self.assertEqual(json.loads(payload)["error"], "invalid_speech_chunk")
        self.assertEqual(self.chunks, [])

    def test_stream_can_reframe_the_catalog_and_pcm_samples(self):
        catalog = b"23;0;0;0\nFirst\0Second\0"
        pcm = b"\x01\x00\x02\x00" * 2500
        header = f"X-PetBox-Music-Context: {len(catalog)}\r\n".encode()
        link = self.request(header)
        parts = (catalog[:7], catalog[7:] + pcm[:3], pcm[3:])
        link.sendall(b"".join(f"{len(part):x}\r\n".encode() + part + b"\r\n" for part in parts))
        self.assertTrue(self.started_recognition.wait(2))
        link.sendall(b"0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload.decode(), "запусти таймер")
        self.assertEqual(b"".join(self.chunks), pcm)
        self.assertTrue(all(len(chunk) % 2 == 0 for chunk in self.chunks))

    def test_half_sample_at_end_does_not_finalize_recognition(self):
        link = self.request()
        link.sendall(b"3\r\nabc\r\n0\r\n\r\n")
        response, payload = self.response(link)
        self.assertEqual(response.status, 400)
        self.assertEqual(json.loads(payload)["error"], "invalid_speech_chunk")
        self.assertEqual(self.chunks, [b"ab"])
        self.server.recognizer_factory.return_value.FinalResult.assert_not_called()

    def test_conflicting_length_and_cloud_have_early_errors(self):
        response, payload = self.response(self.request(b"Content-Length: 1\r\n"))
        self.assertEqual(response.status, 400)
        self.assertEqual(json.loads(payload)["error"], "invalid_speech_stream")
        factory = self.server.recognizer_factory
        self.server.recognizer_factory = None
        self.server.cloud = object()
        response, payload = self.response(self.request())
        self.assertEqual(response.status, 415)
        self.assertEqual(json.loads(payload)["error"], "speech_stream_unsupported")
        factory.assert_not_called()

    def test_cloud_wav_reply_does_not_advertise_pcm_streaming(self):
        self.server.recognizer_factory = None
        self.server.cloud = Mock()
        self.server.cloud.recognize.return_value = "запусти таймер"
        wav = gateway.pcm_wav(b"\x01\x00\x02\x00")
        connection = http.client.HTTPConnection(*self.server.server_address, timeout=4)
        self.addCleanup(connection.close)
        connection.request("POST", "/speech", body=wav, headers={"Content-Type": "audio/wav"})
        with connection.getresponse() as response:
            self.assertEqual(response.status, 200)
            self.assertIsNone(response.getheader(gateway.STREAM_CAPABILITY_HEADER))
            self.assertEqual(response.read().decode(), "запусти таймер")
        self.server.cloud.recognize.assert_called_once_with(wav)

    def test_cloud_fallback_receives_stream_with_the_same_quiet_gate(self):
        self.server.recognizer_factory = None
        primary = Mock(return_value="продолжение следует")
        reserve = Mock(return_value="")
        self.server.cloud_stt = gateway.TranscriptionFallback(primary, reserve, check_quiet_speech=True)
        self.server.cloud_stt_streaming = True
        pcm = b"\x01\x00\x02\x00"
        request = self.request(b"X-PetBox-Dialogue-Entry: quiet_wake\r\n")
        request.sendall(b"4\r\n" + pcm + b"\r\n0\r\n\r\n")
        response, payload = self.response(request)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload, b"NO_COMMAND")
        primary.assert_called_once_with(gateway.pcm_wav(pcm))
        reserve.assert_called_once_with(gateway.pcm_wav(pcm), followup=True)

    def test_cloud_stream_prepares_ctc_before_eof_and_avoids_second_pass(self):
        self.server.recognizer_factory = None
        primary = Mock()
        reserve = Mock()

        def candidate(wav):
            self.started_recognition.set()
            return "запусти таймер", True, False

        local = Mock(side_effect=candidate)
        self.server.cloud_stt = gateway.TranscriptionFallback(primary, reserve, check_quiet_speech=True,
                                                               quiet_candidate=local)
        self.server.cloud_stt_streaming = True
        request = self.request(b"X-PetBox-Dialogue-Entry: quiet_wake\r\n")
        pcm = b"\x01\x00" * 16000 + bytes(6400)
        request.sendall(f"{len(pcm):x}\r\n".encode() + pcm + b"\r\n")
        self.assertTrue(self.started_recognition.wait(2))
        # Уверенный кандидат завершился до EOF.
        with self.server.cloud_stt.prepare_lock:
            pass
        request.sendall(b"c80\r\n" + bytes(3200) + b"\r\n0\r\n\r\n")
        response, payload = self.response(request)
        self.assertEqual(response.status, 200)
        self.assertEqual(payload.decode(), "запусти таймер")
        local.assert_called_once()
        primary.assert_not_called()
        reserve.assert_not_called()

    def test_cloud_stream_reads_eof_and_starts_cloud_while_ctc_is_running(self):
        self.server.recognizer_factory = None
        local_started, local_release, cloud_started = threading.Event(), threading.Event(), threading.Event()
        self.addCleanup(local_release.set)

        def candidate(wav, *, cancelled, remember):
            local_started.set()
            self.assertTrue(local_release.wait(2))
            return "запусти таймер",False,True

        def primary(wav):
            cloud_started.set()
            return "запусти таймер"

        reserve = Mock()
        local = Mock(side_effect=candidate)
        self.server.cloud_stt = gateway.TranscriptionFallback(primary,reserve,check_quiet_speech=True,
                                                               quiet_candidate=Mock(),prepared_candidate=local)
        self.server.cloud_stt_streaming = True
        request = self.request(b"X-PetBox-Dialogue-Entry: quiet_wake\r\n")
        pcm = b"\x01\x00" * (5 * 16000 + 3200) + bytes(6400)
        request.sendall(f"{len(pcm):x}\r\n".encode() + pcm + b"\r\n")
        self.assertTrue(local_started.wait(2))
        request.sendall(b"c80\r\n" + bytes(3200) + b"\r\n0\r\n\r\n")
        self.assertTrue(cloud_started.wait(2))
        self.assertFalse(local_release.is_set())
        local_release.set()
        response,payload = self.response(request)
        self.assertEqual((response.status,payload.decode()),(200,"запусти таймер"))
        local.assert_called_once()
        reserve.assert_not_called()


class VoiceGatewayTest(unittest.TestCase):
    def setUp(self):
        body = io.BytesIO()
        with wave.open(body, "wb") as wav:
            wav.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
            wav.writeframes(b"\x01\x00" * 160)
        self.wav = body.getvalue()
        self.handler = gateway.SpeechHandler.__new__(gateway.SpeechHandler)
        self.handler.__dict__.update(
            path="/speech",
            headers=Message(),
            body=Mock(return_value=self.wav),
            reply=Mock(),
            server=SimpleNamespace(vosk_model=object(), recognizer_factory=object(),
                                   llama_endpoint=(1234, "/v1/chat/completions"), llama_model="petbox",
                                   tts_command=["synthesizer"], conversations=gateway.Conversations()),
        )

    def test_first_sentence_cut_uses_only_complete_sentence_or_long_semicolon_clause(self):
        text = "Облака образуются при остывании водяного пара; затем капли растут."
        cut = gateway.sentence_cut(text,first=True)
        self.assertEqual(text[:cut],"Облака образуются при остывании водяного пара; ")
        self.assertEqual(gateway.sentence_cut(text),0)
        self.assertEqual(gateway.sentence_cut("Коротко; подробнее расскажу позже.",first=True),0)
        self.assertEqual(gateway.sentence_cut("Когда воздух остывает, появляются капли воды",first=True),0)

    def test_piper_stream_disconnect_keeps_complete_pcm_for_resume(self):
        first, second = b"\x01\x00" * 100, b"\x02\x00" * 100
        for fail_synthesis in (False, True):
            def stream(*args):
                yield first
                if fail_synthesis:
                    raise ValueError("bad synthesis")
                yield second

            piper = Mock()
            piper.stream_pcm.side_effect = stream
            self.handler.send_response = Mock()
            self.handler.send_header = Mock()
            self.handler.end_headers = Mock()
            self.handler.wfile = Mock()
            self.handler.wfile.write.side_effect = BrokenPipeError()
            reply = self.handler.start_piper_reply(piper, "Ответ", "female", "dialogue", "token")
            if reply.started:
                reply.finish(b"caption")
            resumed = self.handler.server.conversations.resume_pcm("token", 50)
            if fail_synthesis:
                self.assertIsNone(resumed)
            else:
                self.assertEqual(resumed[0], first[100:] + second)

    def test_piper_stream_synthesis_limits_and_sentence_pause(self):
        first = b"\x01\x00" * 160
        second = b"\x02\x00" * 160
        voice = Mock(config=SimpleNamespace(sample_rate=16000))
        piper = PiperSynthesizer.__new__(PiperSynthesizer)
        piper.voices = {"female": (voice, None)}
        piper.np = None
        piper.lock = threading.Lock()
        voice.synthesize.return_value = iter(SimpleNamespace(sample_rate=16000, sample_width=2,
            sample_channels=1, audio_int16_bytes=pcm) for pcm in (first, second))
        stream = piper.stream_pcm("Два предложения.")
        self.assertEqual(next(stream), first)
        self.assertEqual(next(stream), bytes(4160) + second)
        with self.assertRaises(StopIteration):
            next(stream)
        voice.synthesize.return_value = iter((SimpleNamespace(sample_rate=16000, sample_width=2,
            sample_channels=1, audio_int16_bytes=first * 6001),))
        with self.assertRaises(ValueError):
            next(piper.stream_pcm("Длинный ответ."))

    def test_trace_records_final_answer_and_bounded_caption(self):
        long_answer = "Поговорим об этом чуть подробнее. " * 3
        self.handler.trace = {"timings": {}}
        with patch.object(gateway, "recognize", return_value="как дела"), \
                patch.object(gateway, "generate_answer", return_value=long_answer), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)) as synth:
            self.handler.speech()
        synth.assert_called_once_with(["synthesizer"], long_answer)
        self.assertEqual(self.handler.trace["transcript"], "как дела")
        self.assertEqual(self.handler.trace["route"], "model")
        self.assertEqual(self.handler.trace["output"], "wav")
        self.assertEqual(self.handler.trace["answer"], long_answer)
        caption = self.handler.reply.call_args[0][3]
        self.assertLessEqual(len(caption), gateway.ANSWER_MAX_BYTES)
        self.assertTrue(caption.decode().endswith("..."))

    def test_device_gender_selects_synthesis_and_model_grammar(self):
        piper = Mock()
        piper.synthesize.return_value = self.wav
        self.handler.server.piper = piper
        llm = Mock()
        answer = "Я слушаю."
        llm.chat.return_value = json.dumps({"choices": [{"message": {"content": answer}}]}).encode()
        self.handler.server.llm = llm
        for headers, voice, expected_gender in (
            ((), "female", "женском"),
            (("female",), "female", "женском"),
            (("male",), "male", "мужском"),
            (("male", "female"), "female", "женском"),
            (("other",), "female", "женском"),
        ):
            with self.subTest(headers=headers):
                del self.handler.headers[gateway.GENDER_HEADER]
                for value in headers:
                    self.handler.headers[gateway.GENDER_HEADER] = value
                piper.synthesize.reset_mock()
                with patch.object(gateway, "recognize", return_value="как дела"):
                    self.handler.speech()
                piper.synthesize.assert_called_once_with(answer, voice)
                self.assertIn(f"в {expected_gender} роде", llm.chat.call_args.args[0]["messages"][0]["content"])

    def test_external_llm_uses_local_recognition_and_synthesis_and_preserves_history(self):
        self.handler.headers[gateway.CONVERSATION_HEADER] = "new"
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        llm = Mock()
        llm.chat.return_value = json.dumps({"choices": [{"message": {"content": "Я слушаю."}}]}).encode()
        self.handler.server.llm = llm
        self.handler.trace = {"timings": {}}
        with patch.object(gateway, "recognize", side_effect=["как дела", "ты меня слышишь"]), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 0.01)) as synth:
            self.handler.speech()
            token = self.handler.reply.call_args.kwargs["conversation"]
            self.handler.headers.replace_header(gateway.CONVERSATION_HEADER, token)
            self.handler.speech()
        self.assertEqual(self.handler.reply.call_args.args[1], gateway.REPLY_PCM_MEDIA)
        self.assertEqual(llm.chat.call_count, 2)
        self.assertEqual(llm.chat.call_args.args[0]["messages"][-3]["content"], "как дела")
        synth.assert_called_with(["synthesizer"], "Я слушаю.")

    def test_external_llm_unavailable_still_voices_fallback_and_local_command_bypasses_it(self):
        llm = Mock()
        llm.chat.side_effect = gateway.RequestError(503, "llm_unavailable")
        self.handler.server.llm = llm
        self.handler.trace = {"timings": {}}
        with patch.object(gateway, "recognize", side_effect=["как дела", "запусти таймер"]), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 0.01)) as synth:
            self.handler.speech()
            self.handler.speech()
        llm.chat.assert_called_once()
        synth.assert_called_once_with(["synthesizer"], "Помощник сейчас недоступен. Попробуй чуть позже.")

    def test_external_search_is_separate_and_skips_locally_known_time(self):
        self.handler.headers[gateway.LOCAL_INFO_HEADER] = "09:05;-;-"
        reference = {"title": "Издатель", "excerpt": "Дата выхода объявлена.", "url": "https://example.com/"}
        lookup = self.handler.server.web_search = Mock()
        self.handler.server.search_backend = "tavily"
        lookup.lookup.return_value = [reference]
        with patch.object(gateway, "recognize", side_effect=["поищи в интернете который час",
                                                            "найди дату выхода игры"]), \
                patch.object(gateway, "generate_answer", return_value="Объявлена дата.") as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 0.01)) as synth:
            self.handler.speech()
            self.handler.speech()
        lookup.lookup.assert_called_once_with("найди дату выхода игры")
        model.assert_called_once()
        self.assertEqual(model.call_args.kwargs["facts"]["online_reference"], [reference])
        self.assertEqual(synth.call_args_list[0].args[1], "Сейчас 09:05.")

    def test_cloud_request_uses_provisioned_name_and_all_three_remote_stages(self):
        cloud = Mock()
        cloud.recognize.return_value = "расскажи короткую сказку"
        cloud.chat.return_value = json.dumps({
            "choices": [{"message": {"content": "Жил маленький кот."}}],
        }).encode()
        cloud.synthesize.return_value = self.wav, 0.01
        self.handler.server.cloud = cloud
        self.handler.server.recognizer_factory = None
        self.handler.server.llama_endpoint = None
        self.handler.headers["X-PetBox-Name"] = quote("Рыжик")
        with patch.object(gateway, "recognize") as local_recognition, patch.object(gateway, "synthesize") as local_tts:
            self.handler.speech()
        local_recognition.assert_not_called()
        local_tts.assert_not_called()
        cloud.recognize.assert_called_once_with(self.wav)
        prompt = cloud.chat.call_args.args[0]["messages"][0]["content"]
        self.assertIn('"assistant_name": "Рыжик"', prompt)
        self.assertNotIn("Луна", prompt)
        cloud.synthesize.assert_called_once_with("Жил маленький кот.")
        self.handler.reply.assert_called_once_with(
            self.wav, "audio/wav", "message", "ANSWER Жил маленький кот.".encode(),
        )

    def test_gigaam_wav_path_passes_pcm_without_container(self):
        self.handler.server.recognizer_factory = None
        self.handler.server.gigaam = Mock()
        self.handler.server.gigaam.recognize_pcm.return_value = "запусти таймер"
        self.handler.speech()
        with wave.open(io.BytesIO(self.wav), "rb") as sound:
            expected = sound.readframes(sound.getnframes())
        self.handler.server.gigaam.recognize_pcm.assert_called_once_with(expected)
        self.handler.reply.assert_called_once_with("запусти таймер".encode(), "text/plain; charset=utf-8", "message")

    def test_hybrid_wav_uses_local_recognition_and_cloud_answer(self):
        cloud = Mock()
        cloud.chat.return_value = b'{"choices":[{"message":{"content":"Hello."}}]}'
        cloud.synthesize.return_value = self.wav, 0.01
        self.handler.server.cloud = cloud
        with patch.object(gateway, "recognize", return_value="расскажи короткую сказку") as recognize:
            self.handler.speech()
        recognize.assert_called_once_with(self.handler.server.vosk_model,
                                          self.handler.server.recognizer_factory, self.wav)
        cloud.recognize.assert_not_called()
        cloud.chat.assert_called_once()
        cloud.synthesize.assert_called_once_with("Hello.")

    def test_cloud_config_selects_recognizer_without_local_model_or_synthesizer(self):
        config = {"listen": {"cert": "cert", "key": "key"}, "cloud": {}}
        cloud = Mock(chat_model="cloud-chat", stt_model="cloud-stt")
        vosk = Mock()
        server = Mock(server_port=9443)
        with tempfile.TemporaryDirectory() as folder, \
                patch.object(gateway, "CloudVoice", return_value=cloud), \
                patch.object(gateway.ssl, "SSLContext"), \
                patch.object(gateway, "VoiceServer") as server_type, \
                patch.dict(sys.modules, vosk=vosk):
            server_type.return_value.__enter__.return_value = server
            config_path = Path(folder) / "gateway.json"
            config_path.write_text(json.dumps(config), encoding="utf-8")
            gateway.main(config_path)
            vosk.Model.assert_not_called()
            self.assertIsNone(server.recognizer_factory)
            config.update(vosk_model="models/ru", cloud={"stt_backend": "vosk"})
            config_path.write_text(json.dumps(config), encoding="utf-8")
            gateway.main(config_path)
            vosk.Model.assert_called_once_with(str(config_path.parent.resolve() / "models/ru"))
            self.assertIs(server.recognizer_factory, vosk.KaldiRecognizer)
            self.assertIs(server.vosk_model, vosk.Model.return_value)
            self.assertIs(server.cloud, cloud)
            self.assertIsNone(server.tts_command)
            for invalid in ("other", None, {}):
                config["cloud"]["stt_backend"] = invalid
                config_path.write_text(json.dumps(config), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "cloud.stt_backend"):
                    gateway.main(config_path)

    def test_groq_profile_selects_stt_without_enabling_openai(self):
        config = {
            "listen": {"cert": "cert", "key": "key"},
            "stt_backend": "groq",
            "groq_stt": {"model": "whisper-large-v3"},
            "llm": [],
            "tts_command": ["synthesizer"],
        }
        server = Mock(server_port=9443)
        with tempfile.TemporaryDirectory() as folder, \
                patch.dict(os.environ, {"GROQ_API_KEY": "fixture"}), \
                patch.object(gateway, "CloudVoice") as openai, \
                patch.object(gateway, "LlmPool") as pool, \
                patch.object(gateway.ssl, "SSLContext"), \
                patch.object(gateway, "VoiceServer") as server_type:
            server_type.return_value.__enter__.return_value = server
            pool.return_value.label = "pool"
            config_path = Path(folder) / "gateway.json"
            config_path.write_text(json.dumps(config), encoding="utf-8")
            gateway.main(config_path)
        self.assertEqual(server.cloud_stt.stt_model, "whisper-large-v3")
        self.assertIsNone(server.cloud_llm)
        self.assertIsNone(server.cloud_tts)
        self.assertIs(server.llm, pool.return_value)
        self.assertIsNone(server.recognizer_factory)
        openai.assert_not_called()

    def test_device_name_validates_size_utf8_and_duplicate_header(self):
        self.assertEqual(gateway.device_name(self.handler.headers), "esp")
        for encoded, expected in (("esp", "esp"), (quote("Рыжий кот"), "Рыжий кот"),
                                  ("%FF", "esp"), ("%0Aesp", "esp"), (quote("я" * 13), "esp"),
                                  (quote("два  пробела"), "esp"), ("a%2", "esp")):
            with self.subTest(encoded=encoded):
                if "X-PetBox-Name" in self.handler.headers:
                    del self.handler.headers["X-PetBox-Name"]
                self.handler.headers["X-PetBox-Name"] = encoded
                self.assertEqual(gateway.device_name(self.handler.headers), expected)
        self.handler.headers["X-PetBox-Name"] = "Valid"
        self.assertEqual(gateway.device_name(self.handler.headers), "esp")

    def request(self, text, conversation=None, audio=True, answer="Ответ"):
        if gateway.CONVERSATION_HEADER in self.handler.headers:
            del self.handler.headers[gateway.CONVERSATION_HEADER]
        if conversation is not None:
            self.handler.headers[gateway.CONVERSATION_HEADER] = conversation
        self.handler.reply.reset_mock()
        with patch.object(gateway, "recognize", return_value=text), \
                patch.object(gateway, "generate_answer", return_value=answer) as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10),
                             side_effect=None if audio else gateway.RequestError(503, "tts_failed")):
            gateway.SpeechHandler.speech(self.handler)
        history = model.call_args[0][3] if model.called else None
        args, kwargs = self.handler.reply.call_args
        return kwargs.get("conversation"), history, args

    def test_empty_automatic_capture_is_silent_and_manual_capture_reports_failure(self):
        for entry in ("quiet_wake", "music_wake", "followup", "barge"):
            with self.subTest(entry=entry):
                self.handler.headers["X-PetBox-Dialogue-Entry"] = entry
                _, history, reply = self.request("")
                self.assertIsNone(history)
                self.assertEqual(reply[0], b"NO_COMMAND")
                del self.handler.headers["X-PetBox-Dialogue-Entry"]
        for entry in ("manual", "button"):
            with self.subTest(entry=entry):
                self.handler.headers["X-PetBox-Dialogue-Entry"] = entry
                with self.assertRaises(gateway.RequestError) as error:
                    self.request("")
                self.assertEqual(str(error.exception), "speech_not_recognized")
                del self.handler.headers["X-PetBox-Dialogue-Entry"]

    def test_wait_during_barge_returns_silently_without_calling_model(self):
        self.handler.headers["X-PetBox-Dialogue-Entry"] = "barge"
        token, _, _ = self.request("расскажи историю", "new")
        for phrase in ("стой", "стой подожди", "то подожди", "той подожди",
                       "ты подожди", "тыподожди", "о подожди", "ы подожди", "ойподожди", "ройподожди",
                       "стоп", "нет, это не то", "дай договорить", "секунду"):
            with self.subTest(phrase=phrase):
                reply_token, history, reply = self.request(phrase, token)
                self.assertEqual(reply_token, token)
                self.assertIsNone(history)
                self.assertEqual(reply[0], b"NO_COMMAND")
        _, history, _ = self.request("подожди автобус у дома", token)
        self.assertIsNotNone(history)

    def test_listen_acknowledgement_has_no_model_or_extra_words(self):
        self.handler.headers["X-PetBox-Dialogue-Entry"] = "followup"
        token, _, _ = self.request("расскажи историю", "new")
        for phrase in ("слушай", "Слушай!", "а слушай", "слушай, пожалуйста"):
            with self.subTest(phrase=phrase):
                _, history, reply = self.request(phrase, token)
                self.assertIsNone(history)
                self.assertEqual(reply[3], "ANSWER Слушаю.".encode("utf-8"))
                _, history, reply = self.request(phrase, token, audio=False)
                self.assertIsNone(history)
                self.assertEqual(reply[0], "ANSWER Слушаю.".encode("utf-8"))
        _, history, _ = self.request("слушай что такое гравитация", token)
        self.assertIsNotNone(history)

    def test_explicit_dialogue_end_bypasses_model(self):
        token, _, _ = self.request("расскажи историю", "new")
        for phrase in ("всё, пока", "До свидания!", "завершай диалог", "заверши разговор",
                       "можешь закончить диалог", "заканчивай диалог", "пока", "прикольно ладно пока",
                       "ну ладно давай пока", "спасибо, до встречи", "хорошо тогда до свидания"):
            with self.subTest(phrase=phrase):
                _, history, reply = self.request(phrase, token)
                self.assertIsNone(history)
                self.assertEqual(reply[0], b"DIALOGUE END")
        for phrase in ("пока играет музыка", "как завершить диалог?", "не завершай диалог",
                       "скажи до свидания", "что означает «пока»", "прикольно ладно пока играет музыка",
                       "я жду пока ты закончишь", "пока не уходи"):
            with self.subTest(phrase=phrase):
                self.assertFalse(gateway.dialogue_end(phrase))
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        _, _, reply = self.request("всё, пока", token)
        self.assertNotEqual(reply[0], b"DIALOGUE END")

    def test_action_pcm_reply_and_legacy_fallback(self):
        piper = Mock()
        piper.synthesize.return_value = self.wav
        self.handler.server.piper = piper
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        with patch.object(gateway, "generate_answer", return_value="До скорой встречи!") as model:
            self.handler.reply_action("DIALOGUE END", "message")
            model.assert_not_called()
            piper.synthesize.assert_not_called()
            self.assertEqual(self.handler.reply.call_args.args[0], b"DIALOGUE END")
            self.handler.headers["X-PetBox-Action-Reply"] = "pcm16"
            self.handler.reply_action("DIALOGUE END", "message")
            model.assert_not_called()
            piper.synthesize.assert_called_once_with("Пока!", "female")
            self.assertEqual(self.handler.reply.call_args.args,
                (b"\x01\x00" * 160, gateway.REPLY_PCM_MEDIA, "message", b"ACTION DIALOGUE END"))
            self.handler.reply_action("PLAN VOLUME SET 70", "message")
            model.assert_called_once()
            self.assertEqual(self.handler.reply.call_args.args[3], b"ACTION PLAN VOLUME SET 70")
            piper.synthesize.side_effect = ValueError("bad audio")
            self.handler.reply_action("DIALOGUE END", "message")
            self.assertEqual(self.handler.reply.call_args.args[0], b"DIALOGUE END")

    def test_action_pcm_model_failure_uses_short_fallback(self):
        piper = Mock()
        piper.synthesize.return_value = self.wav
        self.handler.server.piper = piper
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        self.handler.headers["X-PetBox-Action-Reply"] = "pcm16"
        with patch.object(gateway, "generate_answer", side_effect=gateway.RequestError(503, "llm_unavailable")):
            self.handler.reply_action("PLAN MUSIC PLAY", "message")
        self.assertIn(piper.synthesize.call_args.args[0], ("Хорошо, выполняю.", "Сейчас сделаю.", "Договорились, выполняю."))
        self.assertEqual(self.handler.reply.call_args.args[3], b"ACTION PLAN MUSIC PLAY")

    def setup_music_planner(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        self.handler.server.music_planner = True
        lookup = Mock()
        lookup.read_library.return_value = {"YANDEX": {
            "tracks": [], "playlists": [{"id": "43", "title": "Утро"}, {"id": "44", "title": "Вечер"}],
            "next": None,
        }}
        lookup.resolve.return_value = "b" * 32
        self.handler.server.music_lookup = lookup
        return lookup

    @staticmethod
    def model_plan(*steps, answer=""):
        content = json.dumps({"steps": [{"action": action, "index": index, "query": query}
                                        for action, index, query in steps], "answer": answer})
        return json.dumps({"choices": [{"message": {"content": content}}]}).encode()

    def planner_speech(self, text, token):
        if gateway.CONVERSATION_HEADER in self.handler.headers:
            del self.handler.headers[gateway.CONVERSATION_HEADER]
        self.handler.headers[gateway.CONVERSATION_HEADER] = token
        self.handler.reply.reset_mock()
        with patch.object(gateway, "recognize", return_value=text), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
            gateway.SpeechHandler.speech(self.handler)
        return self.handler.reply.call_args

    def test_explicit_yandex_start_bypasses_music_planner(self):
        self.setup_music_planner()
        with patch.object(gateway, "recognize", return_value="включи яндекс музыку"), \
                patch.object(gateway, "model_answer") as model:
            gateway.SpeechHandler.speech(self.handler)
        model.assert_not_called()
        self.assertEqual(self.handler.reply.call_args.args[0], b"MUSIC START YANDEX")

    def test_explanation_uses_conversation_path_with_music_available(self):
        lookup = self.setup_music_planner()
        for phrase in ("расскажи почему зимой дни короче чем летом", "подробно расскажи как образуются облака",
                       "расскажи подробно как возникают морские приливы и отливы",
                       "подробно объясню как работает компас почему стрелка указывает на север",
                       "подробно объясним как работает компас почему стрелка указывает на север",
                       "где находится самая высокая гора", "что означает слово горизонт",
                       "поправка, цвет янтаря синий",
                       "запомни цвет проекта", "какого цвета теперь проект янтарь"):
            with self.subTest(phrase=phrase), patch.object(gateway, "recognize", return_value=phrase), \
                    patch.object(gateway, "generate_answer", return_value="Синий.") as model, \
                    patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
                gateway.SpeechHandler.speech(self.handler)
            self.assertNotIn("plan", model.call_args.kwargs)
            self.assertNotIn("catalog", model.call_args.kwargs)
        lookup.read_library.assert_not_called()

    def test_conversation_with_following_action_keeps_planner(self):
        self.setup_music_planner()
        for phrase in ("запомни цвет проекта и поставь таймер на пять минут",
                       "расскажи как возникает дождь и поставь таймер на пять минут"):
            with self.subTest(phrase=phrase), patch.object(gateway, "recognize", return_value=phrase), \
                    patch.object(gateway, "generate_answer", return_value=gateway.VoiceDecision((), "Хорошо.")) as model, \
                    patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
                gateway.SpeechHandler.speech(self.handler)
            self.assertTrue(model.call_args.kwargs["plan"])

    def test_exact_player_commands_bypass_music_planner(self):
        lookup = self.setup_music_planner()
        for phrase, command in (
                ("включи музыку", "включи музыку"),
                ("продолжи воспроизведение", "включи музыку"),
                ("поставь музыку на паузу", "пауза музыки"),
                ("следующий трек", "следующий трек"),
                ("предыдущий трек", "предыдущий трек"),
                ("громче", "громче")):
            with self.subTest(phrase=phrase), patch.object(gateway, "recognize", return_value=phrase), \
                    patch.object(gateway, "generate_answer") as model:
                gateway.SpeechHandler.speech(self.handler)
                self.assertEqual(self.handler.reply.call_args.args[0], command.encode())
                model.assert_not_called()
        lookup.read_library.assert_not_called()
        lookup.resolve.assert_not_called()

    def test_explicit_yandex_start_reports_missing_source(self):
        self.setup_music_planner()
        context = "23;0;0;0;0;1;1\nУтренний мотив\0".encode()
        del self.handler.headers[gateway.CONTEXT_HEADER]
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        with patch.object(gateway, "recognize", return_value="включи яндекс музыку"), \
                patch.object(gateway, "model_answer") as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)) as synthesize:
            gateway.SpeechHandler.speech(self.handler)
        model.assert_not_called()
        self.assertIn("Яндекс Музыка сейчас недоступна на колонке.", synthesize.call_args.args)

    def test_model_selects_real_playlist_and_uses_disk_history_in_next_plan(self):
        lookup = self.setup_music_planner()
        self.handler.headers[gateway.VOICE_STATE_HEADER] = "full"
        read = self.model_plan(("MUSIC_READ_LIBRARY", 0, None))
        first = self.model_plan(("VOLUME_SET", 18, None), ("MUSIC_PLAY_PLAYLIST_ID", 0, "43"))
        second = self.model_plan(("MUSIC_PLAY_PLAYLIST_ID", 0, "44"), ("VOLUME_DOWN", 0, None))
        with tempfile.TemporaryDirectory() as directory:
            database = Path(directory) / "dialogues.db"
            self.handler.server.conversations = gateway.Conversations(gateway.VoiceHistory(database))
            with patch.object(gateway, "local_completion", side_effect=[read, first, read, second]) as complete:
                reply = self.planner_speech("любую подборку из моего яндекса", "new")
                self.assertEqual(reply.args[0], b"PLAN VOLUME SET 18;MUSIC FIND " + b"b" * 32)
                token = reply.kwargs["conversation"]
                self.handler.server.conversations = gateway.Conversations(gateway.VoiceHistory(database))
                reply = self.planner_speech("давай другую, и потише", token)
                self.assertEqual(reply.kwargs["conversation"], token)
                self.assertEqual(reply.args[0], b"PLAN MUSIC FIND " + b"b" * 32 + b";VOLUME DOWN")
                previous = complete.call_args_list[2].args[1]["messages"]
                self.assertIn("Утро (ID 43)", previous[-2]["content"])
                self.assertNotIn("b" * 32, previous[-2]["content"])
        self.assertEqual([call.args[0] for call in lookup.resolve.call_args_list], ["43", "44"])
        self.assertEqual([call.kwargs["kind"] for call in lookup.resolve.call_args_list],
                         ["playlist_id", "playlist_id"])

    def test_music_tries_reserve_then_exact_fallback(self):
        self.setup_music_planner()
        reserve = Mock()
        reserve.chat.side_effect = [self.model_plan(("MUSIC_PAUSE", 0, None)),
                                    gateway.RequestError(503, "llm_unavailable")]
        self.handler.server.llm_reserve = reserve
        with patch.object(gateway, "local_completion",
                          side_effect=gateway.RequestError(503, "model_unavailable")) as primary:
            reply = self.planner_speech("дай музыке отдохнуть", "new")
            self.assertEqual(reply.args[0], b"PLAN MUSIC PAUSE")
            self.assertEqual(reserve.chat.call_args.args[0], primary.call_args.args[1])
            reply = self.planner_speech("следующая", reply.kwargs["conversation"])
            self.assertEqual(reply.args[0].decode(), "следующий трек")
        self.assertEqual(primary.call_count, 2)
        self.assertEqual(reserve.chat.call_count, 2)

    def test_music_rejects_playlist_id_outside_catalog(self):
        lookup = self.setup_music_planner()
        read = self.model_plan(("MUSIC_READ_LIBRARY", 0, None))
        unsafe = self.model_plan(("MUSIC_PLAY_PLAYLIST_ID", 0, "999"))
        with patch.object(gateway, "local_completion", side_effect=[read, unsafe]):
            reply = self.planner_speech("любой плейлист из яндекса", "new")
        lookup.resolve.assert_not_called()
        self.assertEqual(reply.args[1], "audio/wav")

    def setup_vk_planner(self):
        lookup = self.setup_music_planner()
        context = "23;0;0;0;2;7;1\nУтренний мотив\0".encode()
        self.handler.headers.replace_header(gateway.CONTEXT_HEADER, str(len(context)))
        self.handler.body.return_value = self.wav + context
        self.handler.headers["X-PetBox-Music-Position"] = "0;0;0"
        return lookup

    def test_model_vk_search_builds_provider_specific_plan(self):
        lookup = self.setup_vk_planner()
        for action, query, transcript, kind in (
            ("MUSIC_FIND_VK_TRACK", "Вечер", "включи песню вечер из вк музыки", None),
            ("MUSIC_FIND_VK_PLAYLIST", "Дорога", "включи плейлист дорога в вк музыке", "playlist"),
        ):
            with self.subTest(action=action), patch.object(gateway, "local_completion", return_value=self.model_plan(
                    ("VOLUME_SET", 18, None), (action, 0, query))):
                reply = self.planner_speech(transcript, "new")
                self.assertEqual(reply.args[0], b"PLAN VOLUME SET 18;MUSIC FIND VK " + b"b" * 32)
                self.assertEqual(lookup.resolve.call_args.args, (query,))
                self.assertEqual(lookup.resolve.call_args.kwargs["provider"], "VK")
                self.assertEqual(lookup.resolve.call_args.kwargs.get("kind"), kind)
        self.assertEqual(lookup.resolve.call_count, 2)

    def test_model_vk_playlist_id_requires_entry_in_vk_library(self):
        lookup = self.setup_vk_planner()
        lookup.read_library.return_value["VK"] = {
            "tracks": [], "playlists": [{"id": "-8_30", "title": "Дорога"}], "next": None,
        }
        read = self.model_plan(("MUSIC_READ_LIBRARY", 0, None))
        good = self.model_plan(("MUSIC_PLAY_VK_PLAYLIST_ID", 0, "-8_30"))
        yandex_id = self.model_plan(("MUSIC_PLAY_VK_PLAYLIST_ID", 0, "43"))
        with patch.object(gateway, "local_completion", side_effect=[read, good, read, yandex_id]):
            reply = self.planner_speech("выбери плейлист из моего вк", "new")
            self.assertEqual(reply.args[0], b"PLAN MUSIC FIND VK " + b"b" * 32)
            self.assertIn("VK", lookup.read_library.call_args.args[0])
            self.assertTrue(lookup.read_library.call_args.kwargs["vk_for_plan"])
            self.assertEqual(lookup.resolve.call_args.args, ("-8_30",))
            self.assertEqual(lookup.resolve.call_args.kwargs["kind"], "playlist_id")
            self.assertEqual(lookup.resolve.call_args.kwargs["provider"], "VK")
            reply = self.planner_speech("выбери плейлист из моего вк", "new")
            self.assertEqual(reply.args[1], "audio/wav")
        self.assertEqual(lookup.resolve.call_count, 1)

    def test_legacy_context_cannot_execute_vk_lookup_plan(self):
        lookup = self.setup_vk_planner()
        del self.handler.headers["X-PetBox-Music-Position"]
        answer = self.model_plan(("MUSIC_FIND_VK_TRACK", 0, "Вечер"))
        with patch.object(gateway, "local_completion", return_value=answer) as complete:
            reply = self.planner_speech("включи песню вечер из вк музыки", "new")
        complete.assert_called_once()
        lookup.resolve.assert_not_called()
        self.assertEqual(reply.args[1], "audio/wav")

    def test_exact_recognized_command_skips_model(self):
        with patch.object(gateway, "recognize", return_value="запусти таймер"), \
                patch.object(gateway, "generate_answer") as generate:
            gateway.SpeechHandler.speech(self.handler)
        self.handler.reply.assert_called_once_with("запусти таймер".encode(), "text/plain; charset=utf-8", "message")
        generate.assert_not_called()

    def test_interrupted_pcm_resumes_from_heard_frames_and_preserves_history(self):
        pcm = bytes(range(128)) * 4
        self.wav = gateway.pcm_wav(pcm)
        self.handler.body.return_value = self.wav
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        self.handler.reply.side_effect = ConnectionResetError("speaker interrupted")
        with self.assertRaises(ConnectionResetError):
            self.request("расскажи сказку", "new", answer="Сказка.")
        token = self.handler.reply.call_args.kwargs["conversation"]
        self.handler.reply.side_effect = None
        self.assertEqual(self.handler.server.conversations.resume(token)[1], (("расскажи сказку", "Сказка."),))

        self.handler.headers[gateway.REPLY_PLAYED_HEADER] = "5"
        returned, history, reply = self.request("Продолжай!", token)
        self.assertEqual(returned, token)
        self.assertIsNone(history)
        self.assertEqual(reply, (pcm[10:], gateway.REPLY_PCM_MEDIA, "message", "ANSWER Сказка.".encode()))

        self.handler.headers.replace_header(gateway.REPLY_PLAYED_HEADER, "0")
        _, history, reply = self.request("продолжи", token)
        self.assertIsNone(history)
        self.assertEqual(reply[0], pcm[10:])
        self.handler.headers.replace_header(gateway.REPLY_PLAYED_HEADER, "7")
        _, history, reply = self.request("продолжай говорить", token)
        self.assertIsNone(history)
        self.assertEqual(reply[0], pcm[24:])
        self.assertEqual(self.handler.server.conversations.resume(token)[1], (("расскажи сказку", "Сказка."),))

        self.handler.headers.replace_header(gateway.REPLY_PLAYED_HEADER, str(len(pcm)))
        _, history, reply = self.request("продолжай", token)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Нет прерванного ответа.")
        self.assertNotIn(token, self.handler.server.conversations.pcm_replies)

    def test_continue_rejects_stale_and_non_pcm_resume_without_touching_music(self):
        token = "b" * 32
        self.handler.headers[gateway.REPLY_PLAYED_HEADER] = "10"
        _, history, reply = self.request("продолжай", token, audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Нет прерванного ответа.")
        _, history, reply = self.request("продолжи музыку", token)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "включи музыку")

        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        self.handler.server.conversations.pcm_replies[token] = (0, b"x" * 100, "message", b"ANSWER test", False)
        _, history, reply = self.request("продолжай", token, audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Нет прерванного ответа.")
        self.assertNotIn(token, self.handler.server.conversations.pcm_replies)

    def test_empty_barge_waits_and_only_explicit_continue_resumes_reply(self):
        token = "b" * 32
        pcm = bytes(range(100)) * 1000
        self.handler.server.conversations.remember_pcm(token, pcm, "message", "Сказка.")
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        self.handler.headers[gateway.REPLY_PLAYED_HEADER] = "5"
        self.handler.headers["X-PetBox-Dialogue-Entry"] = "barge"
        returned, history, reply = self.request("", token)
        self.assertEqual(returned, token)
        self.assertIsNone(history)
        self.assertEqual(reply[0], b"NO_COMMAND")
        del self.handler.headers[gateway.REPLY_PLAYED_HEADER]
        self.handler.headers.replace_header("X-PetBox-Dialogue-Entry", "followup")
        _, history, reply = self.request("слушай", token)
        self.assertIsNone(history)
        self.assertEqual(reply[3], "ANSWER Слушаю.".encode("utf-8"))
        _, history, reply = self.request("продолжай", token)
        self.assertIsNone(history)
        self.assertEqual(reply[0], pcm[10:])
        # Следующий фрагмент уже звучит, поэтому продолжение без перебивания недоступно.
        _, _, reply = self.request("продолжай", token)
        self.assertEqual(reply[0].decode(), "ANSWER Нет прерванного ответа.")

    def test_voice_resume_offset_is_single_bounded_nonnegative_decimal(self):
        for invalid in ("-1", "3.5", "10000000"):
            self.handler.headers[gateway.REPLY_PLAYED_HEADER] = invalid
            with self.subTest(offset=invalid), self.assertRaises(gateway.RequestError) as error:
                self.request("продолжай", "b" * 32)
            self.assertEqual(str(error.exception), "invalid_reply_played")
            del self.handler.headers[gateway.REPLY_PLAYED_HEADER]
        self.handler.headers[gateway.REPLY_PLAYED_HEADER] = "1"
        self.handler.headers[gateway.REPLY_PLAYED_HEADER] = "2"
        with self.assertRaises(gateway.RequestError) as error:
            self.request("продолжай", "b" * 32)
        self.assertEqual(str(error.exception), "invalid_reply_played")

    def test_exact_music_phrases_return_distinct_player_commands(self):
        for alias, command in (
            ("включи музыку", "включи музыку"), ("продолжи музыку", "включи музыку"),
            ("продолжи воспроизведение", "включи музыку"), ("сними музыку с паузы", "включи музыку"),
            ("пауза музыки", "пауза музыки"), ("поставь музыку на паузу", "пауза музыки"),
            ("музыку на паузу", "пауза музыки"), ("слышь музыку на паузу", "пауза музыки"),
            ("слушай музыку на паузу", "пауза музыки"), ("давай музыку на паузу", "пауза музыки"),
            ("пожалуйста музыку на паузу", "пауза музыки"),
            ("приостанови музыку", "пауза музыки"),
            ("останови музыку", "пауза музыки"), ("выключи музыку", "пауза музыки"),
            ("останови воспроизведение", "останови музыку"),
            ("следующий трек", "следующий трек"), ("следующая песня", "следующий трек"),
            ("переключи на следующий трек", "следующий трек"),
            ("предыдущий трек", "предыдущий трек"), ("предыдущая песня", "предыдущий трек"),
            ("переключи на предыдущий трек", "предыдущий трек"),
        ):
            with self.subTest(alias=alias):
                token, history, response = self.request(alias, "new")
                self.assertIsNone(token)
                self.assertIsNone(history)
                self.assertEqual(response, (command.encode(), "text/plain; charset=utf-8", "message"))
                for phrase in ("не " + alias, "он сказал " + alias):
                    _, history, response = self.request(phrase, audio=False)
                    self.assertEqual(history, ())
                    self.assertEqual(response[0], "ANSWER Ответ".encode())
        for ambiguous in ("стоп", "пауза", "следующая", "следующае", "следующея",
                          "следущая", "следующие", "предыдущая",
                          "включи следующую", "включи предыдущую"):
            with self.subTest(ambiguous=ambiguous):
                _, history, response = self.request(ambiguous, audio=False)
                self.assertEqual(history, ())
                self.assertEqual(response[0], "ANSWER Ответ".encode())

    def test_music_mode_routes_only_player_commands_without_dialogue_or_synthesis(self):
        conversation, _, _ = self.request("запомни вопрос", "new")
        previous = list(self.handler.server.conversations.active.items())
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        self.handler.trace = {"timings": {}}
        self.handler.headers[gateway.CONVERSATION_HEADER] = conversation
        for phrase, command in (
            ("ключи следующую", "следующий трек"),
            ("стоп", "останови музыку"), ("пауза", "пауза музыки"),
            ("включи музыку", "включи музыку"), ("продолжи музыку", "включи музыку"),
            ("следующая", "следующий трек"), ("следующея", "следующий трек"), ("следующее", "следующий трек"),
            ("следущая", "следующий трек"), ("следующае", "следующий трек"),
            ("следующея встреча", None), ("следущая встреча", None), ("следующае встреча", None),
            ("следующие", "следующий трек"), ("следующие задачи", None),
            ("включи следующую", "следующий трек"),
            ("включи следующий трек", "следующий трек"), ("не включай следующий трек", None),
            ("предыдущая", "предыдущий трек"), ("предыдущее", "предыдущий трек"),
            ("включи предыдущую", "предыдущий трек"),
            ("громче", "громче"), ("потише", "тише"),
            ("сделай музыку громче", "громче"), ("сделай музыку потише", "тише"),
            ("не делай музыку громче", None),
            ("поставь музыку на паузу", "пауза музыки"), ("погода", None),
            ("музыку на паузу", "пауза музыки"), ("слышь музыку на паузу", "пауза музыки"),
            ("слушай музыку на паузу", "пауза музыки"), ("давай музыку на паузу", "пауза музыки"),
            ("пожалуйста музыку на паузу", "пауза музыки"),
            ("слушай, музыку на паузу", "пауза музыки"),
            ("не музыку на паузу", None), ("слышь не музыку на паузу", None),
            ("музыку на паузу сейчас", None), ("слышь музыку на паузу песни", None),
            ("он сказал музыку на паузу", None), ("в песне поют музыку на паузу", None),
            ("запусти таймер", None), ("не включай следующую", None),
            ("мы сказали включи следующую", None), ("", None),
        ):
            with self.subTest(phrase=phrase), patch.object(gateway, "recognize", return_value=phrase), \
                    patch.object(gateway, "generate_answer") as model, patch.object(gateway, "synthesize") as synth:
                self.handler.reply.reset_mock()
                self.handler.speech()
                body = command.encode() if command is not None else gateway.MUSIC_NO_COMMAND
                self.handler.reply.assert_called_once_with(body, "text/plain; charset=utf-8", "message")
                model.assert_not_called()
                synth.assert_not_called()
                self.assertEqual(self.handler.trace["voice_mode"], "music")
        self.assertEqual(list(self.handler.server.conversations.active.items()), previous)

    def test_current_dialogue_can_stop_playback(self):
        self.handler.headers[gateway.REPLY_HEADER] = "pcm16"
        for phrase in ("останови музыку", "выключи музыку", "остановим музыку", "музыка стоп"):
            _, _, reply = self.request(phrase, "new")
            self.assertEqual(reply[0], "останови музыку".encode())

    def test_current_dialogue_accepts_short_next_spelling_during_playback(self):
        self.music_context()
        _, _, reply = self.request("следующея", "new", audio=False)
        self.assertEqual(reply[0], "следующий трек".encode())

    def test_background_fallback_requires_the_same_meaning(self):
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        backup = Mock()
        self.handler.server.music_recognizer = backup
        for primary, candidate, expected, called in (
                ("предидущая", "предыдущая", "предыдущий трек".encode(), True),
                ("следующая", "предыдущая", "следующий трек".encode(), False),
                ("переключи на предыдущий", "следующий трек", gateway.MUSIC_NO_COMMAND, True),
                ("переключи на следующий шаг", "переключи на следующий трек", gateway.MUSIC_NO_COMMAND, True),
                ("приостанови таймер", "приостанови музыку", gateway.MUSIC_NO_COMMAND, True),
                ("музыку на паузу сейчас", "музыку на паузу", gateway.MUSIC_NO_COMMAND, True),
                ("не музыку на паузу", "музыку на паузу", gateway.MUSIC_NO_COMMAND, False),
                ("не включай предыдущую", "предыдущая", gateway.MUSIC_NO_COMMAND, False)):
            with self.subTest(primary=primary):
                backup.reset_mock(return_value=True)
                backup.return_value = candidate
                _, history, reply = self.request(primary, audio=False)
                self.assertEqual(backup.called, called)
                self.assertIsNone(history)
                self.assertEqual(reply[0], expected)

    def test_music_mode_rejects_unknown_or_duplicate_mode_before_upload(self):
        for values in ([""], ["dialogue"], ["MUSIC"], ["music", "music"]):
            with self.subTest(values=values):
                del self.handler.headers[gateway.VOICE_MODE_HEADER]
                for value in values:
                    self.handler.headers[gateway.VOICE_MODE_HEADER] = value
                with self.assertRaisesRegex(gateway.RequestError, "invalid_voice_mode"):
                    self.handler.speech()
        self.handler.body.assert_not_called()

    def music_context(self):
        suffix = "23;1;0;1\nУтренний мотив\x00Северный ветер\x00".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(suffix))
        self.handler.body.return_value = self.wav + suffix

    def test_explicit_yandex_request_starts_the_service_without_model(self):
        context = "23;0;0;0;0;3\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        with patch.object(gateway, "recognize", return_value="можешь включить яндекс музыку"), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
        model.assert_not_called()
        self.assertEqual(self.handler.reply.call_args.args[0], b"MUSIC START YANDEX")

    def test_explicit_music_start_and_polite_synonyms(self):
        for phrase in ("включи музыку", "давай включим музыку", "вруби музыку", "пожалуйста включи музыку",
                       "не могла бы включить музыку"):
            with self.subTest(phrase=phrase):
                _, _, reply = self.request(phrase, "new", audio=False)
                self.assertEqual(reply[0], "включи музыку".encode())
        catalog = gateway.parse_context("23;0;0;0;1;7\nУтренний мотив\0".encode())
        for phrase in ("не могла бы включить яндекс музыку", "вруби яндекс музыку",
                       "давай включим яндекс музыку", "включи пожалуйста яндекс музыку"):
            with self.subTest(phrase=phrase):
                self.assertEqual(gateway.direct_command(phrase, catalog), "MUSIC START YANDEX")
        decision = VoiceDecision((VoiceStep("MUSIC_PLAY", 0),), "")
        self.assertIsNone(command_from_model(decision, catalog, "не могла бы не включить музыку"))
        self.assertIsNone(command_from_model(decision, catalog, "не включай музыку"))

    def test_remote_music_context_guards_source_and_local_indices(self):
        catalog = gateway.parse_context("23;0;0;0;1;3\nУтренний мотив\0".encode())
        self.assertEqual(catalog["source"], "YANDEX")
        self.assertEqual(catalog["available_sources"], ["LOCAL", "YANDEX"])
        self.assertIsNone(gateway.direct_command("включи вк музыку", catalog))
        self.assertIsNone(gateway.direct_command("у тебя есть яндекс музыка", catalog))
        self.assertIsNone(gateway.direct_command("включи первый трек", catalog))
        self.assertEqual(gateway.direct_command("включи первый трек с карты", catalog), "MUSIC SELECT 23 0")
        start = VoiceDecision((VoiceStep("MUSIC_START_YANDEX", 0),), "")
        play = VoiceDecision((VoiceStep("MUSIC_PLAY", 0),), "")
        select = VoiceDecision((VoiceStep("SELECT", 0),), "")
        self.assertEqual(command_from_model(start, catalog, "включи яндекс музыку"), "PLAN MUSIC START YANDEX")
        self.assertIsNone(command_from_model(start, catalog, "выключи яндекс музыку"))
        self.assertIsNone(command_from_model(start, catalog, "включи вк музыку"))
        self.assertIsNone(command_from_model(play, catalog, "включи вк музыку"))
        self.assertIsNone(command_from_model(select, catalog, "включи первый трек"))
        legacy = gateway.parse_context("23;0;0;0\nУтренний мотив\0".encode())
        self.assertIsNone(gateway.direct_command("можешь включить яндекс музыку", legacy))
        self.assertIsNone(command_from_model(start, legacy, "включи яндекс музыку"))

    def test_explicit_music_start_allows_unknown_configured_provider_only(self):
        self.assertEqual(correct_music_service("включи вока музыку перокинезис"), "включи ВК Музыку перокинезис")
        self.assertEqual(correct_music_service("расскажи про вок музыку"), "расскажи про вок музыку")
        for phrase, source, wire in (
                ("включи яндекс музыку", "YANDEX", "MUSIC START YANDEX"),
                ("включи вок музыку", "VK", "MUSIC START VK"),
                ("включи вакам музыку", "VK", "MUSIC START VK"),
                ("включи вк музыку", "VK", "MUSIC START VK")):
            with self.subTest(source=source):
                context = "23;0;0;0;0;1;1\nУтренний мотив\0".encode()
                for header in (gateway.CONTEXT_HEADER, ACCOUNTS_HEADER):
                    if header in self.handler.headers:
                        del self.handler.headers[header]
                self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
                self.handler.headers[ACCOUNTS_HEADER] = "0;6"
                self.handler.body.return_value = self.wav + context
                self.handler.server.music_planner = True
                with patch.object(gateway, "recognize", return_value=phrase), \
                        patch.object(gateway, "model_answer") as model:
                    gateway.SpeechHandler.speech(self.handler)
                model.assert_not_called()
                self.assertEqual(self.handler.reply.call_args.args[0], wire.encode())

        for phrase, account_states in (
                ("включи яндекс музыку", ("2;6",)),
                ("включи вк музыку", ("4;6",)),
                ("включи вок музыку", ("4;6",)),
                ("включи вк музыку", ("0;2",)),
                ("включи яндекс музыку", ("bad",)),
                ("включи яндекс музыку", ("0;6", "2;6"))):
            with self.subTest(account_states=account_states):
                context = "23;0;0;0;0;1;1\nУтренний мотив\0".encode()
                for header in (gateway.CONTEXT_HEADER, ACCOUNTS_HEADER):
                    if header in self.handler.headers:
                        del self.handler.headers[header]
                self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
                for accounts in account_states:
                    self.handler.headers[ACCOUNTS_HEADER] = accounts
                self.handler.body.return_value = self.wav + context
                with patch.object(gateway, "recognize", return_value=phrase), \
                        patch.object(gateway, "model_answer") as model, \
                        patch.object(gateway, "synthesize", return_value=(self.wav, 1)) as synthesize:
                    gateway.SpeechHandler.speech(self.handler)
                model.assert_not_called()
                self.assertTrue(any("недоступна на колонке" in argument for argument in synthesize.call_args.args))

    def test_music_spelling_uses_model_and_checks_catalog_before_confirmation(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.side_effect = [None, token]
        self.handler.server.music_lookup = lookup
        decision = VoiceDecision((VoiceStep("MUSIC_FIND_TRACK", 0, "Asper X"),), "")
        conversation, _, reply = self.request("включи аспер икс", "new", audio=False, answer=decision)
        self.assertEqual(reply[0].decode(), "ANSWER Ты про Asper X?")
        self.assertEqual([call.args for call in lookup.resolve.call_args_list], [("аспер икс",), ("Asper X",)])
        _, _, reply = self.request("да", conversation)
        self.assertEqual(reply[0], ("MUSIC FIND " + token).encode())

    def test_voice_lookup_prefers_yandex_and_keeps_followup(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "a" * 32
        lookup = Mock()
        lookup.resolve.side_effect = [None, token]
        self.handler.server.music_lookup = lookup
        conversation, history, reply = self.request("включи утренний мотив", "new", audio=False)
        self.assertIsNotNone(conversation)
        self.assertIsNotNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER " + gateway.MUSIC_CLARIFY)
        _, history, reply = self.request("исполнитель север", conversation)
        self.assertIsNone(history)
        self.assertEqual(reply[0], ("MUSIC FIND " + token).encode())
        self.assertEqual([call.args for call in lookup.resolve.call_args_list],
                         [("утренний мотив",), ("утренний мотив север",)])

    def test_voice_lookup_accepts_replacement_title_after_clarification(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.side_effect = [None, token]
        self.handler.server.music_lookup = lookup
        conversation, _, _ = self.request("включи перикинезиса", "new", audio=False)
        _, _, reply = self.request("Кино", conversation)
        self.assertEqual(reply[0], ("MUSIC FIND " + token).encode())
        self.assertEqual([call.args for call in lookup.resolve.call_args_list],
                         [("перикинезиса",), ("кино",)])

    def test_voice_lookup_suggests_artist_and_confirms_once(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = gateway.MusicSuggestion("pyrokinesis", "Название", token)
        self.handler.server.music_lookup = lookup
        conversation, history, reply = self.request("включи прикинезиса", "new", audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Ты про pyrokinesis?")
        _, history, reply = self.request("а", conversation, audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0], gateway.MUSIC_NO_COMMAND)
        lookup.resolve.assert_called_once_with("прикинезиса")
        _, history, reply = self.request("да", conversation)
        self.assertIsNone(history)
        self.assertEqual(reply[0], ("MUSIC FIND " + token).encode())
        _, _, reply = self.request("ага", conversation, audio=False)
        self.assertFalse(reply[0].startswith(b"MUSIC FIND "))
        self.assertNotIn(token.encode(), reply[0])
        lookup.resolve.assert_called_once_with("прикинезиса")

    def test_voice_lookup_decline_replacement_and_expired_confirmation(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = gateway.MusicSuggestion("pyrokinesis", "Название", token)
        self.handler.server.music_lookup = lookup
        conversation, _, _ = self.request("включи прикинезиса", "new", audio=False)
        _, _, reply = self.request("нет", conversation, audio=False)
        self.assertEqual(reply[0].decode(), "ANSWER Хорошо.")
        conversation, _, _ = self.request("включи прикинезиса", conversation, audio=False)
        lookup.resolve.return_value = "c" * 32
        _, _, reply = self.request("Кино", conversation)
        self.assertEqual(reply[0], ("MUSIC FIND " + "c" * 32).encode())
        self.assertEqual(lookup.resolve.call_args.args, ("кино",))
        self.handler.server.conversations.music_suggestions[conversation] = (0, token)
        _, _, reply = self.request("верно", conversation, audio=False)
        self.assertFalse(reply[0].startswith(b"MUSIC FIND "))

    def test_voice_lookup_stops_repeating_missing_song_question(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        self.handler.server.music_lookup = Mock()
        self.handler.server.music_lookup.resolve.return_value = None
        conversation = "new"
        for phrase, expected in (("включи прикинезиса", gateway.MUSIC_CLARIFY),
                                 ("пирокинезис", gateway.MUSIC_CLARIFY_AGAIN),
                                 ("тезиса", gateway.MUSIC_NOT_FOUND)):
            conversation, history, _ = self.request(phrase, conversation, audio=False)
            self.assertIsNotNone(history)
            self.assertEqual(self.handler.server.conversations.resume(conversation)[1][-1][1], expected)
        history = (("включи прикинезиса", gateway.MUSIC_CLARIFY),)
        self.assertIsNone(gateway.music_followup_query("да", history))

    def test_voice_lookup_resolves_playlist_and_uses_its_name_for_confirmation(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = gateway.MusicSuggestion("Исполнитель", "Песня", token, "Оригинальное имя")
        self.handler.server.music_lookup = lookup
        conversation, history, reply = self.request("включи плейлист перокинезиса", "new", audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Ты про плейлист Оригинальное имя?")
        lookup.resolve.assert_called_once_with("перокинезиса", kind="playlist")
        _, _, reply = self.request("да, я про него", conversation)
        self.assertEqual(reply[0], ("MUSIC FIND " + token).encode())
        lookup.resolve.assert_called_once_with("перокинезиса", kind="playlist")

    def test_repeat_refers_to_offered_playlist_and_continue_does_not_reopen_it(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = gateway.MusicSuggestion("Исполнитель", "Песня", token, "Pyrokinesis")
        self.handler.server.music_lookup = lookup

        conversation, _, _ = self.request("включи плейлист перокенезис", "new", audio=False)
        _, history, reply = self.request("включи его на повторе", conversation)
        self.assertIsNone(history)
        self.assertEqual(reply[0], f"PLAN MUSIC FIND {token};MUSIC ORDER REPEAT".encode())
        lookup.resolve.assert_called_once_with("перокенезис", kind="playlist")

        _, history, reply = self.request("продолжай", conversation, audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Нет прерванного ответа.")

    def test_repeat_playlist_keeps_order_after_name_correction_and_confirmation(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        suggestion = gateway.MusicSuggestion("Исполнитель", "Песня", token, "Pyrokinesis")
        lookup.resolve.side_effect = [None, suggestion, token]
        self.handler.server.music_lookup = lookup

        conversation, history, reply = self.request(
            "включи плейлист поликинезиса на повторе", "new", audio=False)
        self.assertIsNotNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER " + gateway.PLAYLIST_CLARIFY)
        lookup.resolve.assert_called_with("поликинезиса", kind="playlist")

        _, history, reply = self.request("плейлист пирокенезис", conversation, audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER Ты про плейлист Pyrokinesis?")
        lookup.resolve.assert_called_with("пирокенезис", kind="playlist")

        self.assertFalse(gateway.music_confirmation("да, но включи другую песню"))
        expected = f"PLAN MUSIC FIND {token};MUSIC ORDER REPEAT".encode()
        _, _, reply = self.request("да", conversation)
        self.assertEqual(reply[0], expected)
        _, _, reply = self.request("включи плейлист пирокинезис на повторе", "new")
        self.assertEqual(reply[0], expected)

    def test_compound_music_plan_checks_name_and_requested_settings_before_lookup(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = token
        self.handler.server.music_lookup = lookup
        recognized = "поставь громкость на тридцать семь процентов и включи плейлист перокинезиса"
        find = VoiceStep("MUSIC_FIND_PLAYLIST", 0, "перокинезиса")
        volume = VoiceStep("VOLUME_SET", 37)
        for steps in ((find,), (volume,), (VoiceStep("VOLUME_SET", 93), find),
                      (volume, VoiceStep("MUSIC_FIND_PLAYLIST", 0, "другой исполнитель")),
                      (volume, VoiceStep("MUSIC_FIND_TRACK", 0, "перокинезиса")),
                      (volume, find, VoiceStep("MUSIC_NEXT", 0))):
            with self.subTest(steps=steps):
                _, history, reply = self.request(recognized, audio=False, answer=VoiceDecision(steps, ""))
                self.assertEqual(history, ())
                self.assertTrue(reply[0].startswith(b"ANSWER "))
                lookup.resolve.assert_not_called()
        _, history, reply = self.request(recognized, answer=VoiceDecision((volume, find), ""))
        self.assertEqual(history, ())
        self.assertEqual(reply[0], f"PLAN VOLUME SET 37;MUSIC FIND {token}".encode())
        lookup.resolve.assert_called_once_with("перокинезиса", kind="playlist")

    def test_compound_music_suggestion_confirms_whole_plan_once(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        token = "b" * 32
        lookup = Mock()
        lookup.resolve.return_value = gateway.MusicSuggestion("Исполнитель", "Песня", token, "Оригинальное имя")
        self.handler.server.music_lookup = lookup
        recognized = "поставь громкость на тридцать семь процентов и включи плейлист перокинезиса"
        plan = VoiceDecision((VoiceStep("VOLUME_SET", 37),
                              VoiceStep("MUSIC_FIND_PLAYLIST", 0, "перокинезиса")), "")
        conversation, _, reply = self.request(recognized, "new", audio=False, answer=plan)
        self.assertEqual(reply[0].decode(), "ANSWER Ты про плейлист Оригинальное имя?")
        self.assertNotIn(token, repr(self.handler.server.conversations.resume(conversation)[1]))
        _, _, reply = self.request("да", conversation)
        self.assertEqual(reply[0], f"PLAN VOLUME SET 37;MUSIC FIND {token}".encode())
        _, _, reply = self.request("ага", conversation, audio=False)
        self.assertFalse(reply[0].startswith(b"PLAN "))
        lookup.resolve.assert_called_once_with("перокинезиса", kind="playlist")
        conversation, _, _ = self.request(recognized, "new", audio=False, answer=plan)
        _, _, reply = self.request("нет", conversation, audio=False)
        self.assertEqual(reply[0].decode(), "ANSWER Хорошо.")
        _, _, reply = self.request("ага", conversation, audio=False)
        self.assertFalse(reply[0].startswith(b"PLAN "))

    def test_model_music_lookup_query_is_scoped_to_named_steps(self):
        result = model_result({"steps": [{"action": "MUSIC_FIND_TRACK", "index": 0, "query": "Кино"},
                                         {"action": "VOLUME_SET", "index": 25, "query": None}], "answer": ""})
        self.assertEqual(result.steps, (VoiceStep("MUSIC_FIND_TRACK", 0, "Кино"), VoiceStep("VOLUME_SET", 25)))
        for step in ({"action": "MUSIC_FIND_TRACK", "index": 0},
                     {"action": "MUSIC_FIND_TRACK", "index": 0, "query": "x\ny"},
                     {"action": "VOLUME_SET", "index": 25, "query": "Кино"}):
            with self.subTest(step=step), self.assertRaises(ValueError):
                model_result({"steps": [step], "answer": ""})

    def test_voice_lookup_ignores_background_and_old_catalog(self):
        lookup = Mock()
        self.handler.server.music_lookup = lookup
        self.music_context()
        self.assertEqual(self.request("включи северный ветер")[2][0], b"MUSIC SELECT 23 1")
        context = "23;0;0;1;1;3;1\nУтренний мотив\0".encode()
        self.handler.headers.replace_header(gateway.CONTEXT_HEADER, str(len(context)))
        self.handler.body.return_value = self.wav + context
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        self.request("включи утренний мотив", answer=VoiceDecision((), "Какую песню?"))
        lookup.resolve.assert_not_called()

    def test_capability_question_gets_music_facts(self):
        context = "23;0;0;0;0;3;1\nУтренний мотив\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.body.return_value = self.wav + context
        self.handler.server.music_lookup = Mock()
        with patch.object(gateway, "recognize", return_value="что ты умеешь"), \
                patch.object(gateway, "generate_answer", return_value=VoiceDecision((), "Ответ")) as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
            self.handler.speech()
        self.assertTrue(model.call_args.kwargs["catalog"]["find"])
        self.assertEqual(model.call_args.kwargs["catalog"]["available_sources"], ["LOCAL", "YANDEX"])
        self.handler.server.music_lookup.resolve.assert_not_called()

    def test_music_lookup_validates_ready_ticket(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            (path / "music.json").write_text(json.dumps({"owner": "secret-" + "x" * 32}), encoding="utf-8")
            lookup = gateway.MusicLookup({"url": "https://127.0.0.1:9444/api/yandex/resolve",
                                          "credentials_file": "music.json"}, path)
        lookup.opener = MagicMock()
        response = lookup.opener.open.return_value.__enter__.return_value
        token = "f" * 32
        response.read.return_value = json.dumps({"state": "ready", "ticket": token}).encode()
        self.assertEqual(lookup.resolve("тест"), token)
        request = lookup.opener.open.call_args.args[0]
        self.assertTrue(request.get_header("Authorization").startswith("Basic "))
        self.assertEqual(json.loads(request.data), {"query": "тест"})
        self.assertEqual(lookup.resolve("тест", kind="playlist"), token)
        request = lookup.opener.open.call_args.args[0]
        self.assertEqual(json.loads(request.data), {"query": "тест", "kind": "playlist"})
        response.read.return_value = b'{"state":"ready","ticket":"not-a-ticket"}'
        with self.assertRaises(gateway.RequestError):
            lookup.resolve("тест")
        response.read.return_value = json.dumps({"state": "suggestion", "artist": "pyrokinesis",
                                                 "title": "Песня", "ticket": token}).encode()
        self.assertEqual(lookup.resolve("тест"), gateway.MusicSuggestion("pyrokinesis", "Песня", token))
        response.read.return_value = json.dumps({"state": "suggestion", "artist": "Имя\nДругое",
                                                 "title": "Песня", "ticket": token}).encode()
        with self.assertRaises(gateway.RequestError):
            lookup.resolve("тест")

    def test_music_catalog_selects_generation_and_index(self):
        self.music_context()
        for background in (False, True):
            if background:
                self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
            self.handler.reply.reset_mock()
            with patch.object(gateway, "recognize", return_value="включи песню про ветер") as recognize, \
                    patch.object(gateway, "generate_answer",
                                 return_value=VoiceDecision((VoiceStep("SELECT", 1),), "")) as model:
                self.handler.speech()
            self.assertEqual(recognize.call_args.args[-1], self.wav)
            self.assertEqual(model.call_args.kwargs["catalog"]["tracks"], ["Утренний мотив", "Северный ветер"])
            self.handler.reply.assert_called_once_with(b"PLAN MUSIC SELECT 23 1", "text/plain; charset=utf-8", "message")

    def test_music_catalog_invalid_index_and_negative_do_not_execute(self):
        self.music_context()
        for text, output in (("включи песню про ветер", VoiceDecision((VoiceStep("SELECT", 2),), "")),
                             ("не включай эту песню", VoiceDecision((VoiceStep("SELECT", 1),), "")),
                             ("включи песню про ветер", VoiceDecision((), "SELECT 1"))):
            _, _, reply = self.request(text, audio=False, answer=output)
            self.assertTrue(reply[0].startswith(b"ANSWER "))

    def test_music_direct_repeat_and_invalid_catalog(self):
        self.music_context()
        with patch.object(gateway, "recognize", return_value="повторяй все треки"), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
        model.assert_not_called()
        self.handler.reply.assert_called_once_with(b"MUSIC ORDER REPEAT", "text/plain; charset=utf-8", "message")
        _, history, reply = self.request("включи последний трек из списка")
        self.assertIsNone(history)
        self.assertEqual(reply[0], b"MUSIC SELECT 23 1")
        _, history, reply = self.request("включи мелодии утренней мотив")
        self.assertIsNone(history)
        self.assertEqual(reply[0], b"MUSIC SELECT 23 0")
        self.handler.body.return_value += b"bad"
        with self.assertRaisesRegex(gateway.RequestError, "invalid_music_context"):
            self.handler.speech()

    def test_explicit_play_with_repeat_starts_music(self):
        self.music_context()
        with patch.object(gateway, "recognize", return_value="включи музыку на повторе"), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
        model.assert_not_called()
        self.handler.reply.assert_called_once_with(b"PLAN MUSIC ORDER REPEAT;MUSIC PLAY",
                                                  "text/plain; charset=utf-8", "message")

    def test_composed_actions_without_catalog_keep_model_order(self):
        decision = VoiceDecision((VoiceStep("VOLUME_DOWN", 0), VoiceStep("TIMER_START", 0)), "")
        _, _, reply = self.request("сделай тише и запусти таймер", answer=decision)
        self.assertEqual(reply[0], b"PLAN VOLUME DOWN;TIMER START")
        self.assertIsNone(command_from_model(decision, None, "сделай тише и запусти таймер", background=True))
        self.assertIsNone(command_from_model(decision, None, "сделай тише, но не запускай таймер"))

    def test_device_actions_run_without_catalog_or_language_model(self):
        for phrase, command in (
                ("поставь будильник на девять утра завтра", "ALARM TOMORROW 540"),
                ("поставь будильник на девять утразавтра", "ALARM TOMORROW 540"),
                ("Разбуди меня завтра в 09:00.", "ALARM TOMORROW 540"),
                ("поставь будильник сегодня на девять тридцать вечера", "ALARM TODAY 1290"),
                ("завтра разбуди меня в девять часов ноль пять минут", "ALARM TOMORROW 545"),
                ("поставь будильник на двадцать три", "ALARM NEXT 1380"),
                ("напомни завтра в двенадцать ночи", "REMINDER TOMORROW 0"),
                ("выключи третий будильник", "ALARM OFF 3"),
                ("отключи напоминание номер два", "REMINDER OFF 2"),
                ("отложи будильник", "ALARM SNOOZE"),
                ("начни запись на диктофон", "REC START"),
                ("останови запись", "REC STOP"),
                ("прослушай последнюю запись", "REC PLAY"),
                ("прослушай новое сообщение", "MESSAGE PLAY"),
                ("запиши сообщение", "MESSAGE NEW"),
                ("ответь на сообщение", "MESSAGE REPLY"),
                ("запусти секундомер", "STOPWATCH START"),
                ("сбрось помодоро", "POMODORO RESET"),
                ("открой будильники", "OPEN ALARMS"),
                ("открой часы", "OPEN CLOCK"),
                ("открой диктофон", "OPEN RECORDER"),
                ("открой сообщения", "OPEN MESSAGES"),
                ("перемотай назад на десять секунд", "MUSIC SEEK -10"),
                ("перемотай песню вперёд на две минуты", "MUSIC SEEK 120"),
                ("задай таймер на пять минут и запусти его", "TIMER MINUTES 5;TIMER START"),
                ("установи таймер на пять минут", "TIMER MINUTES 5")):
            with self.subTest(phrase=phrase):
                _, history, reply = self.request(phrase)
                self.assertIsNone(history)
                self.assertEqual(reply[0], f"PLAN {command}".encode("ascii"))

    def test_model_cannot_change_alarm_date_time_or_replace_alarm_with_timer(self):
        for phrase in ("не поставь будильник на девять утра завтра", "поставь будильник на 09:00 послезавтра",
                       "поставь будильник завтра", "поставь будильник завтра в 09:70",
                       "поставь будильник завтра в двадцать пять",
                       "поставь будильник завтра в 09:00 или в 10:00"):
            with self.subTest(phrase=phrase):
                self.assertIsNone(gateway.direct_device_command(phrase, False))
                alarm = VoiceDecision((VoiceStep("ALARM_TOMORROW", 540),), "")
                self.assertIsNone(command_from_model(alarm, None, phrase))
        phrase = "поставь будильник на девять утра завтра и сделай тише"
        for action, index in (("ALARM_TODAY", 540), ("ALARM_TOMORROW", 90), ("TIMER_MINUTES", 90)):
            decision = VoiceDecision((VoiceStep(action, index),), "")
            self.assertIsNone(command_from_model(decision, None, phrase))
        decision = VoiceDecision((VoiceStep("ALARM_TOMORROW", 540), VoiceStep("VOLUME_DOWN", 0)), "")
        self.assertEqual(command_from_model(decision, None, phrase), "PLAN ALARM TOMORROW 540;VOLUME DOWN")

    def test_foreground_actions_do_not_run_in_background_mode(self):
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        for phrase in ("поставь будильник на девять утра завтра", "начни запись", "прослушай новое сообщение"):
            with self.subTest(phrase=phrase):
                _, _, reply = self.request(phrase)
                self.assertEqual(reply[0], b"NO_COMMAND")
        _, _, reply = self.request("перемотай назад на десять секунд")
        self.assertEqual(reply[0], b"PLAN MUSIC SEEK -10")

    def test_invalid_steps_and_wire_length_reject_whole_plan(self):
        with self.assertRaises(ValueError):
            model_result({"steps": [{"action": "TIMER_START", "index": 1}], "answer": ""})
        with self.assertRaises(ValueError):
            model_result({"steps": [{"action": "MUSIC_PLAY", "index": 0}] * 5, "answer": ""})
        catalog = {"generation": 4294967295, "tracks": ["песня"] * 33}
        decision = model_result({"steps": [{"action": "SELECT", "index": 32}] * 4, "answer": ""})
        self.assertIsNone(command_from_model(decision, catalog, "включи песню"))

    def test_numeric_actions_and_dnd_mode(self):
        steps = (VoiceStep("TIMER_MINUTES", 5), VoiceStep("TIMER_START", 0), VoiceStep("DND_ON", 0),
                 VoiceStep("BRIGHTNESS_SET", 50))
        decision = VoiceDecision(steps, "")
        self.assertEqual(command_from_model(decision, None, "поставь таймер на пять минут, включи не беспокоить и "
                                                           "установи яркость на пятьдесят"),
                         "PLAN TIMER MINUTES 5;TIMER START;DND ON;BRIGHTNESS SET 50")
        volume = model_result({"steps": [{"action": "VOLUME_SET", "index": 100}], "answer": ""})
        self.assertEqual(command_from_model(volume, None, "выставь громкость на сто", background=True),
                         "PLAN VOLUME SET 100")
        for action, index in (("TIMER_MINUTES", 0), ("TIMER_MINUTES", 181), ("VOLUME_SET", 101),
                              ("BRIGHTNESS_SET", 101), ("DND_OFF", 1)):
            with self.subTest(action=action, index=index), self.assertRaises(ValueError):
                model_result({"steps": [{"action": action, "index": index}], "answer": ""})
        self.assertIsNone(command_from_model(VoiceDecision((VoiceStep("DND_ON", 0),), ""),
                                             None, "включи не беспокоить", background=True))
        self.assertIsNone(command_from_model(VoiceDecision((VoiceStep("DND_OFF", 0),), ""),
                                             None, "не выключай режим не беспокоить"))

    def test_petbox_candidate_above_music_excludes_other_phrases(self):
        for phrase in ("бербокс", "бидбокс дитбокс"):
            self.assertTrue(gateway.corroborates_petbox_wake(phrase))
        for phrase in ("битбокс", "бокс", "пёс бокс", "петбокс стоит на столе", "битбокс битбокс"):
            self.assertFalse(gateway.corroborates_petbox_wake(phrase))

    def test_numeric_volume_without_model_during_music(self):
        for phrase, volume in (("громкость десять", 100), ("громкость один", 10),
                               ("громкость пять", 50), ("поставь громкость на 10 процентов", 10),
                               ("выставь громкость 5", 50), ("громкость 37", 37)):
            with self.subTest(phrase=phrase):
                _, _, reply = self.request(phrase)
                self.assertEqual(reply[0], f"PLAN VOLUME SET {volume}".encode())

    def test_spoken_repeat_modes_work_during_music_without_model(self):
        self.music_context()
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        for phrase, order in (
                ("зацикли этот трек", "TRACK"),
                ("зацекли этот трек", "TRACK"),
                ("играй весь список по кругу", "REPEAT"),
                ("играй в случайном порядке", "SHUFFLE"),
                ("отключи повтор", "SINGLE")):
            with self.subTest(phrase=phrase), patch.object(gateway, "recognize", return_value=phrase), \
                    patch.object(gateway, "generate_answer") as model:
                self.handler.speech()
                model.assert_not_called()
                self.assertEqual(self.handler.reply.call_args.args[0], f"MUSIC ORDER {order}".encode("ascii"))

    def test_exact_track_number_overrides_model_and_rejects_missing_position(self):
        self.music_context()
        for phrase in ("включи второй трек", "поставь трек номер два", "выбери трек 2 из списка"):
            with self.subTest(phrase=phrase):
                _, history, reply = self.request(phrase)
                self.assertIsNone(history)
                self.assertEqual(reply[0], b"MUSIC SELECT 23 1")
        _, history, reply = self.request("включи трек номер семь", audio=False)
        self.assertIsNone(history)
        self.assertEqual(reply[0].decode(), "ANSWER В списке нет трека с таким номером.")
        large_catalog = {"generation": 42, "tracks": [str(i) for i in range(33)]}
        self.assertEqual(gateway.direct_command("включи тридцать третий трек", large_catalog), "MUSIC SELECT 42 32")
        self.assertEqual(gateway.direct_command("проиграй трек номер двадцать три", large_catalog), "MUSIC SELECT 42 22")

    def test_exact_transliterated_title_works_during_music(self):
        context = "23;0;0;1\nУтренний мотив\0Linkin Park\0Coldplay\0".encode()
        self.handler.headers[gateway.CONTEXT_HEADER] = str(len(context))
        self.handler.headers[gateway.VOICE_MODE_HEADER] = "music"
        self.handler.body.return_value = self.wav + context
        with patch.object(gateway, "recognize", return_value="включи линкин парк"), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
        model.assert_not_called()
        self.handler.reply.assert_called_once_with(b"MUSIC SELECT 23 1", "text/plain; charset=utf-8", "message")
        ambiguous = {"generation": 23, "tracks": ["Linkin Park", "Линкин парк"]}
        self.assertIsNone(gateway.direct_command("включи линкин парк", ambiguous))

    def test_release_question_uses_configured_hosted_search_and_voices_answer(self):
        cloud = Mock(web_search_model="gpt-4.1-mini")
        cloud.recognize.return_value = "найди дату выхода игры гта шесть"
        sources = [{"title": "Издатель", "url": "https://example.com/release"}]
        cloud.search.return_value = ("Издатель пока не объявил дату.", sources)
        cloud.synthesize.return_value = (self.wav, 0.02)
        self.handler.server.cloud = cloud
        self.handler.server.recognizer_factory = None
        self.handler.trace = {"timings": {}}
        with patch.object(gateway, "lookup_reference") as local_search:
            self.handler.speech()
        cloud.search.assert_called_once_with("найди дату выхода игры гта шесть", ())
        cloud.chat.assert_not_called()
        local_search.assert_not_called()
        cloud.synthesize.assert_called_once_with("Издатель пока не объявил дату.")
        self.assertEqual(self.handler.trace["research_sources"], sources)
        self.assertEqual(self.handler.trace["route"], "research")
        self.assertEqual(self.handler.trace["output"], "wav")

    def test_research_attaches_references_without_catalog(self):
        self.music_context()
        self.handler.trace = {"timings": {}}
        reference = {"title": "Байкал", "excerpt": "Пресное озеро", "url": "https://ru.wikipedia.org/wiki/Байкал"}
        with patch.object(gateway, "lookup_reference", return_value=[reference]) as lookup, \
                patch.object(gateway, "recognize", return_value="поищи в интернете байкал"), \
                patch.object(gateway, "generate_answer", return_value="Байкал — озеро.") as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
            self.handler.speech()
        lookup.assert_called_once_with("байкал")
        self.assertNotIn("catalog", model.call_args.kwargs)
        self.assertEqual(model.call_args.kwargs["facts"]["online_reference"], [reference])
        self.assertEqual(self.handler.trace["research_sources"], [reference["url"]])

    def test_local_facts_skip_model_and_preserve_conversation(self):
        conversation, _, _ = self.request("запомни вопрос", "new")
        previous = list(self.handler.server.conversations.active.items())
        self.handler.headers[gateway.LOCAL_INFO_HEADER] = "09:05;-37;71"
        for phrase, answer in (
            ("который час", "Сейчас 09:05."), ("сколько времени", "Сейчас 09:05."),
            ("сейчас час", "Сейчас 09:05."), ("скажи который час", "Сейчас 09:05."),
            ("которая сейчас час", "Сейчас 09:05."), ("которая сейчас часом", "Сейчас 09:05."),
            ("которая сейчас часа", "Сейчас 09:05."), ("какой сейчас час", "Сейчас 09:05."),
            ("скажи время", "Сейчас 09:05."), ("какая погода", "Сейчас минус 3,7 градуса, снег."),
            ("погода", "Сейчас минус 3,7 градуса, снег."), ("скажи погоду", "Сейчас минус 3,7 градуса, снег."),
        ):
            with self.subTest(phrase=phrase):
                caption = ("ANSWER " + answer).encode()
                token, history, response = self.request(phrase, conversation)
                self.assertIsNone(token)
                self.assertIsNone(history)
                self.assertEqual(response, (self.wav, "audio/wav", "message", caption))
                token, history, response = self.request(phrase, conversation, audio=False)
                self.assertIsNone(token)
                self.assertIsNone(history)
                self.assertEqual(response, (caption, "text/plain; charset=utf-8", "message"))
        self.assertEqual(list(self.handler.server.conversations.active.items()), previous)
        _, history, response = self.request("не говори который час", audio=False)
        self.assertEqual(history, ())
        self.assertEqual(response[0], "ANSWER Ответ".encode())

    def test_local_info_validation_and_independent_fields(self):
        unknown_time = "Не знаю текущее время"
        unknown_weather = "Нет свежего прогноза"
        for header, time_answer, weather_answer in (
            (None, unknown_time, unknown_weather),
            ("-;-;-", unknown_time, unknown_weather),
            ("23:59;-;-", "Сейчас 23:59.", unknown_weather),
            ("24:01;210;3", unknown_time, "Сейчас 21 градус, пасмурно."),
            ("00:00;1501;0", "Сейчас 00:00.", unknown_weather),
            ("00:00;-1500;67", "Сейчас 00:00.", "Сейчас минус 150 градусов, ледяной дождь."),
            ("00:60;11;10", unknown_time, "Сейчас 1,1 градуса."),
            ("08:00;21;100", "Сейчас 08:00.", unknown_weather),
            ("08:00;-;1", "Сейчас 08:00.", unknown_weather),
            ("08:00;1;-", "Сейчас 08:00.", unknown_weather),
            ("08:00;1", unknown_time, unknown_weather),
        ):
            with self.subTest(header=header):
                headers = Message()
                if header is not None:
                    headers[gateway.LOCAL_INFO_HEADER] = header
                facts = gateway.local_facts(headers)
                self.assertEqual(gateway.local_answer("который час", facts), time_answer)
                self.assertEqual(gateway.local_answer("погода", facts), weather_answer)
        headers[gateway.LOCAL_INFO_HEADER] = "08:00;21;0"
        facts = gateway.local_facts(headers)
        self.assertEqual(gateway.local_answer("который час", facts), unknown_time)
        self.assertEqual(gateway.local_answer("погода", facts), unknown_weather)

    def test_device_facts_context_for_local_and_general_questions(self):
        headers = self.handler.headers
        headers[gateway.LOCAL_INFO_HEADER] = "09:05;-37;71"
        headers[gateway.LOCAL_PLACE_HEADER] = quote("Санкт-Петербург, RU", safe="")
        headers[gateway.LOCAL_DATE_HEADER] = "2026-12-04"
        headers[gateway.WEATHER_AT_HEADER] = "1796364000"
        with patch.object(gateway.time, "time", return_value=1796364300):
            facts = gateway.local_facts(headers)
            self.assertEqual(facts["местное время устройства"], "09:05")
            self.assertEqual(facts["местная дата устройства"], "2026-12-04")
            self.assertEqual(facts["сохранённое место для прогноза"], "Санкт-Петербург, RU")
            self.assertEqual(facts["свежий прогноз"]["температура на высоте 2 м, °C"], -3.7)
            self.assertEqual(facts["свежий прогноз"]["условия"], "снег")
            self.assertEqual(facts["свежий прогноз"]["источник"], "Open-Meteo")
            self.assertTrue(facts["свежий прогноз"]["время данных прогноза UTC"].endswith("+00:00"))
            for phrase, prefix in (
                ("где ты находишься", "Для погоды сохранено место: Санкт-Петербург, RU."),
                ("какая сегодня дата", "Сегодня 4 декабря 2026 года."),
                ("ты сама измеряешь погоду", "Уличного датчика у меня нет. Прогноз Open-Meteo"),
                ("откуда данные о погоде", "Погоду беру из прогноза Open-Meteo"),
                ("на какое время прогноз", "Данные Open-Meteo на"),
            ):
                with self.subTest(phrase=phrase):
                    _, history, response = self.request(phrase, audio=False)
                    self.assertIsNone(history)
                    self.assertTrue(response[0].decode().startswith("ANSWER " + prefix))
            self.assertIsNone(gateway.local_answer("если спросят где ты находишься", facts))
            for phrase in ("где измерял погоду", "где ты измеряла погоду"):
                self.assertEqual(gateway.local_answer(phrase, facts),
                                 "Уличного датчика у меня нет. Прогноз Open-Meteo для места: Санкт-Петербург, RU.")
            with patch.object(gateway, "recognize", return_value="нужен ли сегодня зонт"), \
                    patch.object(gateway, "generate_answer", return_value="Возьми зонт.") as model, \
                    patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
                self.handler.speech()
            self.assertEqual(model.call_args[1]["facts"], {})

    def test_release_date_followup_uses_dialogue_but_never_device_forecast(self):
        self.handler.headers[gateway.LOCAL_PLACE_HEADER] = "59.96%2C%2030.16"
        self.handler.headers[gateway.LOCAL_INFO_HEADER] = "09:28;25;2"
        with patch.object(gateway, "lookup_reference", return_value=[]):
            token, _, _ = self.request("найди дата выхода когда шесть", "new")
        self.handler.headers.replace_header(gateway.CONVERSATION_HEADER, token)
        with patch.object(gateway, "recognize", return_value="я имею в виду года шесть"), \
                patch.object(gateway, "generate_answer", return_value="Уточни название игры.") as model, \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)), \
                patch.object(gateway, "reverse_weather_place") as geocode:
            self.handler.speech()
        self.assertEqual(model.call_args.args[3][0][0], "найди дата выхода когда шесть")
        self.assertIn("не нашлось подходящей статьи", model.call_args.args[3][0][1])
        self.assertEqual(model.call_args.kwargs["facts"], {})
        geocode.assert_not_called()

    def test_optional_headers_reject_invalid_values_independently(self):
        headers = Message()
        for place in ("%00Moscow", "Moscow%0D%0ARU", "%ff", "Moscow%5", "Moscow+RU", "x" * 69):
            with self.subTest(place=place):
                headers[gateway.LOCAL_PLACE_HEADER] = place
                self.assertNotIn("сохранённое место для прогноза", gateway.local_facts(headers))
                del headers[gateway.LOCAL_PLACE_HEADER]
        headers[gateway.LOCAL_PLACE_HEADER] = quote("59.93, 30.31", safe="")
        self.assertEqual(gateway.local_facts(headers)["координаты прогноза"], "59.93, 30.31")
        headers[gateway.LOCAL_PLACE_HEADER] = "Paris"
        headers[gateway.LOCAL_DATE_HEADER] = "2026-02-29"
        headers[gateway.LOCAL_INFO_HEADER] = "09:05;210;3"
        facts = gateway.local_facts(headers)
        self.assertNotIn("сохранённое место для прогноза", facts)
        self.assertNotIn("местная дата устройства", facts)
        self.assertIn("свежий прогноз", facts)
        self.assertEqual(facts["местное время устройства"], "09:05")
        with patch.object(gateway.time, "time", return_value=1796364300):
            for stale in ("1796357099", "1796364301", "1796364300000", "yesterday"):
                with self.subTest(stamp=stale):
                    headers[gateway.WEATHER_AT_HEADER] = stale
                    facts = gateway.local_facts(headers)
                    self.assertNotIn("свежий прогноз", facts)
                    self.assertEqual(facts["местное время устройства"], "09:05")
                    del headers[gateway.WEATHER_AT_HEADER]
            headers[gateway.WEATHER_AT_HEADER] = "1796364000"
            headers[gateway.WEATHER_AT_HEADER] = "1796364000"
            self.assertNotIn("свежий прогноз", gateway.local_facts(headers))

    def test_command_shaped_model_output_is_caption(self):
        self.handler.headers["X-PetBox-Voice-Type"] = "wish"
        with patch.object(gateway, "recognize", return_value="не запускай таймер"), \
                patch.object(gateway, "generate_answer", return_value="запусти таймер"), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)):
            gateway.SpeechHandler.speech(self.handler)
        self.handler.reply.assert_called_once_with(
            self.wav, "audio/wav", "wish", "ANSWER запусти таймер".encode())

    def test_synthesis_error_falls_back_to_answer_text(self):
        with patch.object(gateway, "recognize", return_value="какая столица франции"), \
                patch.object(gateway, "generate_answer", return_value="Париж"), \
                patch.object(gateway, "synthesize", side_effect=gateway.RequestError(503, "tts_failed")):
            gateway.SpeechHandler.speech(self.handler)
        self.handler.reply.assert_called_once_with("ANSWER Париж".encode(), "text/plain; charset=utf-8", "message")

    def test_duplicate_voice_type_rejected_before_body(self):
        self.handler.headers["X-PetBox-Voice-Type"] = "wish"
        self.handler.headers["X-PetBox-Voice-Type"] = "message"
        with self.assertRaisesRegex(gateway.RequestError, "invalid_voice_type"):
            gateway.SpeechHandler.speech(self.handler)
        self.handler.body.assert_not_called()

    def test_conversations_are_isolated_and_opt_in(self):
        long_text = "я" * 550
        first, history, _ = self.request(long_text, "new", answer="Первый")
        self.assertRegex(first, r"^[0-9a-f]{32}$")
        self.assertEqual(history, ())
        second, history, _ = self.request("другой разговор", "new", answer="Другой")
        self.assertNotEqual(first, second)
        self.assertEqual(history, ())
        updated, history, response = self.request("продолжение", first, audio=False)
        self.assertEqual(updated, first)
        self.assertEqual(history, ((long_text, "Первый"),))
        self.assertEqual(response, ("ANSWER Ответ".encode(), "text/plain; charset=utf-8", "message"))
        same, history, _ = self.request("ещё вопрос", first)
        self.assertEqual(same, first)
        self.assertEqual(history, ((long_text, "Первый"), ("продолжение", "Ответ")))
        _, history, _ = self.request("четвёртый вопрос", first)
        self.assertEqual(history, (("продолжение", "Ответ"), ("ещё вопрос", "Ответ")))
        _, history, _ = self.request("продолжить второй", second)
        self.assertEqual(history, (("другой разговор", "Другой"),))
        token, history, _ = self.request("старый клиент")
        self.assertIsNone(token)
        self.assertEqual(history, ())
        self.assertEqual(len(self.handler.server.conversations.active), 2)

    def test_followup_keeps_the_end_of_an_overlong_question(self):
        long_text = "Вопрос о коробке. " + "середина " * 220 + "Код в конце — синий маяк."
        token, _, _ = self.request(long_text, "new", answer="Запомнила")
        _, history, _ = self.request("Какой был код?", token)
        previous, answer = history[0]
        self.assertEqual(answer, "Запомнила")
        self.assertTrue(previous.startswith("Вопрос о коробке. "))
        self.assertTrue(previous.endswith("Код в конце — синий маяк."))
        self.assertLessEqual(len(previous), gateway.CONVERSATION_INPUT_CHARS)

    def test_unknown_expired_and_least_recent_tokens_start_fresh(self):
        unknown = "a" * 32
        with patch.object(gateway.time, "monotonic", return_value=50) as clock:
            oldest, history, _ = self.request("неизвестный", unknown)
            self.assertNotEqual(oldest, unknown)
            self.assertEqual(history, ())
            retained = [self.request(str(n), "new")[0] for n in range(7)]
            self.request("обновить", oldest)
            self.request("девятый", "new")
            newest, history, _ = self.request("вытеснен", retained[0])
            self.assertNotEqual(newest, retained[0])
            self.assertEqual(history, ())
            self.assertEqual(len(self.handler.server.conversations.active), 8)
            clock.return_value = 169
            same, history, _ = self.request("ещё помним", oldest)
            self.assertEqual(same, oldest)
            self.assertTrue(history)
            clock.return_value = 170
            fresh, history, _ = self.request("срок истёк", newest)
            self.assertNotEqual(fresh, newest)
            self.assertEqual(history, ())

    def test_commands_and_model_failures_leave_history_untouched(self):
        with patch.object(gateway.time, "monotonic", return_value=100) as clock:
            token, _, _ = self.request("начало", "new", answer="Исходный")
            before = list(self.handler.server.conversations.active.items())
            clock.return_value = 219
            result, history, _ = self.request("запусти таймер", token)
            self.assertIsNone(result)
            self.assertIsNone(history)
            self.assertEqual(list(self.handler.server.conversations.active.items()), before)
            self.handler.reply.reset_mock()
            with patch.object(gateway, "recognize", return_value="повтори вопрос"), \
                    patch.object(gateway, "generate_answer", side_effect=gateway.RequestError(502, "model_unavailable")):
                with self.assertRaises(gateway.RequestError):
                    gateway.SpeechHandler.speech(self.handler)
            self.handler.reply.assert_not_called()
            self.assertEqual(list(self.handler.server.conversations.active.items()), before)
            clock.return_value = 220
            fresh, history, _ = self.request("истёк", token)
            self.assertNotEqual(fresh, token)
            self.assertEqual(history, ())

    def test_invalid_or_duplicate_conversation_rejected_before_body(self):
        header = gateway.CONVERSATION_HEADER
        for values in ([""], ["NEW"], ["new", "new"], ["a" * 31], ["A" * 32], ["a" * 32 + " "],
                       ["new,new"], ["g" * 32]):
            with self.subTest(values=values):
                if header in self.handler.headers:
                    del self.handler.headers[header]
                for value in values:
                    self.handler.headers[header] = value
                with self.assertRaisesRegex(gateway.RequestError, "invalid_conversation") as raised:
                    gateway.SpeechHandler.speech(self.handler)
                self.assertEqual(raised.exception.status, 400)
                self.handler.body.assert_not_called()

    def test_reply_encodes_conversation_header_only_when_present(self):
        wire = self.handler
        wire.send_response = Mock()
        wire.send_header = Mock()
        wire.end_headers = Mock()
        wire.wfile = SimpleNamespace(write=Mock(), flush=Mock())
        gateway.SpeechHandler.reply(wire, b"ANSWER test", "text/plain", "message")
        self.assertNotIn(gateway.CONVERSATION_HEADER,
                         [entry[0][0] for entry in wire.send_header.call_args_list])
        token = "b" * 32
        gateway.SpeechHandler.reply(wire, self.wav, "audio/wav", "wish", b"ANSWER test", token)
        wire.send_header.assert_any_call(gateway.CONVERSATION_HEADER, token)
        self.assertEqual(wire.wfile.flush.call_count, 2)

    def monitor_wire(self):
        wire = self.handler
        wire.client_address = ("127.0.0.1", 1)
        wire.send_response = Mock()
        wire.send_header = Mock()
        wire.end_headers = Mock()
        wire.wfile = SimpleNamespace(write=Mock(), flush=Mock())
        del wire.reply
        monitor = gateway.VoiceMonitor(("127.0.0.1", 8443), "petbox", "vosk", (1234, "/health"))
        wire.server.monitor = monitor
        return wire, monitor

    def test_monitor_audio_serves_received_wav_only_when_enabled(self):
        wire, monitor = self.monitor_wire()
        with patch.object(gateway, "recognize", return_value="запусти таймер"):
            wire.do_POST()
            self.assertIsNone(monitor.recording(1))
            monitor.record_audio = True
            wire.do_POST()
        self.assertEqual(monitor.recording(2), self.wav)
        self.assertTrue(monitor.snapshot()["events"][-1]["recording"])
        server = gateway.start_monitor(0, monitor)
        try:
            client = gateway.http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=2)
            client.request("GET", "/audio/2")
            response = client.getresponse()
            self.assertEqual((response.status, response.getheader("Content-Type"), response.read()),
                             (200, "audio/wav", self.wav))
            for header, expected, bounds in (("bytes=46-71", self.wav[46:72], (46, 71)),
                                             ("bytes=-16", self.wav[-16:], (len(self.wav) - 16, len(self.wav) - 1)),
                                             ("bytes=46-", self.wav[46:], (46, len(self.wav) - 1))):
                client.request("GET", "/audio/2", headers={"Range": header})
                part = client.getresponse()
                self.assertEqual((part.status, part.read()), (206, expected))
                self.assertEqual(part.getheader("Content-Range"), f"bytes {bounds[0]}-{bounds[1]}/{len(self.wav)}")
            client.request("GET", "/audio/2", headers={"Range": f"bytes={len(self.wav)}-"})
            error = client.getresponse()
            self.assertEqual((error.status, error.read()), (416, b""))
            self.assertEqual(error.getheader("Content-Range"), f"bytes */{len(self.wav)}")
            client.close()
        finally:
            server.shutdown()
            server.server_close()

    def test_forecast_coordinates_get_city_when_requested(self):
        headers = Message()
        headers[gateway.LOCAL_PLACE_HEADER] = "59.96%2C%2030.16"
        with patch.object(gateway, "reverse_weather_place", return_value="Санкт-Петербург, Россия") as lookup:
            facts = gateway.local_facts(headers, True)
            self.assertEqual(facts["сохранённое место для прогноза"], "Санкт-Петербург, Россия")
            self.assertEqual(lookup.call_args.args[:2], ("59.96", "30.16"))
            lookup.return_value = None
            facts = gateway.local_facts(headers, True)
            self.assertNotIn("сохранённое место для прогноза", facts)
            self.assertEqual(facts["координаты прогноза"], "59.96, 30.16")
            self.assertIn("не удалось определить", gateway.local_answer("почему москва", facts))

    def test_weather_from_named_place_bypasses_model_for_reported_phrasing(self):
        self.handler.headers[gateway.LOCAL_PLACE_HEADER] = "59.96%2C%2030.16"
        self.handler.headers[gateway.LOCAL_INFO_HEADER] = "09:05;-37;71"
        with patch.object(gateway, "reverse_weather_place") as lookup:
            _, history, response = self.request("подскажешь погоду", audio=False)
            lookup.assert_not_called()
        self.assertIsNone(history)
        self.assertEqual(response[0].decode(), "ANSWER Сейчас минус 3,7 градуса, снег.")
        self.handler.headers.replace_header(gateway.LOCAL_PLACE_HEADER, quote("Санкт-Петербург"))
        _, _, response = self.request("погода", audio=False)
        self.assertEqual(response[0].decode(), "ANSWER Сейчас минус 3,7 градуса, снег.")

    def test_conversational_questions_use_local_time_date_and_saved_place(self):
        self.handler.headers[gateway.LOCAL_INFO_HEADER] = "13:25;25;2"
        self.handler.headers[gateway.LOCAL_DATE_HEADER] = "2026-12-04"
        self.handler.headers[gateway.LOCAL_PLACE_HEADER] = quote("Санкт-Петербург")
        for phrase, expected in (
                ("сколько сейчас времени", "Сейчас 13:25."),
                ("какой сегодня день недели", "Сегодня пятница, 4 декабря 2026 года."),
                ("ты в каком городе", "Для погоды сохранено место: Санкт-Петербург.")):
            with self.subTest(phrase=phrase):
                _, history, response = self.request(phrase, audio=False)
                self.assertIsNone(history)
                self.assertEqual(response[0].decode(), "ANSWER " + expected)

    def test_device_synchronizes_and_reuses_snapshot_across_local_answers(self):
        h = self.handler.headers
        h[gateway.CONVERSATION_HEADER] = "new"
        h[gateway.VOICE_STATE_HEADER] = "full"
        h[gateway.LOCAL_PLACE_HEADER] = "%D0%A2%D0%BE%D0%BC%D1%81%D0%BA"
        with patch.object(gateway, "recognize", return_value="в каком городе ты находишься"), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
            token = self.handler.state_conversation
            self.assertRegex(token, gateway.CONVERSATION_TOKEN)
            h.replace_header(gateway.CONVERSATION_HEADER, token)
            h.replace_header(gateway.VOICE_STATE_HEADER, "same")
            del h[gateway.LOCAL_PLACE_HEADER]
            self.handler.speech()
            self.assertEqual(self.handler.state_conversation, token)
            caption = self.handler.reply.call_args.args[3].decode()
            self.assertIn("Томск", caption)
            model.assert_not_called()
            self.handler.server.conversations.snapshots.clear()
            with self.assertRaisesRegex(gateway.RequestError, "voice_state_missing") as missing:
                self.handler.speech()
            self.assertEqual(missing.exception.status, 409)

    def test_schedule_followup_uses_refreshed_device_snapshot(self):
        headers = self.handler.headers
        headers[gateway.CONVERSATION_HEADER] = "new"
        headers[gateway.VOICE_STATE_HEADER] = "full"
        headers[gateway.LOCAL_DATE_HEADER] = "2026-12-04"
        headers[gateway.LOCAL_INFO_HEADER] = "21:44;-;-"
        headers[gateway.SCHEDULES_HEADER] = "-,-,-,-,-,-"
        with patch.object(gateway, "recognize", return_value="поставь будильник на девять утра завтра"):
            self.handler.speech()
        token = self.handler.state_conversation
        self.assertRegex(token, gateway.CONVERSATION_TOKEN)
        self.assertEqual(self.handler.reply.call_args.args[0], b"PLAN ALARM TOMORROW 540")
        headers.replace_header(gateway.CONVERSATION_HEADER, token)
        headers.replace_header(gateway.SCHEDULES_HEADER, "0900:0:20261205,-,-,-,-,-")
        with patch.object(gateway, "recognize", return_value="на сколько поставил на завтра будильник"), \
                patch.object(gateway, "synthesize", return_value=(self.wav, 10)), \
                patch.object(gateway, "generate_answer") as model:
            self.handler.speech()
            self.assertEqual(self.handler.reply.call_args.args[3].decode(), "ANSWER Завтра будильник в 09:00.")
            headers.replace_header(gateway.VOICE_STATE_HEADER, "same")
            for name in (gateway.LOCAL_DATE_HEADER, gateway.LOCAL_INFO_HEADER, gateway.SCHEDULES_HEADER):
                del headers[name]
            self.handler.speech()
            self.assertEqual(self.handler.reply.call_args.args[3].decode(), "ANSWER Завтра будильник в 09:00.")
            model.assert_not_called()

    def test_schedule_answers_use_slots_weekdays_and_device_calendar(self):
        headers = Message()
        headers[gateway.LOCAL_DATE_HEADER] = "2026-12-04"
        headers[gateway.LOCAL_INFO_HEADER] = "21:44;-;-"
        headers[gateway.SCHEDULES_HEADER] = "0900:0:20261205,0815:64:0,0715:0:0,-,2200:32:0,-"
        facts = gateway.local_facts(headers)
        for phrase, answer in (
                ("во сколько завтра будильники", "Завтра будильники в 07:15, 08:15, 09:00."),
                ("когда ближайший будильник", "Завтра будильник в 07:15."),
                ("подскажи, во сколько первый будильник", "Будильник поставлен завтра в 09:00."),
                ("на сколько напоминание сегодня", "Сегодня напоминание в 22:00."),
                ("напоминания на завтра", "Завтра напоминаний по расписанию нет."),
                ("включено ли первое напоминание", "Напоминание 1 выключено.")):
            with self.subTest(phrase=phrase):
                self.assertEqual(gateway.local_answer(phrase, facts), answer)
        self.assertIsNone(gateway.local_answer("поставь будильник завтра в девять", facts))

    def test_schedule_snapshot_distinguishes_empty_missing_and_invalid(self):
        headers = Message()
        self.assertEqual(gateway.local_answer("какие будильники включены", gateway.local_facts(headers)),
                         "Состояние будильников сейчас недоступно.")
        headers[gateway.SCHEDULES_HEADER] = "-,-,-,-,-,-"
        self.assertEqual(gateway.local_answer("какие будильники включены", gateway.local_facts(headers)),
                         "Включённых будильников нет.")
        for value in ("-,-,-", "-,-,-,-,-,-,-", "2600:0:0,-,-,-,-,-", "0800:128:0,-,-,-,-,-",
                      "0800:1:20261205,-,-,-,-,-", "0800:0:20260230,-,-,-,-,-"):
            headers.replace_header(gateway.SCHEDULES_HEADER, value)
            with self.subTest(value=value):
                self.assertNotIn("будильники", gateway.local_facts(headers))
        headers.replace_header(gateway.SCHEDULES_HEADER, "-,-,-,-,-,-")
        headers[gateway.SCHEDULES_HEADER] = "-,-,-,-,-,-"
        self.assertNotIn("будильники", gateway.local_facts(headers))

    def test_monitor_separates_body_phases_and_sizes(self):
        wire, monitor = self.monitor_wire()
        now = [0]

        def delayed(milliseconds, result=None):
            def finish(*_args, **_kwargs):
                now[0] += milliseconds
                return result
            return finish

        wire.body.side_effect = delayed(6030, self.wav)
        wire.send_response.side_effect = delayed(10)
        wire.wfile.write.side_effect = delayed(20)
        wire.wfile.flush.side_effect = delayed(30)
        audio = self.wav + b"\0" * 17
        with patch.object(gateway.time, "monotonic", side_effect=lambda: now[0] / 1000), \
                patch.object(gateway, "recognize", side_effect=delayed(188, "как дела")), \
                patch.object(gateway, "generate_answer", side_effect=delayed(609, "Хорошо.")), \
                patch.object(gateway, "synthesize", side_effect=delayed(281, (audio, 10))), \
                patch.object(gateway, "wav_duration", side_effect=delayed(41, 10)):
            wire.do_POST()
        event = monitor.events[0]
        self.assertEqual(event["timings"], {
            "upload_ms": 6030, "recognition_ms": 188, "location_ms": 0, "model_ms": 609, "synthesis_ms": 281,
            "download_ms": 60, "other_ms": 41, "total_ms": 7209,
        })
        self.assertEqual(event["request_bytes"], len(self.wav))
        self.assertEqual(event["response_bytes"], len(audio))
        self.assertNotIn("interrupted", event)
        wire.wfile.flush.assert_called_once_with()

    def test_monitor_reports_interrupted_download(self):
        wire, monitor = self.monitor_wire()
        wire.wfile.flush.side_effect = BrokenPipeError()
        with patch.object(gateway, "recognize", return_value="включи музыку"):
            wire.do_POST()
        event = monitor.events[0]
        self.assertTrue(event["interrupted"])
        self.assertEqual(event["interrupted_phase"], "download")
        self.assertEqual(event["request_bytes"], len(self.wav))
        self.assertEqual(event["response_expected_bytes"], len("включи музыку".encode()))
        self.assertNotIn("response_bytes", event)
        self.assertIn("download_ms", event["timings"])
        self.assertEqual(monitor.errors, 1)

    def test_monitor_retains_sent_bytes_on_mid_response_disconnect(self):
        wire, monitor = self.monitor_wire()
        audio = gateway.pcm_wav(b"\x18\x00" * 12000)
        chunk_size = gateway.REPLY_SEND_CHUNK_BYTES
        seen = []

        def write(part):
            seen.append(len(part))
            if len(seen) == 2:
                status = monitor.snapshot()["status"]
                self.assertEqual(status["active_phase"], "download")
                self.assertEqual(status["active_bytes"], chunk_size)
                self.assertEqual(status["active_total_bytes"], len(audio))
                raise BrokenPipeError()

        wire.wfile.write.side_effect = write
        with patch.object(gateway, "recognize", return_value="как дела"), \
                patch.object(gateway, "generate_answer", return_value="Хорошо."), \
                patch.object(gateway, "synthesize", return_value=(audio, 1500)):
            wire.do_POST()
        event = monitor.events[0]
        self.assertEqual(event["interrupted_phase"], "download")
        self.assertEqual(event["response_bytes"], chunk_size)
        self.assertEqual(event["response_expected_bytes"], len(audio))
        self.assertIsNone(monitor.snapshot()["status"]["active_total_bytes"])

    def test_monitor_reports_interrupted_upload(self):
        wire, monitor = self.monitor_wire()
        wire.body.side_effect = gateway.RequestError(400, "incomplete_body")
        wire.do_POST()
        event = monitor.events[0]
        self.assertTrue(event["interrupted"])
        self.assertEqual(event["interrupted_phase"], "upload")
        self.assertEqual(event["response_status"], 400)
        self.assertNotIn("request_bytes", event)
        self.assertIn("upload_ms", event["timings"])
        self.assertIn("download_ms", event["timings"])

    def test_idle_service_discards_expired_context(self):
        clock = Mock()
        with patch.object(gateway.time, "monotonic", clock):
            clock.return_value = 10
            token, _, _ = self.request("старый вопрос", "new")
            clock.return_value = 11
            recent, _, _ = self.request("другой вопрос", "new")
            clock.return_value = 130
            gateway.VoiceServer.service_actions(self.handler.server)
        self.assertNotIn(token, self.handler.server.conversations.active)
        self.assertIn(recent, self.handler.server.conversations.active)

    def test_model_reply_with_connection_close(self):
        requests = []
        complete_answer = ("Меркурий ближе всех планет к Солнцу, и один его год длится всего восемьдесят восемь дней. "
                           "Из-за медленного вращения солнечные сутки там длятся вдвое дольше года.")
        self.assertGreater(len(complete_answer.encode("utf-8")), 200)

        class ModelHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                requests.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
                body = json.dumps({"choices": [{"message": {"content": complete_answer}}]}).encode()
                self.send_response(200)
                self.send_header("Connection", "close")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_):
                pass

        with HTTPServer(("127.0.0.1", 0), ModelHandler) as model:
            model.timeout = 5
            worker = threading.Thread(target=model.handle_request)
            worker.start()
            try:
                endpoint = (model.server_port, "/v1/chat/completions")
                text = "п" * 550
                history = (("предыдущий вопрос", "предыдущий ответ"),)
                facts = {"сохранённое место для прогноза": "Санкт-Петербург, RU", "местное время устройства": "09:05"}
                trace = {}
                self.assertEqual(gateway.generate_answer(endpoint, "petbox", text, history, trace, facts), complete_answer)
                system = requests[0]["messages"][0]["content"]
                self.assertNotIn("Open-Meteo", system)
                self.assertIn("«как дела» ответь по смыслу беседы", system)
                self.assertIn("Санкт-Петербург, RU", system)
                self.assertIn("09:05", system)
                self.assertEqual(trace["prompt"], requests[0]["messages"])
                self.assertEqual(requests[0]["messages"][1:], [
                    {"role": "user", "content": "предыдущий вопрос"},
                    {"role": "assistant", "content": "предыдущий ответ"},
                    {"role": "user", "content": text},
                ])
            finally:
                worker.join(timeout=6)


if __name__ == "__main__":
    unittest.main()
