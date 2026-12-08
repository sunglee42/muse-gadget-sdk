# Waveshare ESP32-S3-RLCD-4.2：Muse 第一版與 Windows 測試

使用預先建置的 Windows 韌體包時，先解壓 rlcd42-extra-selftest.zip，在解壓目錄開啟 PowerShell，照 FLASH-WINDOWS.txt 備份並燒錄。確認備份大小為 16,777,216 bytes，保留原廠備份。硬體通過階段 A 後，再解壓 rlcd42-extra-muse.zip 到另一個目錄。第二次備份請使用不同檔名。兩包只需要 Python 與 esptool；下方 ESP-IDF 步驟供自行編譯使用。

上游的 `rlcd42` 板型設定仍可使用。本移植請使用下方 Python 工具，或使用 `tools/muse/board.sh build rlcd42-extra`。

自訂版預設白底深字，回覆字幕放大，選單的 KEY／BOOT 操作提示在上方。
選單內短按 BOOT 移到下一項，長按約半秒回上一層，在主選單長按則回主畫面。
主畫面左上是 KEY 麥克風，右上是 BOOT 選單，左下是連線狀態，右下是電量。
電量百分比依電池電壓估算，供參考。USB 連線狀態只根據 USB 主機連接判斷，
無法確認是否正在充電。電壓無效或無法校準時不顯示百分比。

## 語音通話與喚醒版 rlcd42-extra-voice.zip

將 ZIP 解壓到新資料夾，照 FLASH-WINDOWS.txt 備份及燒錄，保留原廠備份。分區沿用原版，正常更新會保留配對。連上 Wi-Fi 後開啟 Sound 的喇叭並調好音量。

- 短按 KEY 啟動 Muse 語音通話。看到「In a call, press to hang up」後用中文提問，等 Muse 說完再接話。再次按 KEY 可掛斷。通話需要 Muse 服務接受裝置憑證。
- 在 Sound → Wake word 開啟本機偵聽。說「Hey Muse」，等通話接通再提問。通話尚未就緒時，喚醒會沿用語音留言流程。停用 Wake word 即可關閉偵聽。
- 長按 KEY 沿用先前的中文語音留言與字幕回覆。下方第一版的範圍說明適用於 rlcd42-extra-muse.zip。

## 範圍與來源

- Muse SDK 基底：`1ed2f5a2947c51bb40540c769efc6a43d0131081`。
- 原廠範例：`waveshareteam/ESP32-S3-RLCD-4.2`，
  `53d236e9e34da88e90733a863b818aad2f7ced87`。
- ESP-IDF：**v6.0.3**。不要用 Arduino 或 ESPHome 編譯此專案。
- 僅適用無觸控 ESP32-S3-RLCD-4.2／同硬體的保護蓋版；不適用 Touch-RLCD。
- USB 供電、400×300 橫向黑白介面、KEY 按住錄音放開送出、螢幕文字回答。
- 喇叭目前以本機測試音及錄音回放驗證；**沒有新增自動朗讀 Muse 回答的 TTS**。
- 不包含喚醒詞、即時語音通話、AEC、RTC、SD 或溫濕度功能。
- 啟用 Unifont CJK 字型供繁體中文回覆。已通過 4 MB app 分區容量檢查。
- 原廠 TDM 初始化啟用 ES7210 四個 ADC 輸入；此版先取第一聲道，第二聲道不混音。
  收音、極性、音量及螢幕朝向仍須實測。

| 訊號 | GPIO |
|---|---|
| RLCD SCLK / MOSI / CS / DC / RESET | 11 / 12 / 40 / 5 / 41 |
| 共用 I2C SDA / SCL | 13 / 14 |
| I2S MCLK / BCLK / WS | 16 / 9 / 45 |
| I2S DIN（麥克風）/ DOUT（喇叭） | 10 / 8 |
| 喇叭功放 enable | 46 |
| KEY（說話）/ BOOT（選單） | 18 / 0 |

螢幕初始化、像素轉換和 LVGL 顯示沿用 Muse SDK 上游的 RLCD42 驅動。
TDM 音訊設定與 KEY 配置取自 Waveshare 原廠 `07_Audio_Test`。

## 用 BLE 設定 Wi-Fi

在板上透過 BOOT 選單找到並開啟 **Phone setup**。使用 Chrome 或 Edge 開啟
`tools/muse/ble_setup.html`，連上板子，依板上顯示的碼完成藍牙配對（若瀏覽器提示）。
輸入 2.4 GHz Wi-Fi 的名稱與密碼後按 **Join**。設定時窗為 10 分鐘。
這個頁面可加入網路。清除所有網路與改寫 Muse 帳號資料仍須走原有設定流程。

## Windows 準備

1. 安裝 Espressif 官方 **ESP-IDF v6.0.3**，選 ESP32-S3 工具鏈，開啟其
   ESP-IDF 命令提示字元／PowerShell（需能執行 `idf.py --version`）。
2. 將完整專案解壓在短路徑，例如 `C:\esp\muse-gadget-sdk`，切到 `esp32`：

   ```powershell
   cd C:\esp\muse-gadget-sdk\esp32
   idf.py --version
   python tools\rlcd42.py --help
   ```

3. 使用 USB 資料線接板子，在 Windows 裝置管理員確認 COM 埠；以下用
   `COM5` 示範，請替換為實際的埠。關閉其他串列監控程式。
4. 建置需要 GitHub、Python 套件站與 Espressif 官方站：
   `dl.espressif.com`、`components.espressif.com`、`components-file.espressif.com`。
   若下載仍失敗，以錯誤顯示的實際網域檢查代理／防火牆。

以下燒錄命令**會取代原廠韌體**。工具每次燒錄前先讀回 16 MB 到
`esp32/rlcd-backups/`；備份失敗就停止。保留第一次備份，它才是原廠版本。
備份可能含 Wi-Fi 或裝置憑證，不要上傳 GitHub。無須先執行 erase-flash。

## 階段 A：獨立硬體測試，不需要 Muse 帳號

```powershell
python tools\rlcd42.py build --stage selftest
python tools\rlcd42.py flash --stage selftest --port COM5
python tools\rlcd42.py monitor --stage selftest --port COM5
```

輸出目錄：`build-muse-rlcd42-extra-selftest`。
監控按 `Ctrl+]` 離開。離開監控後才執行其他使用 COM 埠的命令。

驗收順序：

1. 啟動日誌能看到 PSRAM、`rlcd42` 的 ST7305 與音訊初始化，無反覆重開機。
2. 畫面應顯示黑字白底 `Muse RLCD audio v2`，可讀、無鏡像／亂碼。
3. 按 **BOOT**，應聽到約半秒 440 Hz 測試音。
4. 按住 **KEY** 說一句話（最長三秒），畫面顯示 `RECORDING`；放開後
   顯示 `PLAYBACK` 並回放。到三秒會自動回放。
5. 記下錄音回放後的 Mic peak，分別比較安靜與說話時的數值。重複三次，檢查是否無聲、失真、音調過高／過低或當機。

測試模式不啟動 Wi-Fi、BLE 或 Muse；不寫入錄音檔，回放後清除 RAM
錄音緩衝區。音訊介面在此診斷模式持續開啟，僅在按住 KEY 時將資料保留
到回放緩衝區。不會將收音傳到網路。

如果這一階段沒通過，先不要進入下一階段。請提供啟動日誌與症狀：
畫面是否正常、BOOT 是否有聲、KEY 回放是無聲還是失真。

## 階段 B：Muse 配對與文字回答

```powershell
python tools\rlcd42.py build --stage muse
python tools\rlcd42.py flash --stage muse --port COM5
```

輸出目錄：`build-muse-rlcd42-extra`。
切換階段時不清除 NVS；已存在的配對／設定會保留。若修改 overlay，先
刪除**對應 build 資料夾**再編譯，避免舊 sdkconfig 蓋掉新設定。
兩種韌體共用 `managed_components`，不要同時編譯。

1. 在 <https://gadgets.muse.ai/settings/sdk-tokens> 取得自己的 SDK token。
   無 token 可以建置、測試硬體，但不能完成 Muse 配對。
2. 關閉串列監控，在本機輸入 token（輸入不顯示，也不寫入原始碼）：

   ```powershell
   python tools\rlcd42.py set-token --port COM5
   ```

   應顯示 `Token stored`，板子隨後重啟。此命令只適用 Muse 版。
3. Muse 手機 App → Settings → Devices → Developer mode → Add Device，
   尋找 `MuseGadget` 開頭的裝置。依 App 與螢幕提示完成配對並設定 2.4 GHz Wi-Fi；
   若要求實體確認，按 BOOT。配對仍依賴帳號與服務端可用性。
4. 回到主畫面，按住 KEY 說話（至少 250 ms），放開送出；等待螢幕顯示回答。
5. 測試一句繁體中文問句，確認回答字型；再測三次連續對話。
6. BOOT 開選單／移到下一項，KEY 選取。不要在開機時按住 BOOT，除非要進入下載模式。
7. 暫停 Wi-Fi 再恢復，確認能重連；拔插 USB，確認配對保存。

這個階段的成功標準是**語音輸入＋文字回答**，不是自動語音回答。
之後要朗讀回答，可另接 TTS 或測試 Muse 的實驗性語音通話。

## 選項：使用 GitHub Actions 建置

推送韌體或建置流程變更到 `ESP32-S3-RLCD-4.2` 分支時，GitHub Actions 會編譯正式的 voice 包。也可從 Actions → **RLCD-4.2 voice firmware** → **Run workflow** 手動啟動。

建置使用 ESP-IDF v6.0.3。成功後從 Artifacts 下載 `rlcd42-extra-voice`，解開後再解壓其中的韌體 ZIP，依 `FLASH-WINDOWS.txt` 備份和燒錄。Muse token 在燒錄後於本機設定。

本機 ESP-IDF 建置成功後，也可自行打包：

```powershell
python tools\rlcd42_package.py --stage selftest
python tools\rlcd42_package.py --stage muse
```

輸出位於 `esp32/rlcd-dist/`。工具會拒絕打包含 SDK token 的 build；因此使用
裝置端 `set-token`，不要將 token 寫進公開的 build。包內不含 sdkconfig 或備份。

## 故障與恢復

- 無 COM 埠：換資料線、USB 埠，檢查裝置管理員。需要時按住 BOOT 再接 USB，
  放開後重試燒錄。原生 USB 重啟後 COM 號可能改變。
- 螢幕全白／全黑：保留串列日誌，先確認是否有 ST7305 初始化錯誤。
- 測試音有聲但回放無聲：優先檢查麥克風聲道／I2S 格式，而非 Muse 帳號。
- 接通 Muse 但無聲回答：此版預期顯示文字，不代表喇叭故障。
- 還原第一次的完整備份（會還原當時全部資料）：

  ```powershell
  python -m esptool --chip esp32s3 --port COM5 write-flash 0 rlcd-backups\你的第一次備份.bin
  ```

## 驗證狀態

- 先前版本已在實機驗證按鍵、測試音、錄音回放及中文語音留言。
- 共用上游顯示驅動後，仍需在實機確認畫面、音訊、即時通話與喚醒。
