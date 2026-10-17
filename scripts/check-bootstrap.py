#!/usr/bin/env python3
"""Validate the real branding patch against minimal pinned source files."""
import base64
import json
from pathlib import Path
import subprocess
import tempfile
import urllib.request
ROOT = Path(__file__).resolve().parents[1]
PIN = json.loads((ROOT / 'build/upstream.json').read_text())
patch = ROOT / 'patches/chromium/0001-surf-identity.patch'
files = [line[6:] for line in patch.read_text().splitlines() if line.startswith('+++ b/')]
with tempfile.TemporaryDirectory(prefix='surf-patch-check-') as d:
    dest = Path(d)
    subprocess.run(['git', 'init', '-q', d], check=True)
    for name in files:
        url = f"https://chromium.googlesource.com/chromium/src/+/{PIN['revision']}/{name}?format=TEXT"
        data = base64.b64decode(urllib.request.urlopen(url, timeout=60).read(), validate=True)
        p = dest / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    subprocess.run(['git', 'apply', '--check', str(patch)], cwd=d, check=True)
    subprocess.run(['git', 'apply', str(patch)], cwd=d, check=True)
    assert 'PRODUCT_FULLNAME=Surf\n' in (dest/files[0]).read_text()
    assert 'data_dir_basename = "surf";' in (dest/'chrome/common/chrome_paths_linux.cc').read_text()
    assert 'product_dir_name = "Surf";' in (dest/'chrome/common/chrome_paths_mac.mm').read_text()
    subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)], cwd=d, check=True)
print('PASS: pinned upstream patch application, Surf identities, and reversibility')
