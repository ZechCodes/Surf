#!/usr/bin/env python3
"""Check Surf patches against a different upstream revision without touching src."""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import urllib.request
ROOT = Path(__file__).resolve().parents[1]
PIN = json.loads((ROOT/'build/upstream.json').read_text())
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('revision', help='Upstream tag or full SHA to rehearse')
parser.add_argument('--output', type=Path, default=ROOT/'.local/logs/update-rehearsal.json')
args = parser.parse_args()
if not re.fullmatch(r'[0-9a-f]{40}|[0-9]+(?:\.[0-9]+){3}', args.revision):
    parser.error('Use a full SHA or Chromium version tag')
base = 'https://chromium.googlesource.com/chromium/src/+/'
metadata_url = base + args.revision + '?format=JSON'
metadata = json.loads(urllib.request.urlopen(metadata_url, timeout=60).read()[5:])
revision = metadata['commit']
if revision == PIN['revision']:
    parser.error('Rehearsal must use a distinct upstream revision')
patches = sorted((ROOT/'patches/chromium').glob('*.patch'))
files = sorted({line[6:] for p in patches for line in p.read_text().splitlines() if line.startswith('+++ b/')})
report = {'time_utc': datetime.now(timezone.utc).isoformat(), 'current_pin': PIN,
          'candidate_revision': revision, 'candidate_ref': args.revision,
          'candidate_metadata_url': metadata_url, 'scope': 'patch application only; no candidate build or DEPS sync',
          'source_files': {}, 'patches': []}
with tempfile.TemporaryDirectory(prefix='surf-update-') as temp:
    subprocess.run(['git','init','-q',temp],check=True)
    def retrieve(name):
        url = base + revision + '/' + name + '?format=TEXT'
        data = base64.b64decode(urllib.request.urlopen(url, timeout=60).read(), validate=True)
        path = Path(temp)/name; path.parent.mkdir(parents=True,exist_ok=True); path.write_bytes(data)
        return name, {'url':url,'sha256':hashlib.sha256(data).hexdigest()}
    report['source_files'] = dict(ThreadPoolExecutor(4).map(retrieve,files))
    for patch in patches:
        result = subprocess.run(['git','apply','--check',str(patch)],cwd=temp,capture_output=True,text=True)
        report['patches'].append({'name':patch.name,'sha256':hashlib.sha256(patch.read_bytes()).hexdigest(),
                                 'clean_apply':result.returncode==0,'diagnostic':result.stderr})
        if result.returncode: break
        subprocess.run(['git','apply',str(patch)],cwd=temp,check=True)
report['passed'] = len(report['patches'])==len(patches) and all(p['clean_apply'] for p in report['patches'])
args.output.parent.mkdir(parents=True,exist_ok=True)
args.output.write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
raise SystemExit(0 if report['passed'] else 1)
