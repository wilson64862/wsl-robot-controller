#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
TEMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TEMP_DIR"' EXIT
PROJECT="$TEMP_DIR/project"
STUBS="$TEMP_DIR/stubs"
mkdir -p "$PROJECT/scripts" "$PROJECT/build" "$PROJECT/.venv/bin" "$STUBS"
cp "$ROOT_DIR/run_robot.sh" "$PROJECT/run_robot.sh"
cp "$ROOT_DIR/scripts/check_espeak_voice.sh" "$PROJECT/scripts/check_espeak_voice.sh"
printf 'GROQ_API_KEY="test-key"\n' >"$PROJECT/robot.env"

cat >"$STUBS/cmake" <<'STUB'
#!/usr/bin/env bash
exit 0
STUB

cat >"$STUBS/espeak-ng" <<'STUB'
#!/usr/bin/env bash
printf ' 5 cmn Mandarin Chinese\n'
STUB

cat >"$PROJECT/.venv/bin/python" <<'STUB'
#!/usr/bin/env bash
if [ "${1:-}" = "-c" ]; then
    exit 0
fi
exec "$RECORDER_SCRIPT"
STUB

cat >"$PROJECT/build/robot_navigator" <<'STUB'
#!/usr/bin/env bash
if [ "${ROBOT_TEST_HOLD_CPP:-}" = "1" ]; then
    echo "$$" >"$CPP_PID_FILE"
    trap 'exit 130' INT
    while true; do
        sleep 0.1
    done
fi
sleep 0.1
exit 0
STUB

cat >"$TEMP_DIR/record.py" <<'STUB'
#!/usr/bin/env python3
import os
import signal
import time

with open(os.environ["RECORDER_PID_FILE"], "w", encoding="ascii") as output:
    output.write(str(os.getpid()))

def stop(signum, frame):
    with open(os.environ["RECORDER_STOP_FILE"], "w", encoding="ascii") as output:
        output.write(str(signum))
    raise SystemExit(0)

def terminate(signum, frame):
    with open(os.environ["RECORDER_TERM_FILE"], "w", encoding="ascii") as output:
        output.write(str(signum))
    raise SystemExit(0)

signal.signal(signal.SIGTERM, terminate)
if os.environ.get("RECORDER_IGNORE_INT"):
    signal.signal(signal.SIGINT, signal.SIG_IGN)
else:
    signal.signal(signal.SIGINT, stop)
if os.environ.get("RECORDER_EXIT_AFTER"):
    time.sleep(float(os.environ["RECORDER_EXIT_AFTER"]))
    raise SystemExit(0)
while True:
    time.sleep(0.1)
STUB

chmod +x "$STUBS/cmake" "$STUBS/espeak-ng" \
    "$PROJECT/.venv/bin/python" "$PROJECT/build/robot_navigator" \
    "$TEMP_DIR/record.py"

PATH="$STUBS:$PATH" \
RECORDER_SCRIPT="$TEMP_DIR/record.py" \
RECORDER_PID_FILE="$TEMP_DIR/recorder.pid" \
RECORDER_STOP_FILE="$TEMP_DIR/recorder.stopped" \
bash "$PROJECT/run_robot.sh" voice

if [ ! -f "$TEMP_DIR/recorder.pid" ] || [ ! -f "$TEMP_DIR/recorder.stopped" ]; then
    echo "FAIL: run_robot did not interrupt its recorder on normal exit" >&2
    exit 1
fi

RECORDER_PID="$(cat "$TEMP_DIR/recorder.pid")"
if ps -p "$RECORDER_PID" >/dev/null 2>&1; then
    echo "FAIL: run_robot left recorder PID $RECORDER_PID alive" >&2
    exit 1
fi

echo "PASS: run_robot interrupted and reaped its recorder on normal exit"

rm -f "$TEMP_DIR/recorder.pid" "$TEMP_DIR/recorder.stopped"
PATH="$STUBS:$PATH" \
RECORDER_SCRIPT="$TEMP_DIR/record.py" \
RECORDER_PID_FILE="$TEMP_DIR/recorder.pid" \
RECORDER_STOP_FILE="$TEMP_DIR/recorder.stopped" \
RECORDER_TERM_FILE="$TEMP_DIR/recorder.term" \
RECORDER_IGNORE_INT=1 \
bash "$PROJECT/run_robot.sh" voice

RECORDER_PID="$(cat "$TEMP_DIR/recorder.pid")"
if ps -p "$RECORDER_PID" >/dev/null 2>&1; then
    echo "FAIL: run_robot did not terminate its verified interruptible record.py child" >&2
    exit 1
fi
if [ "$(cat "$TEMP_DIR/recorder.term")" != "15" ]; then
    echo "FAIL: run_robot did not send SIGTERM to its verified record.py child" >&2
    exit 1
fi

echo "PASS: run_robot used targeted SIGTERM only for its verified interruptible record.py child"

rm -f "$TEMP_DIR/recorder.pid" "$TEMP_DIR/recorder.stopped" "$TEMP_DIR/recorder.term"
PATH="$STUBS:$PATH" \
RECORDER_SCRIPT="$TEMP_DIR/record.py" \
RECORDER_PID_FILE="$TEMP_DIR/recorder.pid" \
RECORDER_STOP_FILE="$TEMP_DIR/recorder.stopped" \
RECORDER_TERM_FILE="$TEMP_DIR/recorder.term" \
CPP_PID_FILE="$TEMP_DIR/cpp.pid" \
ROBOT_TEST_HOLD_CPP=1 \
python3 - "$PROJECT/run_robot.sh" <<'PY'
import os
import signal
import subprocess
import sys
import time

process = subprocess.Popen(
    ["bash", sys.argv[1], "voice"],
    env=os.environ.copy(),
    start_new_session=True,
    stdout=subprocess.PIPE,
    stderr=subprocess.PIPE,
    text=True,
)
deadline = time.monotonic() + 10
pid_file = os.environ["RECORDER_PID_FILE"]
while not os.path.exists(pid_file) and time.monotonic() < deadline:
    time.sleep(0.05)
if not os.path.exists(pid_file):
    process.kill()
    raise SystemExit("FAIL: run_robot did not start its recorder for Ctrl+C test")

os.killpg(process.pid, signal.SIGINT)
stdout, stderr = process.communicate(timeout=10)
if process.returncode not in (0, 130, -signal.SIGINT):
    raise SystemExit(f"FAIL: run_robot exited unexpectedly after Ctrl+C: {process.returncode}\n{stdout}\n{stderr}")

recorder_pid = int(open(pid_file, encoding="ascii").read())
try:
    os.kill(recorder_pid, 0)
except ProcessLookupError:
    pass
else:
    raise SystemExit(f"FAIL: run_robot left recorder PID {recorder_pid} alive after Ctrl+C")
if not os.path.exists(os.environ["RECORDER_STOP_FILE"]):
    raise SystemExit("FAIL: Ctrl+C did not interrupt the recorder")

print("PASS: Ctrl+C stopped and reaped run_robot's recorder")
PY

cat >"$STUBS/ps" <<'STUB'
#!/usr/bin/env bash
if [ "${1:-}" = "-o" ] && [ "${2:-}" = "stat=" ]; then
    printf 'D\n'
elif [ "${1:-}" = "-o" ] && [ "${2:-}" = "args=" ]; then
    printf 'python3 %s\n' "$RECORDER_SCRIPT"
else
    exec /bin/ps "$@"
fi
STUB
chmod +x "$STUBS/ps"

rm -f "$TEMP_DIR/recorder.pid" "$TEMP_DIR/recorder.stopped" "$TEMP_DIR/recorder.term"
OUTPUT="$(
    PATH="$STUBS:$PATH" \
    RECORDER_SCRIPT="$TEMP_DIR/record.py" \
    RECORDER_PID_FILE="$TEMP_DIR/recorder.pid" \
    RECORDER_STOP_FILE="$TEMP_DIR/recorder.stopped" \
    RECORDER_TERM_FILE="$TEMP_DIR/recorder.term" \
    RECORDER_IGNORE_INT=1 \
    RECORDER_EXIT_AFTER=4 \
    bash "$PROJECT/run_robot.sh" voice 2>&1
)"
if [[ "$OUTPUT" != *"D state"* ]] || [ -f "$TEMP_DIR/recorder.term" ]; then
    echo "FAIL: run_robot escalated signals for a recorder reported in D state" >&2
    printf '%s\n' "$OUTPUT" >&2
    exit 1
fi

echo "PASS: run_robot did not escalate signals for a recorder reported in D state"
