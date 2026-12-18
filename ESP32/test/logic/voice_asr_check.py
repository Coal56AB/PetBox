from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, Mock, patch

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
        model._np = Mock()
        model._np.max.return_value = 1.0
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
                self.assertEqual(model.recognize_candidate(b"\x00\x00"), (text, expected, False))

    def test_candidate_tries_gain_for_missed_or_uncertain_speech(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._audio = Mock(return_value=MagicMock())
        model._np = Mock()
        model._np.max.return_value = .1
        model._model = Mock()
        recognize = model._model.with_timestamps.return_value.recognize
        recognized = Mock(text="включи музыку", logprobs=[-.1])
        blank = Mock(text="", logprobs=[])
        weak = Mock(text="включи музыку", logprobs=[-.5])
        for first, second, expected in (
            (blank, recognized, ("включи музыку", False, True)),
            (blank, blank, ("", True, False)),
            (weak, recognized, ("включи музыку", True, False)),
            (recognized, blank, ("включи музыку", True, False)),
        ):
            with self.subTest(first=first.text, second=second.text):
                recognize.side_effect = [first, second]
                self.assertEqual(model.recognize_candidate(b"\x01\x00"), expected)

    def test_long_candidate_preserves_short_boundary_and_requires_two_stable_decodes(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._audio = Mock(return_value=MagicMock())
        model._np = Mock()
        model._np.max.return_value = .1
        model._model = Mock()
        recognize = model._model.with_timestamps.return_value.recognize
        text = "подробно расскажи почему зимой дни становятся короче"
        strong = Mock(text=text, logprobs=[-.5] + [-.01] * 19)
        weak = Mock(text=text, logprobs=[-.85] + [-.01] * 19)
        different = Mock(text=text.replace("зимой", "летом"), logprobs=strong.logprobs)
        two_words = Mock(text="включи музыку", logprobs=[-.01] * 10)
        short = b"\x01\x00" * asr.FAST_SPEECH_SAMPLES
        long = short + b"\x01\x00"
        recognize.side_effect = [strong]
        self.assertEqual(model.recognize_candidate(short), (text, True, False))
        self.assertEqual(recognize.call_count, 1)
        for first, second, expected, calls in (
            (strong, strong, (text, True, False), 2),
            (strong, different, (text, False, True), 2),
            (strong, weak, (text, False, True), 2),
            (weak, strong, (text, False, True), 1),
            (two_words, two_words, ("включи музыку", False, True), 1),
        ):
            recognize.reset_mock()
            recognize.side_effect = [first, second]
            self.assertEqual(model.recognize_candidate(long), expected)
            self.assertEqual(recognize.call_count, calls)
        recognize.reset_mock()
        recognize.side_effect = [strong, strong]
        self.assertEqual(model.recognize_candidate(b"\x01\x00" * asr.LONG_CANDIDATE_SAMPLES), (text, True, False))
        self.assertEqual(model.recognize_candidate(b"\x01\x00" * (asr.LONG_CANDIDATE_SAMPLES + 1)), (None, False, False))
        self.assertEqual(recognize.call_count, 2)
        recognize.reset_mock()
        recognize.side_effect = [strong, strong]
        remember = Mock()
        self.assertEqual(model.recognize_candidate(long,prepared=True,remember=remember), (text,False,True))
        self.assertEqual(recognize.call_count,1)
        remember.assert_called_once()
        self.assertEqual(remember.call_args.args[0](), (text, True, False))
        self.assertEqual(recognize.call_count, 2)
        recognize.reset_mock()
        recognize.side_effect = [strong, strong]
        model.recognize_candidate(long, prepared=True, remember=remember)
        verify = remember.call_args.args[0]
        model._np.pad.return_value = MagicMock()
        self.assertEqual(verify(long + b"\x00\x01"), (text, False, True))
        self.assertEqual(recognize.call_count, 1)
        self.assertEqual(verify(long + bytes(3200)), (text, True, False))
        model._audio.assert_called_with(long + bytes(3200))
        self.assertEqual(recognize.call_count, 2)
        for full, original, expected, calls in (
            (strong, different, (text, True, False), 1),
            (weak, strong, (text, True, False), 2),
            (weak, weak, (text, False, True), 2),
            (weak, different, (text, False, True), 2),
            (different, different, (different.text, True, False), 2),
            (different, strong, (text, False, True), 2),
        ):
            recognize.reset_mock()
            recognize.side_effect = [full, original]
            self.assertEqual(verify(long + b"\x00\x01", resumed=True), expected)
            self.assertEqual(recognize.call_count, calls)

    def test_long_aligned_token_evidence_requires_two_exact_passes(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._audio = Mock(return_value=MagicMock())
        model._np = Mock()
        model._np.max.return_value = .1
        model._model = Mock()
        recognize = model._model.with_timestamps.return_value.recognize
        text = "подробно расскажи почему зимой дни становятся короче"
        tokens = list(text)
        first = Mock(text=text,tokens=tokens,logprobs=[-.9]+[-.01]*(len(tokens)-1))
        complement = Mock(text=text,tokens=tokens,logprobs=[-.2,-.9]+[-.01]*(len(tokens)-2))
        same_weak = Mock(text=text,tokens=tokens,logprobs=[-.9]+[-.02]*(len(tokens)-1))
        incompatible = Mock(text=text,tokens=tokens[::-1],logprobs=complement.logprobs)
        weak_average = Mock(text=text,tokens=tokens,logprobs=[-.1]*len(tokens))
        pcm = b"\x01\x00" * (asr.FAST_SPEECH_SAMPLES+1)
        for alternate, expected in ((complement,True),(same_weak,False),(incompatible,False),(weak_average,False)):
            recognize.reset_mock()
            recognize.side_effect = [first,alternate]
            self.assertEqual(model.recognize_candidate(pcm),(text,expected,not expected))
            self.assertEqual(recognize.call_count,2)
        recognize.reset_mock()
        recognize.side_effect = [first,complement]
        remember = Mock()
        self.assertEqual(model.recognize_candidate(pcm,prepared=True,remember=remember),(text,False,True))
        self.assertEqual(remember.call_args.args[0](pcm+bytes(3200)),(text,True,False))
        self.assertEqual(recognize.call_count,2)

    def test_long_candidate_noisy_or_gain_recovered_text_is_not_accepted_without_cloud(self):
        model = asr.GigaAm.__new__(asr.GigaAm)
        model._audio = Mock(return_value=MagicMock())
        model._np = Mock()
        model._np.max.return_value = .1
        model._model = Mock()
        recognize = model._model.with_timestamps.return_value.recognize
        long = b"\x01\x00" * (asr.FAST_SPEECH_SAMPLES + 1)
        empty = Mock(text="", logprobs=[])
        recovered = Mock(text="включи музыку", logprobs=[-.1])
        for first, second, expected in ((empty, empty, ("", False, True)),
                                       (empty, recovered, ("включи музыку", False, True))):
            recognize.side_effect = [first, second]
            self.assertEqual(model.recognize_candidate(long), expected)
        model._audio.return_value = None
        self.assertEqual(model.recognize_candidate(long), ("", True, False))
        model._audio.return_value = MagicMock()
        model._np.max.return_value = 0
        recognize.side_effect = [empty]
        self.assertEqual(model.recognize_candidate(long), ("", False, True))

    def test_prepared_candidate_reuses_only_confident_unchanged_prefix_beyond_limit(self):
        pcm = b"\x01\x00" * (asr.FAST_SPEECH_SAMPLES - asr.STREAM_PREPARE_PAUSE_BYTES // 2)
        pause = bytes(asr.STREAM_PREPARE_PAUSE_BYTES)
        tail = bytes(4 * asr.RATE * 2)
        for result, expected in ((('уверенный ответ',True,False), ('уверенный ответ',True,False)),
                                 (('слабый ответ',False,True), None),
                                 (('',True,False), None)):
            recognize = Mock(return_value=result)
            prepared = asr.PreparedSpeech(recognize)
            audio = bytearray()
            for block in (pcm, pause, tail):
                audio.extend(block)
                prepared.feed(block,audio)
            recognize.assert_called_once_with(pcm + pause)
            self.assertEqual(prepared.finish(),expected)
            continuation = b"\x01\x00" * asr.RATE
            audio.extend(continuation)
            prepared.feed(continuation,audio)
            self.assertIsNone(prepared.finish())

    def test_prepared_long_retry_after_internal_pause_is_bounded_and_chunk_independent(self):
        start = b"\x01\x00" * asr.RATE
        pause = bytes(asr.STREAM_PREPARE_PAUSE_BYTES)
        continuation = b"\x01\x00" * (asr.FAST_SPEECH_SAMPLES - asr.RATE + asr.RATE // 3)
        tail = bytes(3 * asr.RATE * 2)
        result = ("подробный ответ",True,False)
        recognize = Mock(return_value=result)
        prepared = asr.PreparedSpeech(recognize,asr.LONG_CANDIDATE_SAMPLES)
        audio = bytearray()
        for block in (start,pause,continuation,tail):
            audio.extend(block)
            prepared.feed(block,audio)
        self.assertEqual(recognize.call_count,2)
        self.assertEqual(recognize.call_args.args[0],start + pause + continuation + pause)
        self.assertEqual(prepared.finish(),result)
        later = b"\x02\x00" * asr.RATE
        audio.extend(later)
        prepared.feed(later,audio)
        audio.extend(tail)
        prepared.feed(tail,audio)
        self.assertIsNone(prepared.finish())
        self.assertEqual(recognize.call_count,2)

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
