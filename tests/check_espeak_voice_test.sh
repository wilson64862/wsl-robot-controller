#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
CHECK_SCRIPT="$ROOT_DIR/scripts/check_espeak_voice.sh"
TEMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TEMP_DIR"' EXIT
mkdir -p "$TEMP_DIR/bin" "$TEMP_DIR/empty"

cat >"$TEMP_DIR/bin/espeak-ng" <<'STUB'
#!/usr/bin/env bash
case "${ESPEAK_TEST_CASE:-success}" in
    success)
        printf ' 5 cmn Mandarin Chinese\n 5 cmn-latn-pinyin Pinyin\n'
        for ((index = 0; index < 5000; index++)); do
            printf ' 5 en English voice output used to exceed typical pipe buffers\n'
        done
        ;;
    missing) printf ' 5 en English\n' ;;
    failure) exit 7 ;;
esac
STUB
chmod +x "$TEMP_DIR/bin/espeak-ng"

if PATH="$TEMP_DIR/bin:$PATH" ESPEAK_TEST_CASE=success bash "$CHECK_SCRIPT"; then
    echo "PASS: cmn is accepted"
else
    echo "FAIL: cmn should be accepted" >&2
    exit 1
fi

if output="$(PATH="$TEMP_DIR/bin:$PATH" ESPEAK_TEST_CASE=missing bash "$CHECK_SCRIPT" 2>&1)"; then
    echo "FAIL: missing cmn should fail" >&2
    exit 1
else
    case "$output" in
        *"沒有 cmn 普通話語音"*) echo "PASS: missing cmn is rejected explicitly" ;;
        *) echo "FAIL: missing cmn error was unclear: $output" >&2; exit 1 ;;
    esac
fi

if output="$(PATH="$TEMP_DIR/bin:$PATH" ESPEAK_TEST_CASE=failure bash "$CHECK_SCRIPT" 2>&1)"; then
    echo "FAIL: espeak-ng failure should fail" >&2
    exit 1
else
    case "$output" in
        *"無法讀取 espeak-ng 語音清單"*) echo "PASS: espeak-ng failure is reported explicitly" ;;
        *) echo "FAIL: espeak-ng error was unclear: $output" >&2; exit 1 ;;
    esac
fi

if output="$(PATH="$TEMP_DIR/empty" /bin/bash "$CHECK_SCRIPT" 2>&1)"; then
    echo "FAIL: missing espeak-ng should fail" >&2
    exit 1
else
    case "$output" in
        *"找不到 espeak-ng"*) echo "PASS: missing espeak-ng is reported explicitly" ;;
        *) echo "FAIL: missing command error was unclear: $output" >&2; exit 1 ;;
    esac
fi
