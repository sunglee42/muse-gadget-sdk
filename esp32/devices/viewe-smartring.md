<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# VIEWE SmartRing (experimental)

This profile targets the original VIEWE SmartRing with a 1.75-inch 466×466
CO5300 QSPI AMOLED and CST9217 I²C touch. It uses the ESP32-S3, 16 MB flash,
8 MB octal PSRAM and native USB Serial/JTAG. Select `smartring` for this hardware.
The [SmartRing-Plus](viewe-smartring-plus.md) has a different pin map.

The profile supports the Muse display, touch settings, on-screen pairing
confirmation, microphone input and PCM5100A audio output. Voice notes show
Muse's replies as captions. The DAC also plays audio supplied by the active
voice path or by the USB console's built-in MP3 test (`m`). The board
schematic routes the DAC to stereo line out. Use an amplified speaker or
another line-level input for playback. The DAC does not synthesize speech
for text-only replies.

The PDM microphone uses GPIO48 for clock and GPIO47 for data. The DAC uses
GPIO16 for word select, GPIO17 for data, GPIO18 for bit clock and GPIO15 for
soft mute. The IMU and microSD are outside this port.

The pin map comes from sections 2.2–2.3 of the SmartRing V1.1 specification
and VIEWE's [schematics](https://github.com/VIEWESMART/VIEWE-SMARTRING/tree/main/schematic).
The display's column offset follows the panel address window in the
[SmartRing example](https://github.com/VIEWESMART/VIEWE-SMARTRING/tree/main/examples/esp-idf/lvgl_squareline_port_15_175).

## Build

Activate ESP-IDF v6.0.3 and run from the repository's `esp32` directory.

On Linux or macOS:

```sh
tools/muse/board.sh build smartring
```

In an ESP-IDF PowerShell on Windows:

```powershell
$ringArgs = @(
    '-B', 'build-muse-viewe-smartring',
    '-DIDF_TARGET=esp32s3',
    '-DSDKCONFIG=build-muse-viewe-smartring/sdkconfig',
    '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-viewe-smartring'
)
idf.py @ringArgs build
```

## Hey Muse

The [SmartRing Hey Muse firmware workflow](https://github.com/sunglee42/muse-gadget-sdk/actions/workflows/smartring.yml)
builds on relevant pushes to `SmartRing` and can also be run manually.
Download the `smartring-hey-muse` artifact for the firmware, the original
ESP-IDF `flash_args` and checksums. Keep the extracted directory structure
when flashing with `esptool --chip esp32s3 --port PORT write-flash @flash_args`.
The artifact has no embedded SDK token. After flashing, provision your token
locally over USB with `>sdk_token=YOUR_TOKEN` before pairing.

Build the wake-word variant in its separate build directory:

```sh
MUSE_WAKEWORD=1 tools/muse/board.sh build smartring
```

On Windows, update the PowerShell arguments above before building:

```powershell
$ringArgs[1] = 'build-muse-viewe-smartring-wakeword'
$ringArgs[3] = '-DSDKCONFIG=build-muse-viewe-smartring-wakeword/sdkconfig'
$ringArgs[4] += ';devices/sdkconfig.muse-wakeword'
idf.py @ringArgs build
```

Set the SDK token in this variant's build directory before pairing. After
flashing and pairing, turn on **Settings > Sound > Wake word**. Say
“Hey Muse” and then your message to start a hands-free voice note. Detection
runs on the device. Listening is off by default and uses extra battery
while enabled. The wired console's `wake.on` and `wake.off` commands toggle
listening and report its status.

## First boot and pairing

Save and verify a full 16 MiB factory flash backup before writing the device.
For a build that will pair, open menuconfig for the SmartRing build directory.
Set **ESP32 Device SDK > Muse Gadgets SDK token** in the local build configuration.

On Linux or macOS:

```sh
idf.py -B build-muse-viewe-smartring menuconfig
```

On Windows:

```powershell
idf.py @ringArgs menuconfig
```

On Windows, use the port shown by Device Manager (replace `COM23` if it
changed):

```powershell
idf.py @ringArgs -p COM23 flash monitor
```

The equivalent on Linux/macOS is `tools/muse/board.sh flash smartring`.
Check that the console reports VIEWE SmartRing and PSRAM, then check that
the round UI is centred and taps match their on-screen positions. Enable
community devices in the Muse app and tap **Confirm** on the ring when the
pairing prompt appears.


The boot log reports `Touch I2C probe` for 0x15 and 0x5a. The firmware
tries the CST816S driver at 0x15 as in VIEWE's example, or CST9217 if only
0x5a answers. Check for `Touch ready` and verify the coordinates on the unit.
If touch is unavailable, the UI still starts. Pairing confirmation on the
screen requires working touch.
