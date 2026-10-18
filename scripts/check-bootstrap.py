#!/usr/bin/env python3
"""Validate the real branding patch against minimal pinned source files."""
import base64
import json
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import urllib.request
ROOT = Path(__file__).resolve().parents[1]
PIN = json.loads((ROOT / 'build/upstream.json').read_text())
patches = sorted((ROOT / 'patches/chromium').glob('*.patch'))
files = sorted({line[6:] for patch in patches for line in patch.read_text().splitlines() if line.startswith('+++ b/')})
with tempfile.TemporaryDirectory(prefix='surf-patch-check-') as d:
    dest = Path(d)
    subprocess.run(['git', 'init', '-q', d], check=True)
    for name in files:
        url = f"https://chromium.googlesource.com/chromium/src/+/{PIN['revision']}/{name}?format=TEXT"
        data = base64.b64decode(urllib.request.urlopen(url, timeout=60).read(), validate=True)
        p = dest / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    subprocess.run(['git', 'add', '.'], cwd=d, check=True)
    subprocess.run(['git', '-c', 'user.name=Surf test', '-c', 'user.email=surf-test@localhost',
                    '-c', 'commit.gpgsign=false', 'commit', '-qm', 'Pinned source fixture'], cwd=d, check=True)
    for patch in patches:
        subprocess.run(['git', 'apply', '--check', str(patch)], cwd=d, check=True)
        subprocess.run(['git', 'apply', str(patch)], cwd=d, check=True)
    assert 'PRODUCT_FULLNAME=Surf\n' in (dest/'chrome/app/theme/chromium/BRANDING').read_text()
    assert 'data_dir_basename = "surf";' in (dest/'chrome/common/chrome_paths_linux.cc').read_text()
    assert 'product_dir_name = "Surf";' in (dest/'chrome/common/chrome_paths_mac.mm').read_text()
    assert '<ph name="PAGE_TITLE">$1<ex>Google</ex></ph> - Surf' in (dest/'chrome/app/chromium_strings.grd').read_text()
    for patch in reversed(patches):
        subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)], cwd=d, check=True)
    assert 'return "surf.desktop";' in (dest/'chrome/common/channel_info_posix.cc').read_text()
    spec = importlib.util.spec_from_file_location('surf_build', ROOT/'scripts/surf.py')
    module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    module.SRC = dest
    module.verify_patched_source()
    changed = dest / 'chrome/common/chrome_paths_linux.cc'
    changed.write_text(changed.read_text() + '\n// unrelated local modification\n')
    try:
        module.verify_patched_source()
    except subprocess.CalledProcessError:
        pass
    else:
        raise AssertionError('Source verification accepted unrelated modifications')
print('PASS: pinned upstream patch application, Surf identities, reversibility, and rejection of unrelated source changes')
