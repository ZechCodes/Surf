#!/usr/bin/env python3
"""Archive a successful developer build using GN's runtime dependency graph."""
import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]

def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()

def collect(out, paths):
    selected = {}
    def add(path):
        # GN paths are relative to the output. Never archive outside it.
        relative = path.relative_to(out)
        if '..' in relative.parts or path.resolve().is_relative_to(out) is False:
            raise ValueError(f'Runtime dependency escapes output: {path}')
        if relative.as_posix() in selected:
            return
        if path.is_symlink():
            target = os.readlink(path)
            if os.path.isabs(target):
                raise ValueError(f'Nonportable absolute runtime symlink: {path}')
            selected[relative.as_posix()] = {'type':'symlink', 'target':target}
            add(path.resolve())
        elif path.is_dir():
            for child in sorted(path.iterdir()):
                add(child)
        elif path.is_file():
            selected[relative.as_posix()] = {
                'type':'file', 'bytes':path.stat().st_size, 'sha256':digest(path)}
        else:
            raise FileNotFoundError(f'Missing runtime dependency: {path}')
    for name in sorted(set(paths)):
        if Path(name).is_absolute():
            raise ValueError(f'Absolute runtime dependency: {name}')
        add(out / name)
    return dict(sorted(selected.items()))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target', choices=['linux-x64'], required=True,
                        help='macOS packaging awaits native validation')
    args = parser.parse_args()
    src = ROOT/'.local/chromium/src'
    out = (src/'out'/('Surf-'+args.target)).resolve()
    provenance_path = out/'surf-provenance.json'
    provenance = json.loads(provenance_path.read_text())
    if provenance['target'] != args.target or digest(out/'chrome') != provenance['binary_sha256']:
        raise SystemExit('Build provenance does not match the binary to package.')
    raw = subprocess.check_output([str(src/'buildtools/linux64/gn'), 'desc', str(out),
        '//chrome:chrome', 'runtime_deps', '--format=json'], cwd=src, text=True)
    deps = json.loads(raw)['//chrome:chrome']['runtime_deps']
    files = collect(out, deps)
    manifest = {'target':args.target, 'source_revision':provenance['pin']['revision'],
        'overlay_commit':provenance['overlay_commit'], 'scope':'unsigned component developer build',
        'files':files, 'total_file_bytes':sum(f.get('bytes',0) for f in files.values())}
    artifacts = ROOT/'.local/artifacts'; artifacts.mkdir(parents=True, exist_ok=True)
    name = f"surf-{args.target}-{provenance['pin']['version']}-{provenance['overlay_commit'][:12]}"
    archive = artifacts/(name+'.tar.gz'); temporary = artifacts/(name+'.tar.gz.tmp')
    def normalize(info):
        info.uid = info.gid = info.mtime = 0
        info.uname = info.gname = ''
        return info
    def add_bytes(tar, name, data, mode=0o644):
        info = tarfile.TarInfo(name); info.size = len(data); info.mode = mode
        tar.addfile(normalize(info), io.BytesIO(data))
    with temporary.open('wb') as stream, gzip.GzipFile(filename='', mode='wb',
            fileobj=stream, compresslevel=1, mtime=0) as compressed, tarfile.open(
            fileobj=compressed, mode='w|') as tar:
        for relative in files:
            tar.add(out/relative, arcname=relative, recursive=False, filter=normalize)
        add_bytes(tar, 'surf-runtime-manifest.json', (json.dumps(manifest,indent=2)+'\n').encode())
        add_bytes(tar, 'surf-provenance.json', provenance_path.read_bytes())
        add_bytes(tar, 'surf', b'#!/bin/sh\nexec "$(dirname "$0")/chrome" "$@"\n', 0o755)
        add_bytes(tar, 'SURF-DEVELOPMENT-BUILD.txt',
            b'Unsigned Surf developer build. Keep this directory intact and run ./surf.\n'
            b'Uses a separate Surf profile. Do not disable the sandbox.\n'
            b'Not a signed release; macOS and release distribution gates remain separate.\n')
    temporary.replace(archive)
    archive_hash = digest(archive)
    report = {'archive':str(archive), 'sha256':archive_hash, 'archive_bytes':archive.stat().st_size,
              'runtime_files':len(files), 'runtime_bytes':manifest['total_file_bytes'],
              'source_revision':manifest['source_revision'], 'overlay_commit':manifest['overlay_commit']}
    (artifacts/(name+'.sha256')).write_text(f'{archive_hash}  {archive.name}\n')
    (artifacts/(name+'.json')).write_text(json.dumps(report,indent=2)+'\n')
    (out/'surf-runtime-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    print(json.dumps(report,indent=2))

if __name__ == '__main__':
    main()
