# Copilot 專案指引

## 專案範圍與技術限制

- 這是 Raspberry Pi/Linux 語音機器人專案，主要使用 C++17、Python 3、CMake 與 Bash；不是前端網站，不新增 HTML、CSS、JavaScript 或 `package.json`。
- 延用現有 CMake、Python venv 與 `requirements.txt`。未經使用者同意，不引入新的框架、套件管理工具或外部服務；確實需要 Python 套件時，更新 `requirements.txt` 和相關安裝文件。
- 喚醒詞以本機 Vosk 辨識。只有喚醒後的指令音訊才會送交 Groq；不可擅自改成持續串流或新增音訊上傳目的地。
- 導航由導航端擁有地圖與目的地清單。遠端模式使用既有 HTTP 協定：`GET /destinations` 和 `POST /tasks`；只可送出清單中已確認的目的地 ID 或協定支援的停止指令，不可自行產生座標、路徑或馬達動作。
- `NavigationBridge` 是本機模擬導航，不代表實體機器人已移動。不可把 mock 接受任務描述成實際抵達或實車控制成功。
- 不要公開或提交 `robot.env`、API 金鑰、`robot_memory.json`、錄音檔、執行輸出、`.venv/`、`build/` 或 `models/`。保留 `.gitignore` 的保護規則；不要在日誌或錯誤訊息中輸出秘密值。

## 程式風格

- 新增或修改註解與文件時使用繁體中文；程式識別字遵循專案既有慣例，不為了統一風格而大量改名。
- C++ 使用 C++17；函式與變數延續既有 `snake_case` 命名，型別依現有命名方式。沿用 RAII、明確錯誤回報及目前的日誌工具。
- Python 遵循 PEP 8：函式與變數用 `snake_case`、類別用 `PascalCase`、常數用大寫 `UPPER_SNAKE_CASE`。
- 錯誤必須明確呈現；避免吞掉例外、靜默回退或回報看似成功的結果。輸入、LLM 回應及導航 API 回覆都要先驗證，再執行或傳送任務。
- 延用現有模組和測試結構；只新增完成需求所需的最小變更，不做無關重構。

## 協作與驗證方式

- 動手修改前，先列出預計變更的檔案及各自用途，等使用者確認後再開始；使用者已明確指定單一檔案及內容時，可直接處理該項目。
- 一次只處理一件事，不順手加入未要求的功能、重構或依賴。
- 依變更範圍執行最小必要的驗證。C++ 建置與測試：

  ```bash
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build --parallel 2
  ctest --test-dir build --output-on-failure
  ```

- Python 語音測試使用專案虛擬環境：

  ```bash
  .venv/bin/python -m unittest discover -s tests -v
  ```

- 語音輸出或清理腳本有變更時，視範圍執行 `bash tests/check_espeak_voice_test.sh` 和 `bash tests/run_robot_cleanup_test.sh`。
- 測試不得擅自啟動麥克風常駐監聽、連接真實導航服務或觸發實體移動。需要硬體或網路驗證時，先向使用者說明步驟與風險；未實際執行時要明確註明。
- 完成後簡要說明修改檔案、行為差異及已執行的驗證；本專案沒有瀏覽器 UI，因此以建置、測試和必要的設備端手動步驟驗證。
