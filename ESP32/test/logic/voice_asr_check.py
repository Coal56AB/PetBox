from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

try:
    import numpy as np
except ImportError:
    np = None


sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server" / "VoiceGateway"))
import voice_asr as asr


class GigaAmTest(unittest.TestCase):
    def test_local_files_are_checked_before_optional_runtime_is_imported(self):
        with tempfile.TemporaryDirectory() as folder, patch.dict(sys.modules, onnx_asr=None):
            with self.assertRaisesRegex(ValueError, "config.json"):
                asr.GigaAm(folder)

    def test_resolves_local_export_and_sets_cpu_thread_count(self):
        runtime = Mock()
        adapter = Mock()
        with tempfile.TemporaryDirectory() as folder, \
                patch.dict(sys.modules, numpy=Mock(), onnx_asr=adapter, onnxruntime=runtime):
            path = Path(folder).resolve()
            for name in ("config.json", "v3_ctc.int8.onnx", "v3_vocab.txt"):
                (path / name).touch()
            engine = asr.GigaAm(path, threads=3)
            options = runtime.SessionOptions.return_value
            self.assertEqual(options.intra_op_num_threads, 3)
            self.assertEqual(options.inter_op_num_threads, 1)
            adapter.load_model.assert_called_once_with("gigaam-v3-ctc", path=path, quantization="int8",
                                                       providers=["CPUExecutionProvider"], sess_options=options)
            self.assertIs(engine._model, adapter.load_model.return_value)

    def test_short_pcm_is_normalized_and_odd_pcm_fails(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._recognize_chunk = Mock(return_value="  ПривЕТ, Ёлка! ")
        self.assertEqual(model.recognize_pcm(b"\x00\x00"), "привет ёлка")
        self.assertEqual(model.recognize_pcm(b""), "")
        with self.assertRaisesRegex(ValueError, "PCM16"):
            model.recognize_pcm(b"x")
        model._recognize_chunk.assert_called_once_with(b"\x00\x00")

    @unittest.skipIf(np is None, "NumPy unavailable")
    def test_quiet_gain_leaves_normal_speech_and_loud_peaks_intact(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._np = np
        model._model = Mock()
        cases = ((50, None, 400), (500, None, 500), (50, -32768, 50))
        for level, spike, expected in cases:
            samples = np.full(asr.GAIN_WINDOW_SAMPLES * 5, level, dtype="<i2")
            if spike is not None:
                samples[0] = spike
            model._recognize_chunk(samples.tobytes())
            output = model._model.recognize.call_args.args[0]
            self.assertAlmostEqual(float(output[-1]), expected / 32768)
            self.assertLessEqual(float(np.abs(output).max()), 1)

    @unittest.skipIf(np is None, "NumPy unavailable")
    def test_followup_drops_only_short_low_confidence_single_letters(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._np = np
        model._model = Mock()
        model._model.recognize.return_value = "а"
        detailed = model._model.with_timestamps.return_value.recognize
        pcm = b"\xe8\x03" * (asr.RATE // 2)
        for text, scores, expected in (("а", [-0.94], ""), ("А", [-0.01], "а"),
                                       ("да", [-0.94, -0.02], "да"), ("я", None, "я")):
            detailed.return_value = Mock(text=text, logprobs=scores)
            with self.subTest(text=text, scores=scores):
                self.assertEqual(model.recognize_pcm(pcm, followup=True), expected)
        self.assertEqual(model.recognize_pcm(pcm), "а")
        self.assertEqual(model.recognize_pcm(pcm * 7, followup=True), "а")
        self.assertEqual(detailed.call_count, 4)

    def test_quiet_cut_covers_original_audio_and_keeps_final_word(self):
        speech = b"\xe8\x03"
        beginning = speech * (asr.CHUNK_SAMPLES - asr.RATE)
        silence = b"\0\0" * asr.CUT_WINDOW_SAMPLES
        tail = speech * (asr.RATE * 2)
        pcm = beginning + silence + tail
        recognize = Mock(side_effect=["Начало", "Конец"])
        stream = asr.GigaAmStream(recognize)
        results = [stream.feed(pcm[i:i + 8192]) for i in range(0, len(pcm), 8192)]
        self.assertEqual(list(filter(None, results)), ["начало"])
        self.assertEqual(stream.finish(), "конец")
        first, second = [call.args[0] for call in recognize.call_args_list]
        self.assertEqual(len(first), len(beginning) + len(silence) // 2)
        self.assertEqual(first + second, pcm)
        self.assertEqual(stream.finish(), "")
        with self.assertRaisesRegex(ValueError, "завершён"):
            stream.feed(b"\x00\x00")

    def test_candidate_accepts_one_weak_token_only_in_a_clear_sentence(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._audio = Mock(return_value=object())
        model._model = Mock()
        recognize = model._model.with_timestamps.return_value.recognize
        sentence = "расскажи почему зимой дни короче"
        for text, scores, expected in (
            (sentence, [-.5] + [-.01] * 10, True),
            (sentence, [-.5] * 3 + [-.01] * 8, False),
            ("продолжение следует", [-.5] + [-.01] * 10, False),
        ):
            with self.subTest(text=text, scores=scores):
                recognize.return_value = Mock(text=text, logprobs=scores)
                self.assertEqual(model.recognize_candidate(b"\x00\x00"), (text, expected))

    def test_loud_cut_keeps_overlap_and_does_not_repeat_boundary_word(self):
        pcm = b"\xe8\x03" * (asr.CHUNK_SAMPLES * 2 + 23)
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._recognize_chunk = Mock(side_effect=["один два", "ДВА, три", "три ЧЕТЫРЕ"])
        self.assertEqual(model.recognize_pcm(pcm), "один два три четыре")
        first, second, last = [call.args[0] for call in model._recognize_chunk.call_args_list]
        overlap = asr.OVERLAP_SAMPLES * asr.FRAME_BYTES
        self.assertEqual(first + second[overlap:] + last[overlap:], pcm)
        self.assertTrue(all(len(chunk) <= asr.CHUNK_SAMPLES * asr.FRAME_BYTES
                            for chunk in (first, second, last)))


if __name__ == "__main__":
    unittest.main()
