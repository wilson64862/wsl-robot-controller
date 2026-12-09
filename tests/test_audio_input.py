import math
import os
import signal
import queue
import sys
import tempfile
import unittest
from array import array
from pathlib import Path
from types import SimpleNamespace

import numpy as np
from scipy.signal import resample_poly

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import audio_input
import record


class FakePortAudioError(Exception):
    pass


class FakeStream:
    def __init__(self, *, device, samplerate, blocksize, channels, dtype, callback):
        self.device = device
        self.samplerate = samplerate
        self.blocksize = blocksize
        self.channels = channels
        self.dtype = dtype
        self.callback = callback
        self.started = False
        self.stopped = False
        self.closed = False

    def start(self):
        self.started = True
        samples = array("h")
        if self.channels == 1:
            samples.extend([2000] * self.blocksize)
        else:
            for _ in range(self.blocksize):
                samples.extend((1000, 3000))
        self.callback(samples.tobytes(), self.blocksize, None, None)

    def stop(self):
        self.stopped = True

    def close(self):
        self.closed = True


class FakeSoundDevice:
    def __init__(self, devices, open_rule=None):
        self.devices = devices
        self.default = SimpleNamespace(device=(-1, -1))
        self.open_rule = open_rule or (lambda **kwargs: True)
        self.attempts = []
        self.streams = []

    def query_devices(self):
        return self.devices

    def RawInputStream(self, **kwargs):
        self.attempts.append(kwargs)
        if not self.open_rule(**kwargs):
            raise FakePortAudioError("Invalid number of channels [PaErrorCode -9998]")
        stream = FakeStream(**kwargs)
        self.streams.append(stream)
        return stream


def input_tone(rate, frequency, duration=0.1, amplitude=10000):
    count = int(round(rate * duration))
    samples = array(
        "h",
        (
            int(amplitude * math.sin(2 * math.pi * frequency * i / rate))
            for i in range(count)
        ),
    )
    return samples.tobytes()


def fake_devices():
    return [
        {"name": "HDMI Output", "max_input_channels": 0},
        {"name": "AB13X USB Audio: Audio (hw:3,0)", "max_input_channels": 1},
    ]


class AudioInputTests(unittest.TestCase):
    def test_explicit_name_selection_re_resolves_changed_portaudio_index(self):
        devices = fake_devices()
        sounddevice = FakeSoundDevice(devices)
        settings = {"ROBOT_INPUT_DEVICE": "AB13X USB Audio"}
        self.assertEqual(audio_input.resolve_input_device(sounddevice, settings["ROBOT_INPUT_DEVICE"])[0], 1)

        sounddevice.devices = [
            {"name": "New Virtual Input", "max_input_channels": 1},
            *devices,
        ]
        self.assertEqual(audio_input.resolve_input_device(sounddevice, settings["ROBOT_INPUT_DEVICE"])[0], 2)

    def test_single_reported_input_is_selected_when_no_default_exists(self):
        sounddevice = FakeSoundDevice(fake_devices())
        self.assertEqual(audio_input.resolve_input_device(sounddevice)[0], 1)

    def test_default_input_from_array_like_device_setting_is_selected(self):
        sounddevice = FakeSoundDevice(fake_devices())
        sounddevice.default.device = array("i", [1, 4])
        self.assertEqual(audio_input.resolve_input_device(sounddevice)[0], 1)

    def test_invalid_mono_open_falls_back_to_stereo_and_downmixes(self):
        def open_rule(**kwargs):
            return kwargs["channels"] == 2

        sounddevice = FakeSoundDevice(fake_devices(), open_rule)
        settings = {
            "ROBOT_INPUT_DEVICE": "AB13X USB Audio",
            "ROBOT_INPUT_SAMPLE_RATE": "48000",
            "ROBOT_INPUT_CHANNELS": "1",
        }
        with audio_input.open_audio_input(sounddevice, settings) as microphone:
            self.assertEqual(microphone.device_index, 1)
            self.assertEqual(microphone.sample_rate, 48000)
            self.assertEqual(microphone.channels, 2)
            pcm, overflowed = microphone.read_mono()
            self.assertFalse(overflowed)
            self.assertEqual(np.frombuffer(pcm, dtype="<i2").tolist(), [2000] * 4800)
        self.assertEqual(
            [(attempt["samplerate"], attempt["channels"]) for attempt in sounddevice.attempts[:2]],
            [(48000, 1), (48000, 2)],
        )
        self.assertTrue(sounddevice.streams[0].stopped)
        self.assertTrue(sounddevice.streams[0].closed)

    def test_sample_rate_fallback_is_reported_for_resampling(self):
        def open_rule(**kwargs):
            return kwargs["samplerate"] == 44100 and kwargs["channels"] == 1

        sounddevice = FakeSoundDevice(fake_devices(), open_rule)
        settings = {"ROBOT_INPUT_DEVICE": "AB13X USB Audio"}
        with audio_input.open_audio_input(sounddevice, settings) as microphone:
            self.assertEqual(microphone.sample_rate, 44100)
            resampler = audio_input.StreamingResampler(microphone.sample_rate)
            pcm, _ = microphone.read_mono()
            converted = resampler.convert(pcm)
            self.assertGreater(len(converted), 0)
        self.assertTrue(
            any(attempt["samplerate"] == 44100 for attempt in sounddevice.attempts)
        )

    def test_busy_portaudio_error_is_distinguished_with_owner_guidance(self):
        def busy_rule(**kwargs):
            raise FakePortAudioError("Device or resource busy")

        sounddevice = FakeSoundDevice(fake_devices(), busy_rule)
        with self.assertRaisesRegex(audio_input.PortAudioBusyError, "fuser"):
            with audio_input.open_audio_input(
                sounddevice, {"ROBOT_INPUT_DEVICE": "AB13X USB Audio"}
            ):
                self.fail("busy microphone must not yield an input stream")
        self.assertEqual(len(sounddevice.attempts), 1)

    def test_missing_device_error_suggests_explicit_device_setting(self):
        sounddevice = FakeSoundDevice(fake_devices())
        with self.assertRaisesRegex(RuntimeError, "ROBOT_INPUT_DEVICE"):
            audio_input.resolve_input_device(sounddevice, "not connected")

    def test_missing_callback_data_reports_device_timeout(self):
        source = audio_input.AudioInput(
            stream=None,
            device_index=1,
            device_name="AB13X USB Audio",
            sample_rate=48000,
            channels=1,
            blocksize=4800,
            frames=queue.Queue(),
            callback_timeout=0.01,
        )
        with self.assertRaisesRegex(audio_input.AudioInputTimeout, "disconnected or stalled"):
            source.read_mono()

    def test_threshold_is_configurable_and_controls_voice_detection(self):
        self.assertEqual(audio_input.get_voice_threshold({}), 500)
        threshold = audio_input.get_voice_threshold({"ROBOT_VOICE_THRESHOLD": "1200"})
        self.assertEqual(threshold, 1200)
        self.assertFalse(audio_input.voice_detected(900, threshold))
        self.assertTrue(audio_input.voice_detected(1300, threshold))
        with self.assertRaisesRegex(ValueError, "ROBOT_VOICE_THRESHOLD"):
            audio_input.get_voice_threshold({"ROBOT_VOICE_THRESHOLD": "-1"})

    def test_legacy_record_rms_uses_resampled_pcm(self):
        pcm = array("h", [1000, -1000, 1000, -1000]).tobytes()
        self.assertEqual(record.get_rms(pcm, np), 1000)

    def test_legacy_recorder_installs_interruptible_shutdown_handler(self):
        with self.assertRaises(KeyboardInterrupt):
            record._handle_stop_signal(signal.SIGINT, None)

    def test_stateful_resampling_matches_full_frame_conversion_at_supported_rates(self):
        for rate in (48000, 44100, 32000):
            with self.subTest(rate=rate):
                chunk_size = int(round(rate * audio_input.BLOCK_SECONDS))
                full_pcm = input_tone(rate, 1000, duration=audio_input.BLOCK_SECONDS * 4)
                resampler = audio_input.StreamingResampler(rate)
                pieces = [
                    resampler.convert(
                        full_pcm[index * chunk_size * 2 : (index + 1) * chunk_size * 2]
                    )
                    for index in range(4)
                ]
                actual = np.frombuffer(b"".join(pieces), dtype="<i2")
                source = np.frombuffer(full_pcm, dtype="<i2").astype(np.float64)
                expected = resample_poly(
                    source,
                    resampler._up,
                    resampler._down,
                    window=resampler._filter,
                )
                self.assertGreaterEqual(actual.size, 4 * 1600 - 20)
                np.testing.assert_allclose(
                    actual,
                    np.rint(expected[: actual.size]),
                    atol=2,
                )

    def test_resampler_attenuates_out_of_band_audio(self):
        resampler = audio_input.StreamingResampler(48000)
        pcm = input_tone(48000, 12000, duration=0.4)
        chunk_bytes = 4800 * 2
        output = b"".join(
            resampler.convert(pcm[index : index + chunk_bytes])
            for index in range(0, len(pcm), chunk_bytes)
        )
        samples = np.frombuffer(output, dtype="<i2")
        self.assertLess(float(np.sqrt(np.mean(samples.astype(np.float64) ** 2))), 100)

    def test_resampler_passes_through_native_16khz_pcm(self):
        pcm = array("h", [12, -34, 56]).tobytes()
        self.assertEqual(audio_input.StreamingResampler(16000).convert(pcm), pcm)

    @unittest.skipIf(os.name == "nt", "fcntl file locks are Unix-specific")
    def test_capture_lock_rejects_another_listener(self):
        with tempfile.TemporaryDirectory() as directory:
            lock_path = Path(directory) / "microphone.lock"
            with audio_input.microphone_process_lock(lock_path):
                with self.assertRaises(audio_input.MicrophoneBusyError):
                    with audio_input.microphone_process_lock(lock_path):
                        pass


if __name__ == "__main__":
    unittest.main()
