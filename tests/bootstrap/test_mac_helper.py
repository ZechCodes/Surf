#!/usr/bin/env python3
"""The Mac auth-helper guard in scripts/surf.py, with lipo/otool replaced."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
spec = importlib.util.spec_from_file_location('surf_mac_helper', ROOT / 'scripts/surf.py')
surf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(surf)

SYSTEM = ('/x/surf-auth-service:\n'
          '\t/usr/lib/libcurl.4.dylib (compatibility version 7.0.0)\n'
          '\t/System/Library/Frameworks/Security.framework/Versions/A/Security (x)\n'
          '\t/usr/lib/libc++.1.dylib (compatibility version 1.0.0)\n')


def tools(archs, otool):
    def run(cmd, **_):
        out = archs if cmd[0] == 'lipo' else otool
        return subprocess.CompletedProcess(cmd, 0, stdout=out)
    return patch.object(surf.subprocess, 'run', side_effect=run)


class MacHelperGuard(unittest.TestCase):
    def test_system_only_single_arch_passes(self):
        with tools('arm64\n', SYSTEM):
            surf.mac_helper_link_check('/x/surf-auth-service', 'arm64')

    def test_homebrew_dylib_rejected(self):
        brew = SYSTEM + '\t/opt/homebrew/opt/openssl@3/lib/libcrypto.3.dylib (x)\n'
        with tools('arm64\n', brew), self.assertRaisesRegex(SystemExit, 'non-system.*libcrypto'):
            surf.mac_helper_link_check('/x/surf-auth-service', 'arm64')

    def test_rpath_dylib_rejected(self):
        with tools('arm64\n', SYSTEM + '\t@rpath/libcurl.dylib (x)\n'), \
                self.assertRaisesRegex(SystemExit, 'non-system'):
            surf.mac_helper_link_check('/x/surf-auth-service', 'arm64')

    def test_wrong_or_universal_arch_rejected(self):
        for archs in ('x86_64\n', 'x86_64 arm64\n'):
            with tools(archs, SYSTEM), self.assertRaisesRegex(SystemExit, 'arm64-only'):
                surf.mac_helper_link_check('/x/surf-auth-service', 'arm64')

    def test_every_buildable_target_places_the_helper(self):
        self.assertEqual(surf.HELPER_RUNTIME_PATH['linux-x64'], 'surf-auth-service')
        for target in ('mac-arm64', 'mac-x64'):
            self.assertEqual(surf.HELPER_RUNTIME_PATH[target],
                             'Surf.app/Contents/MacOS/surf-auth-service')


if __name__ == '__main__':
    unittest.main()
