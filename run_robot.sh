#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$PROJECT_DIR"
MODE="${1:-voice}"

if [ "$MODE" != "voice" ] && [ "$MODE" != "text" ] && [ "$MODE" != "wake" ]; then
    echo "用法：$0 [voice|text|wake]"
    exit 2
fi

if [ ! -f robot.env ]; then
    echo "找不到 robot.env。請先複製 robot.env.example 為 robot.env，並填入 GROQ_API_KEY。"
    exit 1
fi

set -a
# robot.env is a local shell-style environment file maintained by the user.
source ./robot.env
set +a

if [ -z "${GROQ_API_KEY:-}" ] || [ "$GROQ_API_KEY" = "貼上你的_Groq_API_Key" ]; then
    echo "GROQ_API_KEY 尚未設定，請編輯 robot.env。"
    exit 1
fi

echo "正在編譯 Raspberry Pi 版本..."
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2

if ! bash "$PROJECT_DIR/scripts/check_espeak_voice.sh"; then
    exit 1
fi

if [ "$MODE" = "text" ]; then
    echo "文字測試模式。輸入中文指令，輸入 exit 離開。"
    exec ./build/robot_navigator --text
fi

VENV_PYTHON="$PROJECT_DIR/.venv/bin/python"
if [ ! -x "$VENV_PYTHON" ]; then
    echo "找不到專案 Python venv，請先執行 ./setup_pi.sh"
    exit 1
fi

if [ "$MODE" = "wake" ]; then
    "$VENV_PYTHON" -c "import numpy, scipy.signal, sounddevice, vosk" || {
        echo "喚醒詞或音訊重取樣套件不完整，請執行 ./setup_pi.sh"
        exit 1
    }
    exec "$VENV_PYTHON" "$PROJECT_DIR/wake_listener.py"
fi

"$VENV_PYTHON" -c "import numpy, sounddevice, scipy.io.wavfile" || {
    echo "Python 錄音套件不完整，請執行 ./setup_pi.sh"
    exit 1
}

RECORDER_PID=""
cleanup() {
    if [ -n "$RECORDER_PID" ] && kill -0 "$RECORDER_PID" 2>/dev/null; then
        kill -INT "$RECORDER_PID" 2>/dev/null || true
        for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
            recorder_state="$(ps -o stat= -p "$RECORDER_PID" 2>/dev/null || true)"
            if [ -z "$recorder_state" ] || [[ "$recorder_state" == Z* ]]; then
                break
            fi
            sleep 0.1
        done
        recorder_state="$(ps -o stat= -p "$RECORDER_PID" 2>/dev/null || true)"
        if [ -n "$recorder_state" ] && [[ "$recorder_state" != Z* ]]; then
            recorder_command="$(ps -o args= -p "$RECORDER_PID" 2>/dev/null || true)"
            if [[ "$recorder_state" == D* ]]; then
                echo "錄音程序 PID $RECORDER_PID 處於 D state；不再送 signal，等待 kernel/音訊 I/O 恢復後回收。" >&2
            elif [[ "$recorder_command" == *record.py* ]]; then
                echo "錄音程序 PID $RECORDER_PID（$recorder_command）未回應 Ctrl+C；已確認為本腳本的 record.py，送出一次 SIGTERM。" >&2
                kill -TERM "$RECORDER_PID" 2>/dev/null || true
            else
                echo "錄音子程序 PID $RECORDER_PID（state $recorder_state）仍在執行但 command 未確認為 record.py；不升級 signal，等待結束。" >&2
            fi
        fi
    fi
    if [ -n "$RECORDER_PID" ]; then
        wait "$RECORDER_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

"$VENV_PYTHON" "$PROJECT_DIR/record.py" &
RECORDER_PID=$!

sleep 1
if ! kill -0 "$RECORDER_PID" 2>/dev/null; then
    echo "錄音程式未能啟動，請確認麥克風已連接且可使用。"
    wait "$RECORDER_PID" || true
    exit 1
fi

echo "錄音與語音助理已啟動。按 Ctrl+C 結束。"
./build/robot_navigator
