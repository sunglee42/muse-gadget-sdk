# Waveshare ESP32-S3-RLCD-4.2

[繁體中文建置、燒錄與復原指南](esp32/devices/waveshare-s3-rlcd-42.md)

The `rlcd42-extra` profile runs Muse over Wi-Fi on the non-touch Waveshare ESP32-S3-RLCD-4.2. The phone app is used for initial pairing. It supports the 400 × 300 reflective display, ES8311 speaker, ES7210 microphones and both hardware buttons.
The upstream `rlcd42` profile is also available. Use `rlcd42-extra` or the Python helper below for this port.
The display defaults to a light theme with larger reply text and top-aligned menu hints. The status bar estimates battery percentage from the measured voltage.

Install ESP-IDF **v6.0.3** with ESP32-S3 support. From the ESP-IDF terminal, enter the `esp32` directory and run:

```powershell
python tools/rlcd42.py build --stage selftest
python tools/rlcd42.py flash --stage selftest --port COM5
```

Use your board's actual serial port. The flash helper saves a full 16 MB backup before writing. Keep the original backup private. BOOT plays a tone. Hold KEY to record and release to play it back.

Repeat the commands with `--stage muse` for voice notes and on-screen replies, or `--stage voice` for live calls and wake-word support. On initial setup, run `python tools/rlcd42.py set-token --port COM5` and enter your [Muse SDK token](https://gadgets.muse.ai/settings/sdk-tokens) locally. Pair via **Muse app → Settings → Devices → Developer mode → Add Device** and configure 2.4 GHz Wi-Fi.

On the voice build, tap KEY to start or end a live call. Enable **Sound → Wake word**, say **Hey Muse**, and wait for the call to connect before speaking. When the call path is not ready, wake detection starts a voice note. Hold KEY to send a voice note manually. Live calls depend on Muse service support for the device credentials.

Earlier firmware was verified on hardware for display, buttons, speaker, recording playback and Mandarin voice notes. This revision shares the SDK panel driver and still needs a hardware pass, including live calls and wake detection.
