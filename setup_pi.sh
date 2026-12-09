#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$PROJECT_DIR"

if ! command -v apt-get >/dev/null 2>&1; then
    echo "此安裝腳本適用於 Raspberry Pi OS / Ubuntu（apt）。"
    exit 1
fi

sudo apt-get update
sudo apt-get install -y \
    build-essential \
    cmake \
    pkg-config \
    libssl-dev \
    python3 \
    python3-venv \
    libportaudio2 \
    portaudio19-dev \
    espeak-ng \
    alsa-utils \
    ffmpeg \
    curl \
    unzip

python3 -m venv .venv
.venv/bin/python -m pip install --upgrade pip
.venv/bin/python -m pip install -r requirements.txt

echo
echo "安裝完成。下載喚醒詞模型後即可使用 wake 模式。"
echo "確認中文語音與音訊裝置："
echo "  bash scripts/check_espeak_voice.sh"
echo "  arecord -l"
echo "  aplay -l"
