"""Локальный HTTPS-шлюз распознавания, ответа и озвучки PetBox."""

import base64
from collections import OrderedDict
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import ipaddress
import json
from pathlib import Path
import re
import secrets
import ssl
import sys
import time
from urllib.parse import urlsplit
import wave

from message_server import (
    Handler, RequestError, TlsServer, WAV_RATE, audio_command, automatic_type,
    fail, synthesize, unique_object, wav_duration,
)


CAPTURE_MAX_BYTES = WAV_RATE * 2 * 9 + 1024  # 8 с речи, до 200 мс предыстории и заголовки
CAPTURE_MAX_FRAMES = WAV_RATE * 9
REPLY_MAX_FRAMES = WAV_RATE * 10
ANSWER_MAX_BYTES = 96
MODEL_RESPONSE_MAX_BYTES = 8192
CONVERSATION_HEADER = "X-PetBox-Conversation"
CONVERSATION_TTL_SECONDS = 120
CONVERSATION_LIMIT = 8
CONVERSATION_TURNS = 2
CONVERSATION_INPUT_CHARS = 512
CONVERSATION_TOKEN = re.compile(r"[0-9a-f]{32}")
LOCAL_INFO_HEADER = "X-PetBox-Local-Info"
LOCAL_CLOCK = re.compile(r"(?:[01][0-9]|2[0-3]):[0-5][0-9]")
LOCAL_TEMPERATURE = re.compile(r"-?[0-9]{1,4}")
LOCAL_WEATHER_CODE = re.compile(r"[0-9]{1,2}")
LAN_NETWORKS = tuple(ipaddress.ip_network(block) for block in (
    "127.0.0.0/8", "10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16",
))
# Этот список соответствует локальному парсеру VoiceCommand_Parse.
COMMANDS = {phrase: phrase for phrase in (
    "громче", "тише", "включи музыку", "пауза музыки", "запусти таймер", "пауза таймера",
)}
COMMANDS.update({
    "выключи музыку": "пауза музыки",
    "останови музыку": "пауза музыки",
    "поставь музыку на паузу": "пауза музыки",
    "продолжи музыку": "включи музыку",
})
TIME_QUESTIONS = {"который час", "сколько времени", "скажи время"}
WEATHER_QUESTIONS = {"какая погода", "погода", "скажи погоду"}
WEATHER_CONDITIONS = {
    code: label
    for codes, label in (
        ((0,), "ясно"), ((1, 2), "малооблачно"), ((3,), "пасмурно"),
        ((45, 48), "туман"), ((51, 53, 55), "морось"), ((56, 57), "ледяная морось"),
        ((61, 63, 65), "дождь"), ((66, 67), "ледяной дождь"),
        ((71, 73, 75, 77, 85, 86), "снег"), ((80, 81, 82), "ливень"),
        ((95, 96, 99), "гроза"),
    )
    for code in codes
}


def local_answer(transcript, headers):
    if transcript not in TIME_QUESTIONS and transcript not in WEATHER_QUESTIONS:
        return None
    values = headers.get_all(LOCAL_INFO_HEADER, [])
    parts = values[0].split(";") if len(values) == 1 else ()
    clock, temperature, code = parts if len(parts) == 3 else ("-", "-", "-")
    if transcript in TIME_QUESTIONS:
        return f"Сейчас {clock}." if LOCAL_CLOCK.fullmatch(clock) else "Не знаю текущее время"
    if (not LOCAL_TEMPERATURE.fullmatch(temperature) or not LOCAL_WEATHER_CODE.fullmatch(code)
            or not -1500 <= int(temperature) <= 1500):
        return "Нет свежего прогноза"

    tenths = int(temperature)
    whole, fraction = divmod(abs(tenths), 10)
    sign = "минус " if tenths < 0 else ""
    if fraction:
        degrees = f"{whole},{fraction} градуса"
    elif 11 <= whole % 100 <= 14:
        degrees = f"{whole} градусов"
    else:
        unit = {1: "градус", 2: "градуса", 3: "градуса", 4: "градуса"}.get(whole % 10, "градусов")
        degrees = f"{whole} {unit}"
    condition = WEATHER_CONDITIONS.get(int(code))
    weather = f", {condition}" if condition else ""
    return f"Сейчас {sign}{degrees}{weather}."


def recognize(model, recognizer_factory, wav):
    """Модель Vosk разделяется между запросами, состояние фразы создаётся каждый раз."""
    deadline = time.monotonic() + 3
    with wave.open(io.BytesIO(wav), "rb") as sound:
        if sound.getnframes() > CAPTURE_MAX_FRAMES:
            fail(413, "phrase_too_long")
        recognizer = recognizer_factory(model, WAV_RATE)
        parts = []
        while True:
            pcm = sound.readframes(WAV_RATE // 5)
            if not pcm:
                break
            if recognizer.AcceptWaveform(pcm):
                parts.append(json.loads(recognizer.Result())["text"])
            if time.monotonic() >= deadline:
                fail(504, "stt_timeout")
        parts.append(json.loads(recognizer.FinalResult())["text"])
    if time.monotonic() >= deadline:
        fail(504, "stt_timeout")
    return " ".join(part for part in parts if part)


def model_endpoint(url):
    address = urlsplit(url)
    if (address.scheme != "http" or address.hostname != "127.0.0.1" or address.username is not None
            or address.path != "/v1/chat/completions" or address.query or address.fragment):
        raise ValueError("llama_url должен указывать на HTTP API llama-server на 127.0.0.1")
    return address.port or 80, address.path


class ModelConnection(http.client.HTTPConnection):
    reading_headers = False

    def getresponse(self):
        self.reading_headers = True
        try:
            return super().getresponse()
        finally:
            self.reading_headers = False

    def close(self):
        # getresponse закрывает соединение с Connection: close до чтения тела.
        # У одиночного запроса сокет нужен для установки оставшегося тайм-аута.
        if not self.reading_headers:
            super().close()


class Conversations:
    """История живёт в памяти однопоточного шлюза до истечения срока."""

    def __init__(self):
        self.active = OrderedDict()

    def resume(self, requested):
        if requested is None:
            return None, ()
        entry = self.active.get(requested)
        if entry is not None and time.monotonic() < entry[0]:
            return requested, entry[1]
        token = secrets.token_hex(16)
        while token == requested or token in self.active:
            token = secrets.token_hex(16)
        return token, ()

    def expire(self, now):
        while self.active:
            oldest = next(iter(self.active))
            if self.active[oldest][0] > now:
                break
            self.active.popitem(last=False)

    def remember(self, token, history, text, answer):
        now = time.monotonic()
        self.expire(now)
        # Успешный ответ продлевает срок и переносит диалог в конец очереди.
        self.active.pop(token, None)
        turn = (text[:CONVERSATION_INPUT_CHARS], answer)
        self.active[token] = (now + CONVERSATION_TTL_SECONDS, (*history, turn)[-CONVERSATION_TURNS:])
        if len(self.active) > CONVERSATION_LIMIT:
            self.active.popitem(last=False)


def generate_answer(endpoint, model, text, history=()):
    port, path = endpoint
    messages = [
        {"role": "system", "content": "Ты голосовой питомец. Ответь по-русски одной короткой фразой до 40 символов. Без разметки."},
    ]
    for previous_text, previous_answer in history:
        messages.extend((
            {"role": "user", "content": previous_text},
            {"role": "assistant", "content": previous_answer},
        ))
    messages.append({"role": "user", "content": text})
    prompt = {
        "model": model,
        "messages": messages,
        "max_tokens": 48,
        "stream": False,
        "chat_template_kwargs": {"enable_thinking": False},
    }
    deadline = time.monotonic() + 5
    connection = ModelConnection("127.0.0.1", port, timeout=5)
    try:
        connection.request("POST", path, json.dumps(prompt).encode("utf-8"),
                           {"Content-Type": "application/json"})
        model_socket = connection.sock
        with connection.getresponse() as response:
            if response.status != 200:
                fail(502, "model_rejected_request")
            data = bytearray()
            while len(data) <= MODEL_RESPONSE_MAX_BYTES:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    fail(504, "model_timeout")
                model_socket.settimeout(remaining)
                chunk = response.read1(MODEL_RESPONSE_MAX_BYTES + 1 - len(data))
                if not chunk:
                    break
                data.extend(chunk)
            if len(data) > MODEL_RESPONSE_MAX_BYTES:
                fail(502, "model_response_too_large")
        answer = json.loads(data)["choices"][0]["message"]["content"]
    except TimeoutError:
        fail(504, "model_timeout")
    except (OSError, http.client.HTTPException):
        fail(502, "model_unavailable")
    except (KeyError, IndexError, TypeError, ValueError):
        fail(502, "invalid_model_response")
    finally:
        connection.close()

    if not isinstance(answer, str):
        fail(502, "invalid_model_answer")
    answer = re.sub(r"[^\x20-\x7e\u0400-\u045f]", " ", answer)
    answer = " ".join(answer.split())
    available = ANSWER_MAX_BYTES - len(b"ANSWER ")
    if len(answer.encode("utf-8")) > available:
        prefix = answer.encode("utf-8")[:available].decode("utf-8", errors="ignore")
        if not answer[len(prefix)].isspace() and " " in prefix:
            prefix = prefix.rsplit(" ", 1)[0]
        answer = prefix.rstrip()
    if not answer:
        fail(502, "invalid_model_answer")
    return answer


class SpeechHandler(BaseHTTPRequestHandler):
    body = Handler.body
    json = Handler.json
    log_message = Handler.log_message

    def setup(self):
        super().setup()
        self.request.settimeout(3)

    def reply(self, payload, media, kind, caption=None, conversation=None):
        self.send_response(200)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-PetBox-Voice-Type", kind)
        if caption:
            self.send_header("X-PetBox-Answer", base64.b64encode(caption).decode("ascii"))
        if conversation is not None:
            self.send_header(CONVERSATION_HEADER, conversation)
        self.end_headers()
        self.wfile.write(payload)

    def speech(self):
        if self.path != "/speech":
            fail(404, "not_found")
        voice_types = self.headers.get_all("X-PetBox-Voice-Type", ["auto"])
        if len(voice_types) != 1 or voice_types[0] not in ("auto", "message", "wish"):
            fail(400, "invalid_voice_type")
        kind = voice_types[0]
        requested = self.headers.get_all(CONVERSATION_HEADER, [None])
        if len(requested) != 1 or (requested[0] not in (None, "new") and
                                  not CONVERSATION_TOKEN.fullmatch(requested[0])):
            fail(400, "invalid_conversation")
        wav = self.body(CAPTURE_MAX_BYTES, "audio/wav")
        wav_duration(wav)
        try:
            transcript = recognize(self.server.vosk_model, self.server.recognizer_factory, wav)
        except (OSError, RuntimeError, TypeError, ValueError, KeyError):
            fail(503, "stt_failed")
        if not transcript:
            fail(422, "speech_not_recognized")
        if kind == "auto":
            kind = automatic_type(transcript, recognized=True)

        # Команда приходит только из точного результата распознавания, до обращения к модели.
        command = COMMANDS.get(transcript)
        if command is not None:
            self.reply(command.encode("utf-8"), "text/plain; charset=utf-8", kind)
            return
        token, history = None, ()
        answer = local_answer(transcript, self.headers)
        if answer is None:
            token, history = self.server.conversations.resume(requested[0])
            answer = generate_answer(self.server.llama_endpoint, self.server.llama_model, transcript, history)
        caption = ("ANSWER " + answer).encode("utf-8")
        response_headers = {"conversation": token} if token is not None else {}
        try:
            audio, _ = synthesize(self.server.tts_command, answer)
            with wave.open(io.BytesIO(audio), "rb") as sound:
                if sound.getnframes() > REPLY_MAX_FRAMES:
                    fail(503, "answer_audio_too_long")
        except RequestError:
            self.reply(caption, "text/plain; charset=utf-8", kind, **response_headers)
        else:
            self.reply(audio, "audio/wav", kind, caption, **response_headers)
        if token is not None:
            self.server.conversations.remember(token, history, transcript, answer)

    def do_POST(self):
        try:
            try:
                self.speech()
            except RequestError as error:
                self.json(error.status, error.body if error.body is not None else {"error": str(error)})
        except OSError:
            # Колонка могла закрыть соединение при отмене запроса.
            pass


class VoiceServer(TlsServer):
    request_queue_size = 1
    # TLS и HTTP обслуживаются последовательно, без параллельных заданий распознавания.
    process_request = HTTPServer.process_request

    def __init__(self, address, handler):
        self.conversations = Conversations()
        super().__init__(address, handler)

    def service_actions(self):
        self.conversations.expire(time.monotonic())


def main(path):
    path = Path(path).resolve()
    config = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object)
    listen = config["listen"]
    host = ipaddress.IPv4Address(listen.get("host", "127.0.0.1"))
    if not any(host in network for network in LAN_NETWORKS):
        raise ValueError("listen.host должен быть явным частным адресом или loopback")
    endpoint = model_endpoint(config["llama_url"])
    model = config["llama_model"]
    tts_command = audio_command(config, "tts_command", path.parent)
    if not isinstance(model, str) or not model.strip() or tts_command is None:
        raise ValueError("Нужны llama_model и tts_command")

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(path.parent / listen["cert"], path.parent / listen["key"])

    from vosk import KaldiRecognizer, Model

    vosk_model = Model(str(path.parent / config["vosk_model"]))
    with VoiceServer((str(host), int(listen.get("port", 9443))), SpeechHandler) as server:
        server.tls = context
        server.vosk_model = vosk_model
        server.recognizer_factory = KaldiRecognizer
        server.llama_endpoint = endpoint
        server.llama_model = model
        server.tts_command = tts_command
        print(f"Голосовой шлюз слушает https://{host}:{server.server_port}/speech", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Использование: python voice_gateway.py <конфигурация.json>")
    main(sys.argv[1])
