import sys
import json
import tempfile
import unittest
import wave
from array import array
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import wake_listener


def frame(value):
    return array("h", [value] * wake_listener.BLOCK_SIZE).tobytes()


class WakeListenerTests(unittest.TestCase):
    def test_wake_recognizer_uses_a_constrained_chinese_grammar(self):
        class FakeVosk:
            def KaldiRecognizer(self, model, sample_rate, grammar):
                return model, sample_rate, json.loads(grammar)

        model = object()
        recognizer = wake_listener.create_wake_recognizer(FakeVosk(), model)
        self.assertEqual(recognizer, (model, 16000, ["嘿 机器人"]))

    def test_wake_phrase_accepts_traditional_and_simplified_transcripts(self):
        self.assertTrue(wake_listener.contains_wake_phrase("嘿，機器人！"))
        self.assertTrue(wake_listener.contains_wake_phrase("嘿 机器人"))
        self.assertFalse(wake_listener.contains_wake_phrase("機器人你好"))

    def test_capture_wait_timeout_does_not_create_audio(self):
        capture = wake_listener.CommandCapture(started_at=0, start_timeout=2)
        self.assertFalse(capture.feed(frame(0), 1))
        self.assertTrue(capture.feed(frame(0), 2))
        self.assertTrue(capture.timed_out)
        self.assertEqual(capture.frames, [])

    def test_capture_ends_after_silence_following_speech(self):
        capture = wake_listener.CommandCapture(
            started_at=0,
            threshold=100,
            silence_duration=1,
            max_duration=5,
        )
        self.assertFalse(capture.feed(frame(500), 0.1))
        self.assertFalse(capture.feed(frame(0), 0.5))
        self.assertTrue(capture.feed(frame(0), 1.2))
        self.assertEqual(len(capture.frames), 3)
        self.assertFalse(capture.timed_out)

    def test_write_wav_outputs_mono_16khz_pcm(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "command.wav"
            wake_listener.write_wav(path, [frame(123), frame(-123)])
            with wave.open(str(path), "rb") as wav_file:
                self.assertEqual(wav_file.getnchannels(), 1)
                self.assertEqual(wav_file.getsampwidth(), 2)
                self.assertEqual(wav_file.getframerate(), 16000)
                self.assertEqual(wav_file.getnframes(), 2 * wake_listener.BLOCK_SIZE)

    def test_missing_model_has_actionable_error(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = Path(directory) / "missing-model"
            with self.assertRaisesRegex(FileNotFoundError, "README"):
                wake_listener.validate_model_directory(missing)


if __name__ == "__main__":
    unittest.main()
