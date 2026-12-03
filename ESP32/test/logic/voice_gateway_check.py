import io
from email.message import Message
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch
import wave


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import voice_gateway as gateway


class VoiceGatewayTest(unittest.TestCase):
    def setUp(self):
        body = io.BytesIO()
        with wave.open(body, "wb") as wav:
            wav.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
            wav.writeframes(b"\x01\x00" * 160)
        self.wav = body.getvalue()
        self.handler = SimpleNamespace(
            path="/speech",
            headers=Message(),
            body=Mock(return_value=self.wav),
            reply=Mock(),
            server=SimpleNamespace(vosk_model=object(), recognizer_factory=object(),
                                   llama_endpoint=(1234, "/v1/chat/completions"), llama_model="petbox",
                                   tts_command=["synthesizer"]),
        )

    def test_exact_recognized_command_skips_model(self):
        with patch.object(gateway, "recognize", return_value="запусти таймер"), \
                patch.object(gateway, "generate_answer") as generate:
            gateway.SpeechHandler.speech(self.handler)
        self.handler.reply.assert_called_once_with("запусти таймер".encode(), "text/plain; charset=utf-8", "message")
        generate.assert_not_called()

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


if __name__ == "__main__":
    unittest.main()
