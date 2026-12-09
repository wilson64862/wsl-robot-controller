"""Shared PortAudio device selection, probing, downmixing and resampling."""

import contextlib
from fractions import Fraction
import math
import os
from pathlib import Path
import queue


OUTPUT_SAMPLE_RATE = 16000
BLOCK_SECONDS = 0.1
DEFAULT_INPUT_SAMPLE_RATE = 48000
SAMPLE_RATE_FALLBACKS = (48000, 44100, 32000, 16000)
CHANNEL_FALLBACKS = (1, 2)


class MicrophoneBusyError(RuntimeError):
    """Another process in this workspace already owns the capture lock."""


class PortAudioBusyError(RuntimeError):
    """PortAudio reported that the selected input is busy or exclusively open."""


class AudioInputTimeout(RuntimeError):
    """PortAudio stopped delivering callback audio blocks."""


def _is_portaudio_busy(error):
    message = str(error).casefold()
    return any(
        marker in message
        for marker in (
            "device or resource busy",
            "resource busy",
            "device busy",
            "exclusive",
            "-9985",
        )
    )


def get_voice_threshold(environment=None):
    environment = os.environ if environment is None else environment
    value = environment.get("ROBOT_VOICE_THRESHOLD", "500")
    try:
        threshold = float(value)
    except (TypeError, ValueError) as error:
        raise ValueError("ROBOT_VOICE_THRESHOLD must be a non-negative number.") from error
    if not math.isfinite(threshold) or threshold < 0:
        raise ValueError("ROBOT_VOICE_THRESHOLD must be a finite non-negative number.")
    return threshold


def voice_detected(rms, threshold):
    return rms > threshold


def _input_devices(sounddevice):
    devices = sounddevice.query_devices()
    return list(devices)


def _input_device_summary(devices):
    entries = []
    for index, info in enumerate(devices):
        if int(info.get("max_input_channels", 0)) > 0:
            entries.append(
                f"{index}: {info.get('name', 'unnamed')} "
                f"(reported max input channels={info.get('max_input_channels')})"
            )
    return "; ".join(entries) if entries else "PortAudio did not report any input devices"


def resolve_input_device(sounddevice, configured_device=None):
    devices = _input_devices(sounddevice)
    if configured_device is not None and str(configured_device).strip():
        selection = str(configured_device).strip()
        if selection.isdecimal():
            index = int(selection)
            if 0 <= index < len(devices):
                return index, str(devices[index].get("name", index))
            raise RuntimeError(
                f"ROBOT_INPUT_DEVICE={selection} is outside the PortAudio device list "
                f"(0-{max(len(devices) - 1, 0)}). Available inputs: "
                f"{_input_device_summary(devices)}"
            )

        matches = [
            (index, str(info.get("name", "")))
            for index, info in enumerate(devices)
            if selection.casefold() in str(info.get("name", "")).casefold()
        ]
        if len(matches) == 1:
            return matches[0]
        if len(matches) > 1:
            raise ValueError(
                f"ROBOT_INPUT_DEVICE='{selection}' matches multiple devices. "
                f"Use a numeric PortAudio index. Available inputs: "
                f"{_input_device_summary(devices)}"
            )
        raise RuntimeError(
            f"No PortAudio device matches ROBOT_INPUT_DEVICE='{selection}'. "
            f"Use an index or unique device-name fragment. Available inputs: "
            f"{_input_device_summary(devices)}"
        )

    default_device = getattr(sounddevice.default, "device", (-1, -1))
    try:
        default_input = default_device[0]
    except (IndexError, KeyError, TypeError):
        default_input = default_device
    try:
        default_input = int(default_input)
    except (TypeError, ValueError):
        default_input = -1
    if 0 <= default_input < len(devices):
        return default_input, str(devices[default_input].get("name", default_input))

    reported_inputs = [
        (index, str(info.get("name", index)))
        for index, info in enumerate(devices)
        if int(info.get("max_input_channels", 0)) > 0
    ]
    if len(reported_inputs) == 1:
        return reported_inputs[0]
    raise RuntimeError(
        "PortAudio has no default input device"
        + (" and multiple input devices are available." if reported_inputs else ".")
        + " Set ROBOT_INPUT_DEVICE to a device index or unique name. "
        + f"Available inputs: {_input_device_summary(devices)}"
    )


@contextlib.contextmanager
def microphone_process_lock(lock_path=None):
    lock_path = Path(lock_path) if lock_path else Path(__file__).with_name(".robot_mic.lock")
    try:
        import fcntl
    except ImportError as error:
        raise RuntimeError("The shared microphone lock requires Linux/Unix fcntl support.") from error

    try:
        lock_file = lock_path.open("a+")
    except OSError as error:
        raise RuntimeError(f"Unable to create microphone lock {lock_path}: {error}") from error

    locked = False
    try:
        try:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            locked = True
        except BlockingIOError as error:
            lock_file.seek(0)
            owner_pid = lock_file.read().strip()
            owner_hint = (
                f"Recorded owner PID {owner_pid}; inspect it with `ps -fp {owner_pid}`. "
                if owner_pid.isdecimal()
                else "Inspect the running capture process before starting another. "
            )
            raise MicrophoneBusyError(
                "Another voice or wake listener in this project already owns the microphone. "
                + owner_hint
                + "Stop the other ./run.sh process with Ctrl+C before starting another capture mode."
            ) from error
        lock_file.seek(0)
        lock_file.truncate()
        lock_file.write(str(os.getpid()))
        lock_file.flush()
        yield
    finally:
        try:
            if locked:
                fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
        finally:
            lock_file.close()


def _configured_rate(environment):
    value = environment.get("ROBOT_INPUT_SAMPLE_RATE", str(DEFAULT_INPUT_SAMPLE_RATE))
    try:
        rate = int(value)
    except (TypeError, ValueError) as error:
        raise ValueError("ROBOT_INPUT_SAMPLE_RATE must be an integer in Hz.") from error
    if not 8000 <= rate <= 192000:
        raise ValueError("ROBOT_INPUT_SAMPLE_RATE must be between 8000 and 192000 Hz.")
    return rate


def _configured_channels(environment):
    value = environment.get("ROBOT_INPUT_CHANNELS", "1")
    try:
        channels = int(value)
    except (TypeError, ValueError) as error:
        raise ValueError("ROBOT_INPUT_CHANNELS must be 1 or 2.") from error
    if channels not in CHANNEL_FALLBACKS:
        raise ValueError("ROBOT_INPUT_CHANNELS must be 1 or 2.")
    return channels


class AudioInput:
    def __init__(
        self,
        stream,
        device_index,
        device_name,
        sample_rate,
        channels,
        blocksize,
        frames,
        callback_timeout=2.0,
    ):
        self.stream = stream
        self.device_index = device_index
        self.device_name = device_name
        self.sample_rate = sample_rate
        self.channels = channels
        self.blocksize = blocksize
        self._frames = frames
        self._callback_timeout = callback_timeout

    def read_mono(self):
        import numpy as np

        try:
            data, overflowed = self._frames.get(timeout=self._callback_timeout)
        except queue.Empty as error:
            raise AudioInputTimeout(
                f"No microphone callback data arrived from '{self.device_name}' "
                "for 2 seconds; the device may have disconnected or stalled. "
                "If the recorder's process state is D, it may be waiting in kernel/USB "
                "I/O and signals can remain pending."
            ) from error
        except Exception as error:
            if _is_portaudio_busy(error):
                raise PortAudioBusyError(
                    "The microphone became busy or unavailable during capture. "
                    "Check `fuser -v /dev/snd/*` (or `lsof /dev/snd/*`) for owners; "
                    f"PortAudio reported: {error}"
                ) from error
            raise RuntimeError(f"PortAudio microphone read failed: {error}") from error

        samples = np.frombuffer(data, dtype="<i2")
        expected = self.blocksize * self.channels
        if samples.size != expected:
            raise RuntimeError(
                f"PortAudio returned {samples.size} samples; expected {expected} "
                f"for {self.channels} channel(s)."
            )
        if self.channels == 1:
            return samples.astype("<i2", copy=False).tobytes(), overflowed

        mono = samples.reshape(-1, self.channels).astype(np.float64).mean(axis=1)
        mono = np.clip(np.rint(mono), -32768, 32767).astype("<i2")
        return mono.tobytes(), overflowed


@contextlib.contextmanager
def open_audio_input(sounddevice, environment=None):
    """Open and start a verified input stream, trying safe rate/channel fallbacks."""
    environment = os.environ if environment is None else environment
    configured_device = environment.get("ROBOT_INPUT_DEVICE")
    device_index, device_name = resolve_input_device(sounddevice, configured_device)
    preferred_rate = _configured_rate(environment)
    preferred_channels = _configured_channels(environment)
    rates = list(dict.fromkeys((preferred_rate,) + SAMPLE_RATE_FALLBACKS))
    channels_to_try = list(dict.fromkeys((preferred_channels,) + CHANNEL_FALLBACKS))
    failures = []
    active_stream = None
    active_config = None

    for rate in rates:
        blocksize = int(round(rate * BLOCK_SECONDS))
        for channels in channels_to_try:
            candidate = None
            frames = queue.Queue(maxsize=8)
            callback = _make_callback(frames)

            try:
                candidate = sounddevice.RawInputStream(
                    device=device_index,
                    samplerate=rate,
                    blocksize=blocksize,
                    channels=channels,
                    dtype="int16",
                    callback=callback,
                )
                candidate.start()
            except Exception as error:
                failures.append(f"{rate} Hz/{channels} ch: {error}")
                if candidate is not None:
                    try:
                        candidate.close()
                    except Exception as close_error:
                        failures.append(f"closing failed stream: {close_error}")
                if _is_portaudio_busy(error):
                    raise PortAudioBusyError(
                        f"Microphone '{device_name}' (PortAudio index {device_index}) is busy "
                        "or exclusively open. Another voice/record.py/wake listener or arecord "
                        "process may own it; stop that capture process before retrying. "
                        "Check `fuser -v /dev/snd/pcmC*` (or `lsof /dev/snd/pcmC*`) and "
                        "`ps -fp <PID>` for the PCM owner; control/seq nodes alone do not "
                        "prove capture ownership. "
                        f"PortAudio reported: {error}"
                    ) from error
                continue
            active_stream = candidate
            active_config = (rate, channels, blocksize, frames)
            break
        if active_stream is not None:
            break

    if active_stream is None:
        attempted = ", ".join(
            f"{rate} Hz/{channels} ch"
            for rate in rates
            for channels in channels_to_try
        )
        recent_failures = "; ".join(failures[-6:])
        raise RuntimeError(
            f"Unable to open microphone '{device_name}' (PortAudio index {device_index}). "
            f"Tried {attempted}. Set ROBOT_INPUT_DEVICE to the correct index/name, "
            "or adjust ROBOT_INPUT_SAMPLE_RATE / ROBOT_INPUT_CHANNELS in robot.env. "
            "Recheck the device list after reconnecting the mic; if ALSA shows "
            "'Subdevices: 0/1', no capture subdevice is available at that moment, "
            "which can indicate another process holds it but is not conclusive. "
            "Check `fuser -v /dev/snd/pcmC*` and inspect the PID with `ps -fp <PID>`; "
            "controlC/seq nodes alone are not PCM capture owners. "
            f"PortAudio errors: {recent_failures}"
        )

    sample_rate, channels, blocksize, frames = active_config
    audio_input = AudioInput(
        active_stream,
        device_index,
        device_name,
        sample_rate,
        channels,
        blocksize,
        frames,
    )
    try:
        yield audio_input
    finally:
        try:
            active_stream.stop()
        finally:
            active_stream.close()


def _make_callback(frames):
            def callback(indata, frame_count, time_info, status):
                item = (bytes(indata), bool(status))
                try:
                    frames.put_nowait(item)
                except queue.Full:
                    try:
                        frames.get_nowait()
                    except queue.Empty:
                        pass
                    frames.put_nowait((item[0], True))

            return callback


class StreamingResampler:
    """Stateful, anti-aliased conversion from the device rate to 16 kHz PCM."""

    def __init__(self, input_rate, output_rate=OUTPUT_SAMPLE_RATE):
        try:
            import numpy as np
            from scipy.signal import firwin, resample_poly
        except ImportError as error:
            raise RuntimeError(
                "缺少 numpy/scipy 音訊重取樣套件，請執行 ./setup_pi.sh。"
            ) from error

        ratio = Fraction(output_rate, input_rate)
        self._np = np
        self._resample_poly = resample_poly
        self._up = ratio.numerator
        self._down = ratio.denominator
        self._passthrough = self._up == self._down == 1
        if self._passthrough:
            self._filter = None
            self._buffer = np.empty(0, dtype=np.float64)
            self._buffer_start = 0
            self._input_count = 0
            self._next_output = 0
            return

        max_rate = max(self._up, self._down)
        half_len = 10 * max_rate
        self._guard_samples = math.ceil(half_len / self._up) + 1
        self._filter = firwin(
            2 * half_len + 1,
            1.0 / max_rate,
            window=("kaiser", 5.0),
        )
        self._buffer = np.empty(0, dtype=np.float64)
        self._buffer_start = 0
        self._input_count = 0
        self._next_output = 0

    def convert(self, mono_pcm):
        if self._passthrough:
            if len(mono_pcm) % 2:
                raise ValueError("PCM input must contain complete 16-bit samples.")
            return mono_pcm

        samples = self._np.frombuffer(mono_pcm, dtype="<i2").astype(self._np.float64)
        if not samples.size:
            return b""

        self._buffer = self._np.concatenate((self._buffer, samples))
        self._input_count += samples.size
        resampled = self._resample_poly(
            self._buffer,
            self._up,
            self._down,
            window=self._filter,
        )
        local_output_start = self._buffer_start * self._up // self._down
        safe_input_end = max(0, self._input_count - self._guard_samples)
        safe_output_end = safe_input_end * self._up // self._down
        local_start = self._next_output - local_output_start
        local_end = safe_output_end - local_output_start
        output = resampled[local_start:local_end]
        self._next_output = safe_output_end

        earliest_needed = (
            self._next_output * self._down // self._up - self._guard_samples
        )
        trim_to = max(
            self._buffer_start,
            max(0, earliest_needed // self._down * self._down),
        )
        if trim_to > self._buffer_start:
            self._buffer = self._buffer[trim_to - self._buffer_start :]
            self._buffer_start = trim_to

        return self._np.clip(
            self._np.rint(output), -32768, 32767
        ).astype("<i2").tobytes()
