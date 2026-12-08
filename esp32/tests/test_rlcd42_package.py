# SPDX-License-Identifier: Apache-2.0
"""Artifact packaging uses IDF offsets and refuses credentials/escaping paths."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
import rlcd42_package as package_tool
sys.path.pop(0)


class PackageTests(unittest.TestCase):
    def fixture(self, root):
        build = root / 'build'
        build.mkdir()
        (build / 'sdkconfig').write_text('CONFIG_GADGET_SDK_TOKEN=""\n')
        (build / 'app.bin').write_bytes(b'firmware-test-fixture')
        (build / 'flasher_args.json').write_text(json.dumps({
            'flash_files': {'0x20000': 'app.bin'},
            'flash_settings': {'flash_size': 'keep', 'flash_mode': 'dio', 'flash_freq': '80m'}
        }))
        (root / 'devices').mkdir()
        (root / 'devices/waveshare-s3-rlcd-42.md').write_text('guide')
        (root / 'tools').mkdir()
        (root / 'tools/rlcd42.py').write_text('# token helper')
        return build

    def test_preserves_offset_and_hash_without_packaging_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = self.fixture(root)
            with patch.object(package_tool, 'ROOT', root), \
                 patch.object(package_tool, 'build_dir', return_value=build), \
                 patch.object(package_tool, 'validate_image'):
                out = package_tool.package('muse')
            with zipfile.ZipFile(out) as z:
                self.assertIsNone(z.testzip())
                self.assertNotIn('sdkconfig', z.namelist())
                manifest = json.loads(z.read('firmware.json'))
                self.assertEqual(manifest['files'][0]['offset'], '0x20000')
                self.assertIn(b'0x20000 "app.bin"', z.read('FLASH-WINDOWS.txt'))
                self.assertEqual(len(manifest['files'][0]['sha256']), 64)

    def test_refuses_embedded_token(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = self.fixture(root)
            (build / 'sdkconfig').write_text('CONFIG_GADGET_SDK_TOKEN="test-not-a-real-token"\n')
            with patch.object(package_tool, 'ROOT', root), \
                 patch.object(package_tool, 'build_dir', return_value=build), \
                 patch.object(package_tool, 'validate_image'):
                with self.assertRaisesRegex(RuntimeError, 'token'):
                    package_tool.package('muse')

    def test_refuses_outside_build_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build = self.fixture(root)
            args = json.loads((build / 'flasher_args.json').read_text())
            args['flash_files'] = {'0x20000': '../tools/rlcd42.py'}
            (build / 'flasher_args.json').write_text(json.dumps(args))
            with patch.object(package_tool, 'ROOT', root), \
                 patch.object(package_tool, 'build_dir', return_value=build), \
                 patch.object(package_tool, 'validate_image'):
                with self.assertRaisesRegex(RuntimeError, 'outside'):
                    package_tool.package('muse')
