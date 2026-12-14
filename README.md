# Raspberry Pi 語音機器人

這是從原專案整理出的 Raspberry Pi/Linux 獨立副本。包含本機喚醒詞、Groq 語音辨識與對話 API、中文語音合成及既有模擬導航。不包含影像辨識，也不控制實體底盤。導航仍是 mock：沒有連接 Arduino、ROS 2、雷射雷達或實車導航系統。

## 建議環境

- Raspberry Pi 4 或 5，64-bit Raspberry Pi OS Bookworm 或 Ubuntu 24.04。
- 可連網的 Wi-Fi；喚醒詞偵測本機離線執行，但語音辨識及對話需要連到 Groq。
- USB 麥克風與喇叭，或 USB 音效卡搭配麥克風和喇叭。
- Groq API key。

Wi-Fi 在作業系統層設定。無螢幕安裝時，可用 Raspberry Pi Imager 的 OS Customisation 設定 Wi-Fi、使用者與 SSH；開機後確認連線：

```bash
hostname -I
curl -I https://api.groq.com
```

## 安裝

將整個隔離工作副本資料夾複製到 Raspberry Pi（例如透過 SFTP/USB），進入該資料夾後執行：

```bash
chmod +x setup_pi.sh run.sh run_robot.sh
./setup_pi.sh
cp robot.env.example robot.env
nano robot.env
```

在 `robot.env` 設定 `GROQ_API_KEY`，不要把金鑰貼到命令列或提交到版本控制；保護檔案：

```bash
chmod 600 robot.env
```

`setup_pi.sh` 安裝編譯、PortAudio 系統函式庫與 Python venv，再以專案 `.venv` 的 pip 安裝 `requirements.txt`。語音與喚醒模式一律使用這個 venv；不需要 distro 的 `python3-sounddevice`。文字模式不需要麥克風或 Python 音訊套件，但仍使用 espeak-ng 播報回覆。

若要手動安裝，以下是 `setup_pi.sh` 使用的系統套件與 Python venv 指令：

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake pkg-config libssl-dev python3 \
  python3-venv libportaudio2 portaudio19-dev espeak-ng alsa-utils ffmpeg curl unzip
python3 -m venv .venv
.venv/bin/python -m pip install --upgrade pip
.venv/bin/python -m pip install -r requirements.txt
```

`robot.env.example` 以 USB PnP Sound Device 為範例，透過穩定的裝置名稱片段選擇麥克風。可在 `robot.env` 調整：

```bash
ROBOT_INPUT_DEVICE="USB PnP Sound Device"
ROBOT_INPUT_SAMPLE_RATE="48000"
ROBOT_INPUT_CHANNELS="1"
ROBOT_VOICE_THRESHOLD="500"
```

`ROBOT_INPUT_DEVICE` 可設為 PortAudio 裝置索引或唯一名稱片段；建議使用名稱片段，因索引會在重插或重新開機後改變。若名稱不唯一，程式會列出候選裝置並要求改用更精確名稱或索引。錄音會實際嘗試開啟設定，不只依賴 `max_input_channels` 的裝置查詢結果；若單聲道開啟失敗，會嘗試雙聲道並下混為 mono。取樣率依設定優先，失敗時會重試 48/44.1/32/16 kHz。若裝置拔除或 PortAudio 暫時不可用，voice/wake 會關閉舊串流、重新列舉並以退避間隔重試。

## 下載本機喚醒模型

預設使用 Vosk 中文小型模型 `vosk-model-small-cn-0.22`。在專案根目錄執行：

```bash
mkdir -p models
cd models
curl -fL https://alphacephei.com/vosk/models/vosk-model-small-cn-0.22.zip \
  -o vosk-model-small-cn-0.22.zip
unzip vosk-model-small-cn-0.22.zip
rm vosk-model-small-cn-0.22.zip
cd ..
```

模型目錄應為 `models/vosk-model-small-cn-0.22/`。官方 [Vosk Models](https://alphacephei.com/vosk/models) 頁面列出此模型為 42 MB、Apache 2.0 授權；下載時仍請保留並遵守模型隨附的授權檔案與條款。Vosk 中文 small 是通用離線 ASR 模型，不是專用 wake-word 模型；監聽時會以「嘿 名字」限制解碼範圍，降低持續辨識任意中文的負擔，但樹莓派上的喚醒準確率與環境噪音表現仍需實際測試。

## 啟動

先用鍵盤測試（無需麥克風）：

```bash
./run.sh text
```

在 `你>` 輸入中文指令，輸入 `exit` 離開。

沿用既有音量觸發錄音與常駐語音處理流程：

```bash
./run.sh voice
```

啟動本機喚醒詞模式：

```bash
./run.sh wake
```

說「嘿，名字」後，在 8 秒內說出指令；系統會在靜音約 0.7 秒後結束錄音，並呼叫既有 C++ → Whisper → Groq LLM → espeak-ng 流程。沒有收到指令時會繼續監聽。需要 Ctrl+C 停止。`wake_listener.py` 不會將持續監聽音訊送上網路；只有喚醒後錄下的指令 WAV 會交給 Groq Whisper。處理回覆與 TTS 期間會關閉/釋放麥克風串流，避免喇叭回音再次觸發喚醒。

可直接使用 `./run_robot.sh [text|voice|wake]`，不帶模式時預設為 `voice`。

## 即時語音連接遠端導航

在 `robot.env` 設定導航端的 IP 和 HTTP 埠號；例如 Pi 的 `eth0` 是 `192.168.50.1`、導航端是 `192.168.50.2`：

```bash
NAV_HOST="192.168.50.2"
NAV_PORT="8080"
ROBOT_TOKEN="填入導航端核發的 API Token"
```

`ROBOT_TOKEN` 僅用於 `POST /tasks`，以 `Authorization: Bearer` 標頭傳送；`GET /destinations` 不帶 Token。請只在本機 `robot.env` 設定 Token，確認該檔案權限為 `600`，不要貼到聊天、命令列或提交版本控制。若 Token 曾公開，先撤銷並重新產生。

`NAV_HOST` 和 `NAV_PORT` 會修剪首尾空白，因此 `robot.env` 使用 LF 或 CRLF 行尾都可正常解析。

導航端必須提供 `GET /destinations`（回傳 `success`、`map` 及目的地 ID 字串陣列）及 `POST /tasks`（接受單筆 `goto` 或 `stop` JSON 命令），並監聽可從網路連入的介面。例如：

```bash
curl http://192.168.50.2:8080/destinations
curl http://192.168.50.2:8080/status
```

`POST /tasks` 的目的地命令格式為 `{"command":"goto","target":"door"}`，停止格式為 `{"command":"stop"}`。設定完成後，在 Pi 執行 `./run.sh wake`。流程是本機 Vosk 偵測「嘿，名字」→錄下指令→Groq Whisper/LLM 判斷目的地→將有效的目的地 ID 傳給導航端。目的地只能是 `/destinations` 清單中的 ID；多個目的地會依序提交為多筆 `/tasks` 請求。遠端模式也支援停止導航，不會傳送相對移動、座標、查詢位置或狀態等指令。未列出的地點和其他動作不會轉成導航任務。若 `NAV_HOST` 留空，程式維持原本的本機模擬導航模式。

若回覆狀態為 `test_only` 且 `executed=false`，代表服務只測試接收命令，沒有執行導航；程式會明確播報此狀態。一般的 `success=true` 或任務已提交也不代表機器人已抵達。`GET /status` 可手動檢查服務狀態，但語音程式不會呼叫該端點。

喚醒詞辨識在本機執行；喚醒後的指令錄音會上傳至 Groq。API 測試服務只會回覆接受，不會讓實體機器人移動。實際導航需要另一台設備上有真正連接地圖/導航堆疊的 API 服務；不要把未驗證的 mock 服務或無驗證的導航 API 暴露到公用網路。

## 麥克風與音訊

檢查系統可用裝置與普通話 TTS：

```bash
arecord -l
aplay -l
bash scripts/check_espeak_voice.sh
speaker-test -t wav -c 2
```

查詢 sounddevice/PortAudio 的裝置索引與名稱（索引不等於 ALSA card/device 編號）：

```bash
.venv/bin/python -c 'import sounddevice as sd; print("default:", sd.default.device); [print(i, d["name"], "max_input_channels=", d["max_input_channels"]) for i, d in enumerate(sd.query_devices())]'
```

目前偵測到的 USB PnP Sound Device 列為 ALSA card 3/device 0、PortAudio index 1，支援 48 kHz；這些索引可能變動，應以查詢結果及 `ROBOT_INPUT_DEVICE` 的穩定名稱片段為準。喚醒和舊 voice 模式共用 `audio_input.py`：以裝置原生取樣率錄音，再用有狀態的 polyphase FIR 重取樣至 16 kHz mono；雙聲道回退會先下混，不會只改 WAV 標頭或丟棄樣本。`ROBOT_VOICE_THRESHOLD`（預設 500）同時用於 wake/voice 錄音的語音活動判斷；wake 啟動時會印出實際門檻。若背景聲讓錄音延遲停止，可逐步調高門檻；過高則可能漏掉小聲指令，甚至等滿 8 秒仍未偵測到指令。`record.py` 每 5 秒印出目前 RMS、近 5 秒 peak 及觸發門檻，可用來協助微調。

### 麥克風佔用、裝置中斷與沒有音量

- 同一專案的 voice/wake 監聽器使用共享鎖，避免重複 capture；一次只能執行一個 `./run.sh` voice 或 wake。程式執行期間會佔用麥克風，`arecord` 等錄音測試通常不能同時開啟。先在原終端按 `Ctrl+C` 停止 `./run.sh`，等它退出後再執行測試。`run_robot.sh` 會對自己啟動的 `record.py` 發送一次 Ctrl+C 並回收子程序；若它仍在執行，僅在 PID/command 確認仍是本腳本的 `record.py` 且 state 非 `D` 時才送一次定向 SIGTERM。若程序處於 `D` state，會提示並等待核心 I/O 恢復，不再升級送 signal。
- `arecord -l` 的 `Subdevices: 0/1` 表示當下沒有可用的 capture subdevice，可能與其他程序佔用一致，但單靠這行不能確定原因。先查真正的 PCM capture 節點與 PID：

  ```bash
  fuser -v /dev/snd/pcmC*
  # 或
  lsof /dev/snd/pcmC*
  ps -fp <PID>
  ```

  例如 `/dev/snd/pcmC3D0c` 是 capture PCM 節點；`/dev/snd/controlC3` 或 `/dev/snd/seq` 上的 wireplumber/pipewire 項目本身不代表它們持有 capture PCM。確認 PID 的 command 後，若是本專案的 recorder，回到原終端按 `Ctrl+C` 並確認程序退出。若終端已不存在，先檢查完整 command/state，例如 `ps -fp 4623` 及 `ps -p 4623 -o pid,stat,cmd`；PID 4623 只是已回報狀態的例子，操作前必須重新確認。若仍顯示 `python3 record.py` 且 state 是 `D`，這表示它可能卡在不可中斷的 kernel/USB I/O，signal 可能只會 pending；不要反覆送 signal，也不要使用 SIGKILL。先檢查 `dmesg` 的 USB/ALSA 錯誤、確認裝置連線並等待 I/O 恢復。若重新確認同一個精確 PID/command 仍是本專案的 `python3 record.py`、state 已是可中斷狀態（例如 `Sl`），且該 PID 仍持有 `/dev/snd/pcmC*`，才可對該 PID 單獨送 `kill -TERM <PID>`，然後再次用 `ps -fp <PID>` 和 `fuser -v /dev/snd/pcmC*` 確認退出及裝置釋放；PID 或 command/state 改變時不可照抄舊 PID。若裝置/核心仍無法恢復，只有在確認安全後才考慮重新啟動 Pi。
- 當沒有 voice/wake 程式執行時，可用 `arecord` 單獨測試（以下 card/device 只適用於已確認的該 Pi，請按 `arecord -l` 更新）：

  ```bash
  arecord -D plughw:3,0 -f S16_LE -r 48000 -c 1 -d 5 /tmp/mic-test.wav
  ```

  若 PortAudio/ALSA 回報 `Device or resource busy`，或顯示沒有 free subdevice，先查 `/dev/snd/pcmC*` 的 PID 和完整 command；檢查 service 的 control/seq 節點時不要誤認為 capture owner。多個 capture loop、桌面錄音軟體或 `arecord` 都可能競爭同一裝置。裝置拔除或 callback 停止時程式會重掃並退避重試；若程序 state 為 `D`，重複啟停/送 signal 不能解除核心 I/O 等待。

裸的兩腳麥克風不能直接接 GPIO，需使用麥克風前級與 ADC、USB 音效卡或 USB 麥克風。使用安靜環境、將麥克風靠近說話者並避免喇叭正對麥克風，可改善通用 ASR 的辨識率。

## 執行流程與限制

- `./run.sh text` 執行文字模式，不會載入錄音/喚醒 Python 套件。
- `./run.sh voice` 使用專案 `.venv` 執行 `record.py`，沿用音量觸發與 `test.wav` 行為。
- `./run.sh wake` 使用專案 `.venv` 與 Vosk 本機偵測「嘿，名字」；若模型不存在，會明確提示下載方式。
- 喚醒詞判斷完全本機；喚醒後的指令錄音才傳至 Groq Whisper，辨識文字再交由 Groq LLM。
- Linux TTS 使用 `espeak-ng` 的 `cmn` 語音，產生 WAV 後透過 ALSA `aplay` 播放，失敗時嘗試 `ffplay`。
- 對話歷史與地圖設定保存在 `robot_memory.json` 和 `robot_config.json`。
- `NavigationBridge` 是模擬介面；導航目前只是 mock，不會連接 Arduino、實體馬達或執行真實導航。

若 API 回傳 HTTP 429，代表 Groq 額度或速率限制；稍等後再試。

### Groq 標頭與 TTS 播放問題

- 若喚醒後停在「指令錄音完成，交由既有語音流程處理」，喚醒程式正在等待 C++ 單次流程。終端接著應出現 Whisper 階段訊息；若請求失敗，會顯示連線錯誤或 HTTP 狀態。Groq 回應讀取逾時為 60 秒、上傳寫入逾時為 30 秒；請確認 Pi 可連到 `api.groq.com`，並檢查 `robot.env` 的金鑰是否有效。錯誤訊息不會輸出金鑰。
- 若 `./run.sh text` 只顯示 shell 的「文字測試模式」提示，沒有 C++ 的 `[SYSTEM]` 與 `你>`，請看最後一行 `[STARTUP]` 或 `[NAV]` 進度。停在讀取目的地清單時，確認輸出的 host:port 與 `robot.env` 相同，並從同一台 Pi 測試 `GET /destinations`；停在「開始載入對話歷史」時，代表程式尚未進入輸入迴圈。
- 若看到 `聊天請求連線失敗: Invalid headers`，檢查 `robot.env` 的 `GROQ_API_KEY` 是否為一行、沒有內嵌空白/換行，並確認只貼入金鑰本身；範例中的雙引號是 shell 設定語法，不是金鑰內容。程式會移除金鑰前後空白，並在含有內嵌空白或控制字元時明確停止，不會列印金鑰。不要把 key 貼到終端輸出或聊天訊息。
- 若 `aplay` 回報 `audio open error`（例如 `Unknown error 524`），這是 ALSA 輸出裝置開啟失敗，與 Groq 標頭錯誤分開處理。先用 `aplay -l` 和 `aplay -L` 列出可用輸出，再單獨合成/播放測試音：

  ```bash
  espeak-ng -v cmn -w /tmp/robot-test.wav "測試播放"
  aplay -l
  aplay -L
  aplay -D default /tmp/robot-test.wav
  ```

  若 `default` 也無法播放，從 `aplay -L` 選擇適用的 ALSA 裝置，先用 `aplay -D <裝置名稱> /tmp/robot-test.wav` 測試（將 `<裝置名稱>` 換成清單中的實際名稱，不要輸入尖括號）。確認可播放後，將同一裝置名稱設為 `robot.env` 的 `ROBOT_OUTPUT_DEVICE`。留空時使用 ALSA 系統預設。程式先試 `aplay`，失敗時再試 `ffplay`；兩者都失敗時，確認喇叭/音效卡已連接、輸出裝置存在，且沒有其他程式獨佔裝置。
