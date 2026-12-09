#!/usr/bin/env python3
"""Legacy voice recorder using the shared, configurable PortAudio input."""

import sys
import signal
import time

from audio_input import (
    OUTPUT_SAMPLE_RATE,
    MicrophoneBusyError,
    PortAudioBusyError,
    StreamingResampler,
    get_voice_threshold,
    microphone_process_lock,
    open_audio_input,
    voice_detected,
)


RECORD_DURATION = 5
DIAGNOSTIC_INTERVAL = 5.0
COOLDOWN_SECONDS = 1.0
DEVICE_RETRY_SECONDS = 5


def _handle_stop_signal(signum, frame):
    raise KeyboardInterrupt


def get_rms(pcm_frame, numpy):
    samples = numpy.frombuffer(pcm_frame, dtype="<i2").astype(numpy.float64)
    if not samples.size:
        return 0.0
    return float(numpy.sqrt(numpy.mean(samples * samples)))


def read_resampled_frame(audio_input, resampler):
    mono_data, overflowed = audio_input.read_mono()
    if overflowed:
        print("音訊輸入發生 overflow，這一小段可能有遺失。", file=sys.stderr)
    return resampler.convert(mono_data)


def main():
    signal.signal(signal.SIGINT, _handle_stop_signal)
    signal.signal(signal.SIGTERM, _handle_stop_signal)
    try:
        import numpy
        import sounddevice as sd
        import scipy.io.wavfile as wav
    except ImportError as error:
        print(
            f"錄音依賴套件不完整：{error}。請執行 ./setup_pi.sh。",
            file=sys.stderr,
        )
        return 1

    try:
        threshold = get_voice_threshold()
        retry_delay = DEVICE_RETRY_SECONDS
        with microphone_process_lock():
            while True:
                try:
                    with open_audio_input(sd) as audio_input:
                        print(
                            f"麥克風：{audio_input.device_name}（PortAudio "
                            f"{audio_input.device_index}），{audio_input.sample_rate} Hz/"
                            f"{audio_input.channels} ch；轉換至 16 kHz mono。",
                            flush=True,
                        )
                        print(
                            f"音量觸發門檻：RMS > {threshold:g}；"
                            "每 5 秒顯示輸入音量。",
                            flush=True,
                        )

                        retry_delay = DEVICE_RETRY_SECONDS
                        resampler = StreamingResampler(audio_input.sample_rate)
                        last_report = time.monotonic()
                        interval_peak = 0.0
                        cooldown_until = 0.0

                        while True:
                            frame = read_resampled_frame(audio_input, resampler)
                            now = time.monotonic()
                            rms = get_rms(frame, numpy)
                            interval_peak = max(interval_peak, rms)

                            if now - last_report >= DIAGNOSTIC_INTERVAL:
                                print(
                                    f"輸入音量 RMS：目前 {rms:.1f}，近 5 秒 peak "
                                    f"{interval_peak:.1f}，觸發門檻 {threshold:g}。"
                                    "若 peak 持續偏低，請檢查 ROBOT_INPUT_DEVICE、"
                                    "麥克風音量及實際輸入。",
                                    flush=True,
                                )
                                last_report = now
                                interval_peak = 0.0

                            if now < cooldown_until or not voice_detected(rms, threshold):
                                continue

                            print(f"偵測到說話音量（RMS: {rms:.1f}），開始錄音...", flush=True)
                            target_samples = RECORD_DURATION * OUTPUT_SAMPLE_RATE
                            frames = [frame]
                            captured_samples = len(frame) // 2
                            while captured_samples < target_samples:
                                next_frame = read_resampled_frame(audio_input, resampler)
                                frames.append(next_frame)
                                captured_samples += len(next_frame) // 2

                            recording = numpy.frombuffer(
                                b"".join(frames), dtype="<i2"
                            )[:target_samples]
                            wav.write("test.wav", OUTPUT_SAMPLE_RATE, recording)
                            print("錄音完成！已產生 16 kHz mono test.wav。", flush=True)
                            cooldown_until = time.monotonic() + COOLDOWN_SECONDS
                            last_report = cooldown_until
                            interval_peak = 0.0
                except (ValueError, MicrophoneBusyError):
                    raise
                except PortAudioBusyError as error:
                    print(
                        f"麥克風忙碌/獨佔衝突：{error}。{retry_delay} 秒後重試。",
                        file=sys.stderr,
                        flush=True,
                    )
                    time.sleep(retry_delay)
                    retry_delay = min(retry_delay * 2, 30)
                except Exception as error:
                    print(
                        f"麥克風連線/讀取失敗：{error}。{retry_delay} 秒後重新掃描裝置。",
                        file=sys.stderr,
                        flush=True,
                    )
                    time.sleep(retry_delay)
                    retry_delay = min(retry_delay * 2, 30)
    except KeyboardInterrupt:
        print("\n錄音程式已安全終止。")
        return 0
    except MicrophoneBusyError as error:
        print(f"麥克風已被另一個 voice/wake 程序佔用：{error}", file=sys.stderr)
        return 1
    except ValueError as error:
        print(f"麥克風設定無效：{error}", file=sys.stderr)
        return 1
    except Exception as error:
        print(f"錄音/麥克風啟動失敗：{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
