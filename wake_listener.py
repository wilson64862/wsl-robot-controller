#!/usr/bin/env python3
"""Offline Vosk wake-word listener and command recorder for Raspberry Pi."""

import argparse
import array
import json
import math
import subprocess
import sys
import time
import wave
from pathlib import Path

from audio_input import (
    MicrophoneBusyError,
    OUTPUT_SAMPLE_RATE,
    PortAudioBusyError,
    StreamingResampler,
    get_voice_threshold,
    microphone_process_lock,
    open_audio_input,
)

SAMPLE_RATE = OUTPUT_SAMPLE_RATE
BLOCK_SIZE = 1600
BLOCK_SECONDS = BLOCK_SIZE / SAMPLE_RATE
WAKE_PHRASES = ("嘿名字",)
WAKE_GRAMMAR = ("嘿 名字",)
DEFAULT_MODEL = Path(__file__).resolve().parent / "models" / "vosk-model-small-cn-0.22"
START_TIMEOUT_SECONDS = 8.0
SILENCE_SECONDS = 0.7
MAX_COMMAND_SECONDS = 15.0
DEVICE_RETRY_SECONDS = 5
VOICE_THRESHOLD = 500
MIN_COMMAND_SECONDS = 0.3


def normalize_transcript(text):
    return "".join(character for character in text if character.isalnum())


def contains_wake_phrase(text):
    normalized = normalize_transcript(text)
    return any(phrase in normalized for phrase in WAKE_PHRASES)


def frame_rms(frame):
    samples = array.array("h")
    samples.frombytes(frame)
    if sys.byteorder != "little":
        samples.byteswap()
    if not samples:
        return 0.0
    return math.sqrt(sum(sample * sample for sample in samples) / len(samples))


class CommandCapture:
    def __init__(
        self,
        started_at,
        threshold=VOICE_THRESHOLD,
        start_timeout=START_TIMEOUT_SECONDS,
        silence_duration=SILENCE_SECONDS,
        max_duration=MAX_COMMAND_SECONDS,
    ):
        self.started_at = started_at
        self.threshold = threshold
        self.start_timeout = start_timeout
        self.silence_duration = silence_duration
        self.max_duration = max_duration
        self.frames = []
        self.speech_started_at = None
        self.last_voice_at = None
        self.finished = False
        self.timed_out = False

    def feed(self, frame, now):
        if self.finished:
            return True

        has_voice = frame_rms(frame) >= self.threshold
        if self.speech_started_at is None:
            if has_voice:
                self.speech_started_at = now
                self.last_voice_at = now
                self.frames.append(frame)
            elif now - self.started_at >= self.start_timeout:
                self.finished = True
                self.timed_out = True
            return self.finished

        self.frames.append(frame)
        if has_voice:
            self.last_voice_at = now
        if (
            now - self.last_voice_at >= self.silence_duration
            or now - self.speech_started_at >= self.max_duration
        ):
            self.finished = True
        return self.finished

    @property
    def duration(self):
        return sum(len(frame) for frame in self.frames) / 2 / SAMPLE_RATE


def write_wav(path, frames):
    with wave.open(str(path), "wb") as wav_file:
        wav_file.setnchannels(1)
        wav_file.setsampwidth(2)
        wav_file.setframerate(SAMPLE_RATE)
        wav_file.writeframes(b"".join(frames))


def validate_model_directory(model_dir):
    if not model_dir.is_dir():
        raise FileNotFoundError(
            "找不到 Vosk 中文模型："
            f"{model_dir}\n請依 README 下載並解壓 vosk-model-small-cn-0.22。"
        )


def recognition_text(recognizer, final_result):
    result = json.loads(recognizer.Result() if final_result else recognizer.PartialResult())
    return result.get("text", "")


def create_wake_recognizer(vosk, model):
    grammar = json.dumps(WAKE_GRAMMAR, ensure_ascii=False)
    return vosk.KaldiRecognizer(model, SAMPLE_RATE, grammar)


def read_audio_frame(audio_input, resampler):
    mono_data, overflowed = audio_input.read_mono()
    if overflowed:
        print("音訊輸入發生 overflow，這一小段可能有遺失。", file=sys.stderr)
    return resampler.convert(mono_data)


def capture_command(
    audio_input, resampler, clock=time.monotonic, threshold=VOICE_THRESHOLD
):
    capture = CommandCapture(started_at=clock(), threshold=threshold)
    while not capture.finished:
        capture.feed(read_audio_frame(audio_input, resampler), clock())
    return capture


def run(model_dir):
    validate_model_directory(model_dir)
    try:
        import sounddevice as sd
    except ImportError as error:
        raise RuntimeError("缺少 sounddevice，請執行 ./setup_pi.sh 安裝 venv 套件。") from error
    try:
        import vosk
    except ImportError as error:
        raise RuntimeError("缺少 Vosk，請執行 ./setup_pi.sh 安裝 venv 套件。") from error

    binary = Path(__file__).resolve().parent / "build" / "robot_navigator"
    if not binary.is_file():
        raise FileNotFoundError("找不到 build/robot_navigator，請先執行 ./run.sh wake 建置程式。")

    print(f"正在載入本機喚醒詞模型：{model_dir}", flush=True)
    model = vosk.Model(str(model_dir))
    print("喚醒詞監聽已啟動；請說「嘿，名字」。按 Ctrl+C 結束。", flush=True)
    voice_threshold = get_voice_threshold()

    retry_delay = DEVICE_RETRY_SECONDS
    with microphone_process_lock():
        while True:
            recognizer = create_wake_recognizer(vosk, model)
            command = None
            try:
                with open_audio_input(sd) as audio_input:
                    print(
                        f"麥克風：{audio_input.device_name}（PortAudio "
                        f"{audio_input.device_index}），{audio_input.sample_rate} Hz/"
                        f"{audio_input.channels} ch；轉換至 16 kHz mono；"
                        f"語音門檻 RMS={voice_threshold:g}。",
                        flush=True,
                    )
                    retry_delay = DEVICE_RETRY_SECONDS
                    resampler = StreamingResampler(audio_input.sample_rate)
                    while True:
                        frame = read_audio_frame(audio_input, resampler)
                        final_result = recognizer.AcceptWaveform(frame)
                        if contains_wake_phrase(recognition_text(recognizer, final_result)):
                            print("已偵測喚醒詞。請在 8 秒內說出指令。", flush=True)
                            command = capture_command(
                                audio_input, resampler, threshold=voice_threshold
                            )
                            break
            except (ValueError, MicrophoneBusyError):
                raise
            except PortAudioBusyError as error:
                print(
                    f"麥克風忙碌/獨佔衝突：{error} 將於 {retry_delay} 秒後重試。",
                    file=sys.stderr,
                    flush=True,
                )
                time.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
                continue
            except Exception as error:
                print(
                    f"麥克風不可用或已中斷：{error}。{retry_delay} 秒後重新掃描裝置。",
                    file=sys.stderr,
                    flush=True,
                )
                time.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
                continue

            if command is None:
                continue
            if command.timed_out:
                print("沒有收到指令，繼續等待喚醒詞。", flush=True)
                continue
            if command.duration < MIN_COMMAND_SECONDS:
                print("指令太短，已略過；繼續等待喚醒詞。", flush=True)
                continue

            write_wav(Path(__file__).resolve().parent / "test.wav", command.frames)
            print("指令錄音完成，交由既有語音流程處理。", flush=True)
            # The input stream is closed before TTS starts, preventing speaker echo
            # from being recognized as a new wake phrase.
            result = subprocess.run([str(binary), "--once"], cwd=binary.parent.parent, check=False)
            if result.returncode:
                print(
                    f"語音指令處理失敗（結束碼 {result.returncode}）；重新開始監聽。",
                    file=sys.stderr,
                    flush=True,
                )
            print("重新開始本機喚醒詞監聽。", flush=True)


def main():
    parser = argparse.ArgumentParser(description="Offline Vosk wake-word listener")
    parser.add_argument("--model-dir", type=Path, default=DEFAULT_MODEL)
    args = parser.parse_args()
    try:
        run(args.model_dir.expanduser().resolve())
    except KeyboardInterrupt:
        print("\n喚醒詞監聽已停止。")
        return 0
    except MicrophoneBusyError as error:
        print(f"麥克風已被另一個 voice/wake 程序佔用：{error}", file=sys.stderr)
        return 1
    except Exception as error:
        print(f"喚醒詞啟動失敗：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
