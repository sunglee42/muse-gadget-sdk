# SPDX-License-Identifier: Apache-2.0
"""Fail-closed checks for the Windows flashing helper (never touch a port)."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location('rlcd42', Path(__file__).resolve().parents[1] / 'tools/rlcd42.py')
tool = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tool)


class FlashGuard(unittest.TestCase):
    def test_rejects_another_board_and_wrong_stage(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(tool, 'ROOT', root):
                build = tool.build_dir('muse')
                build.mkdir()
                (build / 'muse-gadget.bin').write_bytes(b'test')
                config = build / 'sdkconfig'
                config.write_text('CONFIG_IDF_TARGET="esp32c5"\n')
                with self.assertRaises(RuntimeError):
                    tool.validate_image('muse')
                config.write_text('CONFIG_IDF_TARGET="esp32s3"\n'
                                  'CONFIG_MUSE_BOARD_WAVESHARE_S3_RLCD_42=y\n'
                                  'CONFIG_ESPTOOLPY_FLASHSIZE="16MB"\n'
                                  'CONFIG_MUSE_RLCD_SELFTEST=y\n')
                with self.assertRaises(RuntimeError):
                    tool.validate_image('muse')

    def test_failed_backup_never_flashes(self):
        with patch.object(sys, 'argv', ['rlcd42.py', 'flash', '--port', 'COM5']), \
             patch.object(tool, 'idf_command', return_value=['idf.py']), \
             patch.object(tool, 'validate_image'), \
             patch.object(tool, 'backup', side_effect=RuntimeError('backup failed')), \
             patch.object(tool, 'run') as run:
            with self.assertRaises(RuntimeError):
                tool.main()
            run.assert_not_called()

    def test_failed_build_propagates(self):
        with patch.object(sys, 'argv', ['rlcd42.py', 'build']), \
             patch.object(tool, 'idf_command', return_value=['idf.py']), \
             patch.object(tool, 'run', side_effect=subprocess.CalledProcessError(1, ['idf.py'])):
            with self.assertRaises(subprocess.CalledProcessError):
                tool.main()

    def test_partial_backup_is_not_accepted(self):
        with tempfile.TemporaryDirectory() as tmp, \
             patch.object(tool, 'ROOT', Path(tmp)), patch.object(tool, 'run'):
            with self.assertRaisesRegex(RuntimeError, 'wrong size'):
                tool.backup('COM5')
