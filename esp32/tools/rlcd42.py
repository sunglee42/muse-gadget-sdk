#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cross-platform RLCD build/flash helper; run in the ESP-IDF 6.0.3 terminal."""
import argparse
import datetime
import getpass
import os
from pathlib import Path
import re
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
PROFILE = 'waveshare-s3-rlcd42-extra'


def build_dir():
    return ROOT / ('build-muse-' + PROFILE)


def idf_command():
    idf = Path(os.environ.get('IDF_PATH', '')) / 'tools' / 'idf.py'
    if not idf.is_file():
        raise RuntimeError('Open an ESP-IDF v6.0.3 terminal first (IDF_PATH is missing).')
    version = subprocess.check_output([sys.executable, str(idf), '--version'], text=True)
    if not re.search(r'\bv6\.0\.3(?:\s|$)', version):
        raise RuntimeError('This SDK requires ESP-IDF v6.0.3; found ' + version.strip())
    build = build_dir()
    return [sys.executable, str(idf), '-B', str(build), '-DIDF_TARGET=esp32s3',
            '-DSDKCONFIG=' + str(build / 'sdkconfig')]


def run(cmd):
    subprocess.run(cmd, cwd=ROOT, check=True)


def validate_image():
    build = build_dir()
    config = build / 'sdkconfig'
    if not config.is_file() or not (build / 'muse-gadget.bin').is_file():
        raise RuntimeError('No built image. Build the firmware successfully first.')
    text = config.read_text(encoding='utf-8')
    required = ['CONFIG_IDF_TARGET="esp32s3"',
                'CONFIG_MUSE_RLCD42_EXTRA=y',
                'CONFIG_ESPTOOLPY_FLASHSIZE="16MB"']
    if any(line not in text.splitlines() for line in required):
        raise RuntimeError('The build is not the RLCD-4.2 16 MB S3 profile.')
    if not all(option in text.splitlines() for option in (
            'CONFIG_MUSE_WAKEWORD_ENABLE=y', 'CONFIG_MUSE_REALTIME_VOICE=y')):
        raise RuntimeError('The voice build must enable wake word and realtime calls.')


def backup(port):
    dest = ROOT / 'rlcd-backups'
    dest.mkdir(mode=0o700, exist_ok=True)
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S-%f')
    path = dest / ('rlcd-' + stamp + '.bin')
    # Restrict permissions on POSIX. On Windows, keep this directory private.
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    os.close(fd)
    run([sys.executable, '-m', 'esptool', '--chip', 'esp32s3', '--port', port,
         'read-flash', '0', '0x1000000', str(path)])
    if path.stat().st_size != 16 * 1024 * 1024:
        raise RuntimeError('Backup has the wrong size. Flashing is stopped.')
    print('Backup saved:', path)
    return path


def set_token(port):
    import serial
    token = getpass.getpass('Muse SDK token (hidden; stays on your computer/device): ').strip()
    if not re.fullmatch(r'mgst_[A-Za-z0-9_-]{42}[AEIMQUYcgkosw048]', token):
        raise RuntimeError('Expected an mgst_ token without spaces.')
    # Set control lines before opening so native USB is not reset into ROM.
    conn = serial.Serial()
    conn.port, conn.baudrate, conn.timeout = port, 115200, 0.5
    conn.dtr = False
    conn.rts = False
    conn.open()
    try:
        time.sleep(0.5)
        conn.reset_input_buffer()
        conn.write(('>sdk_token=' + token + '\n').encode('ascii'))
        token = ''
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            line = conn.readline()
            if b'@sdk_token ok' in line:
                print('Token stored. The device will restart; pair it in the Muse app.')
                return
        raise RuntimeError('No token acknowledgement. Check the port and use the Muse application image.')
    finally:
        conn.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['build', 'flash', 'backup', 'monitor', 'set-token'])
    parser.add_argument('--port', help='Windows COM port, e.g. COM5')
    args = parser.parse_args()
    if args.action != 'build' and not args.port:
        parser.error('--port is required')
    if args.action == 'set-token':
        set_token(args.port)
    elif args.action == 'backup':
        backup(args.port)
    else:
        cmd = idf_command()
        if args.action == 'build':
            overlays = ['sdkconfig.defaults', 'devices/sdkconfig.muse',
                        'devices/sdkconfig.muse-' + PROFILE, 'devices/sdkconfig.muse-wakeword']
            run(cmd + ['-DSDKCONFIG_DEFAULTS=' + ';'.join(overlays), 'build'])
        elif args.action == 'flash':
            validate_image()
            backup(args.port)  # Abort on a failed backup; never erase-flash first.
            run(cmd + ['-p', args.port, 'flash'])
        elif args.action == 'monitor':
            run(cmd + ['-p', args.port, 'monitor'])


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError) as exc:
        print('Error:', exc, file=sys.stderr)
        sys.exit(1)
