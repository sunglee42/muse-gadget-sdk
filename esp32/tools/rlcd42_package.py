#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Package an already built, token-free RLCD image, retaining IDF flash offsets."""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path
import zipfile

from rlcd42 import ROOT, build_dir, validate_image


def package():
    validate_image()
    build = build_dir().resolve()
    config = (build / 'sdkconfig').read_text(encoding='utf-8')
    token = next((line.split('=', 1)[1].strip() for line in config.splitlines()
                  if line.startswith('CONFIG_GADGET_SDK_TOKEN=')), '""')
    if token != '""':
        raise RuntimeError('Refusing to package firmware containing an SDK token.')
    args = json.loads((build / 'flasher_args.json').read_text(encoding='utf-8'))
    files = args['flash_files']
    if not files:
        raise RuntimeError('The build has no flash files.')
    settings = args['flash_settings']
    if settings['flash_size'] not in ('keep', '16MB'):
        raise RuntimeError('Expected a 16 MB flash image.')
    payload = {}
    manifest = {'board': 'ESP32-S3-RLCD-4.2', 'stage': 'voice', 'chip': 'esp32s3', 'files': []}
    offsets = []
    for address, relative in sorted(files.items(), key=lambda item: int(item[0], 0)):
        source = (build / relative).resolve()
        if not source.is_relative_to(build) or not source.is_file():
            raise RuntimeError('Flash input is missing or outside the build directory.')
        data = source.read_bytes()
        offset = int(address, 0)
        if offset < 0 or offset + len(data) > 16 * 1024 * 1024:
            raise RuntimeError('Flash input is outside the 16 MB chip.')
        if offsets and offset < offsets[-1][1]:
            raise RuntimeError('Overlapping flash inputs.')
        offsets.append((offset, offset + len(data)))
        name = source.relative_to(build).as_posix()
        payload[name] = data
        manifest['files'].append({'offset': hex(offset), 'path': name,
                                  'sha256': hashlib.sha256(data).hexdigest()})
    command = ['python', '-m', 'esptool', '--chip', 'esp32s3', '--port', 'COM5',
               'write-flash', '--flash-mode', settings['flash_mode'],
               '--flash-freq', settings['flash_freq'], '--flash-size', settings['flash_size']]
    for file in manifest['files']:
        command.extend([file['offset'], '"' + file['path'] + '"'])
    instructions = f'''RLCD-4.2 firmware

Windows: extract this whole ZIP and open a terminal in the extracted folder.
Install Python 3, then run:
  python -m pip install "esptool>=5,<6" pyserial

Replace COM5 with the board's actual Windows COM port. Close other monitors.
Back up the original firmware FIRST. Use a new filename for every backup:
  python -m esptool --chip esp32s3 --port COM5 read-flash 0 0x1000000 original-backup.bin
Do not continue if backup fails. Keep this file private; it can contain credentials.

Flash (do not erase-flash first):
  {' '.join(command)}

Voice firmware: pair as usual. Turn the speaker on under Sound.
Tap KEY for a live voice call, tap again to hang up. Hold KEY to send a voice note.
Enable Sound > Wake word, then say Hey Muse and wait for the call to connect before speaking.
Live calls need Muse server support. When calls are not ready, wake starts a voice note.
For first-time pairing, run: python rlcd42.py set-token --port COM5
'''
    if 'CONFIG_MUSE_GADGET_BLE_SMP=y' in config.splitlines():
        app = build / 'muse-gadget.bin'
        ota = app.with_suffix('.mcuboot.bin')
        subprocess.run([sys.executable, str(ROOT / 'tools/muse/mcuboot_wrap.py'),
                        str(app), str(ota)], check=True)
        payload['rlcd42-extra.mcuboot.bin'] = ota.read_bytes()
        for name in ('ble-ota.html', 'ble-ota.mjs'):
            payload[name] = (ROOT.parent / 'web-flasher' / name).read_bytes()
        instructions += """
BLE updates: serve this folder with:
  python -m http.server 8000 --bind 127.0.0.1
Open http://localhost:8000/ble-ota.html in Chrome or Edge and choose rlcd42-extra.mcuboot.bin.
The device must already be running RLCD42 Extra firmware with BLE updates enabled.
"""
    payload['FLASH-WINDOWS.txt'] = instructions.encode('utf-8')
    payload['firmware.json'] = json.dumps(manifest, indent=2).encode('utf-8')
    payload['Windows-README.md'] = (ROOT / 'devices/waveshare-s3-rlcd-42.md').read_bytes()
    payload['rlcd42.py'] = (ROOT / 'tools/rlcd42.py').read_bytes()
    out_dir = ROOT / 'rlcd-dist'
    out_dir.mkdir(exist_ok=True)
    dest = out_dir / 'rlcd42-extra.zip'
    with zipfile.ZipFile(dest, 'w', zipfile.ZIP_DEFLATED) as archive:
        for name, data in payload.items():
            archive.writestr(name, data)
    print(dest)
    return dest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    package()
