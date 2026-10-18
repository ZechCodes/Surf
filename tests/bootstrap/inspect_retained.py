#!/usr/bin/env python3
"""Read-only historical artifact/source observation; never generates build provenance."""
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
import surf
from runtime_integrity import collect, digest, snapshot

os.environ['GIT_OPTIONAL_LOCKS'] = '0'
expected = json.loads((ROOT / 'docs/build/evidence/task-22/preserved-before.json').read_text())
hashes = {p: digest(ROOT / p) for p in expected}
assert hashes == expected, 'Historical artifact or evidence changed'
manifest = json.loads((ROOT / 'docs/build/evidence/linux-x64/surf-runtime-manifest.json').read_text())
results = {}
for relative in ['.local/chromium/src/out/Surf-linux-x64', '.local/artifacts/verified-final-linux-x64']:
    observed = collect(ROOT / relative, manifest['files'])
    for name, entry in manifest['files'].items():
        assert {k: observed[name][k] for k in entry} == entry, name
    results[relative] = {'historical_entries_verified': len(manifest['files']),
                        'observed_entries_with_directories': len(observed)}
current_graph = snapshot(surf.SRC, surf.SRC / 'out/Surf-linux-x64', 'linux-x64')
assert {name for name, entry in current_graph['files'].items() if entry['type'] != 'directory'} == set(manifest['files'])
with contextlib.redirect_stdout(io.StringIO()):
    dependencies = surf.verify_dependencies()
    surf.verify_patched_source()
# No rewrite of the old success marker; package() must reject it as legacy.
import importlib.util
spec = importlib.util.spec_from_file_location('package_runtime', ROOT / 'scripts/package-runtime.py')
pkg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pkg)
try:
    pkg.package(surf.SRC, surf.SRC / 'out/Surf-linux-x64', ROOT / '.local/unused-task22', 'linux-x64')
except SystemExit as error:
    assert 'Legacy provenance' in str(error)
else:
    raise AssertionError('Old provenance was accepted')
assert not (ROOT / '.local/unused-task22').exists()
report = {'scope': 'Read-only historical identity validation, NOT new build certification',
          'preserved_hashes': hashes, 'retained_runtimes': results,
          'current_gn_runtime_deps': len(current_graph['runtime_deps']),
          'gn_membership_matches_historical_manifest': True,
          'git_dependencies_verified': len(dependencies),
          'git_dependency_revisions': dependencies,
          'patched_source_verified': True, 'old_provenance_rejected': True,
          'chromium_diff_sha256': __import__('hashlib').sha256(subprocess.check_output(
              ['git','--no-optional-locks','diff','--binary','HEAD'], cwd=surf.SRC)).hexdigest()}
print(json.dumps(report, indent=2))
