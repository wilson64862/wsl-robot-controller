#!/usr/bin/env bash
set -euo pipefail

if ! command -v espeak-ng >/dev/null 2>&1; then
    echo "找不到 espeak-ng，請執行 ./setup_pi.sh" >&2
    exit 1
fi

voices="$(espeak-ng --voices)" || {
    echo "無法讀取 espeak-ng 語音清單。" >&2
    exit 1
}

if ! grep -E '(^|[[:space:]])cmn([[:space:]]|$)' <<<"$voices" >/dev/null; then
    echo "目前 espeak-ng 沒有 cmn 普通話語音，請檢查語音套件。" >&2
    exit 1
fi
