#!/usr/bin/env python3
"""Archive only a runtime captured by a successful Surf build (Linux developer)."""
import argparse
import gzip
import io
import json
from pathlib import Path
import shutil
import tarfile
import tempfile

from runtime_integrity import (SCHEMA, collect, digest, output_lock, verify_snapshot)

ROOT = Path(__file__).resolve().parents[1]


def package(src, out, artifacts, target):
    provenance_path = out / 'surf-provenance.json'
    provenance_bytes = provenance_path.read_bytes()
    provenance = json.loads(provenance_bytes)
    if provenance.get('schema_version') != SCHEMA:
        raise SystemExit('Legacy provenance has no build-completion runtime inventory; build again.')
    manifest_path = out / 'surf-runtime-manifest.json'
    manifest_bytes = manifest_path.read_bytes()
    manifest = json.loads(manifest_bytes)
    if (provenance['target'] != target
            or digest(manifest_path) != provenance['runtime_manifest_sha256']
            or digest(out / 'chrome') != provenance['binary_sha256']):
        raise SystemExit('Build provenance does not match the runtime to package.')
    verify_snapshot(src, out, target, manifest)
    files = manifest['files']
    artifacts.mkdir(parents=True, exist_ok=True)
    # Each successful build has a distinct identity even at the same overlay head.
    # Never overwrite an already published archive or any historical sidecar.
    name = (f"surf-{target}-{provenance['pin']['version']}-"
            f"{provenance['overlay_commit'][:12]}-{provenance['build_id']}")
    destinations = [artifacts / (name + ext) for ext in ('.tar.gz', '.sha256', '.json')]
    if any(p.exists() for p in destinations):
        raise SystemExit('Artifact already exists; preserve it instead of overwriting.')
    archive = destinations[0]
    with tempfile.TemporaryDirectory(prefix='.surf-package-', dir=artifacts) as temp:
        stage = Path(temp) / 'runtime'
        stage.mkdir()
        # Snapshot immutable packaging inputs in a private staging directory. Verify
        # the copied bytes and metadata before tar reads them, not just live outputs.
        for relative, entry in files.items():
            source, dest = out / relative, stage / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            if entry['type'] == 'directory':
                dest.mkdir(exist_ok=True)
            elif entry['type'] == 'symlink':
                dest.symlink_to(entry['target'])
            else:
                shutil.copy2(source, dest, follow_symlinks=False)
                if dest.is_symlink() or not dest.is_file():
                    raise SystemExit('Runtime file type changed while staging package.')
        # Apply directory modes after children are copied.
        for relative, entry in reversed(list(files.items())):
            if entry['type'] == 'directory':
                (stage / relative).chmod(entry['mode'])
        if collect(stage, manifest['runtime_deps']) != files:
            raise SystemExit('Runtime changed while staging package.')
        verify_snapshot(src, out, target, manifest)
        if provenance_path.read_bytes() != provenance_bytes or manifest_path.read_bytes() != manifest_bytes:
            raise SystemExit('Build success state changed while packaging.')

        def normalize(info):
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ''
            return info

        def add_bytes(tar, name, data, mode=0o644):
            info = tarfile.TarInfo(name)
            info.size, info.mode = len(data), mode
            tar.addfile(normalize(info), io.BytesIO(data))

        temporary = Path(temp) / 'runtime.tar.gz'
        with temporary.open('wb') as stream, gzip.GzipFile(filename='', mode='wb',
                fileobj=stream, compresslevel=1, mtime=0) as compressed, tarfile.open(
                fileobj=compressed, mode='w|') as tar:
            for relative in files:
                tar.add(stage / relative, arcname=relative, recursive=False, filter=normalize)
            add_bytes(tar, 'surf-runtime-manifest.json', manifest_bytes)
            add_bytes(tar, 'surf-provenance.json', provenance_bytes)
            add_bytes(tar, 'surf', b'#!/bin/sh\nexec "$(dirname "$0")/chrome" "$@"\n', 0o755)
            add_bytes(tar, 'SURF-DEVELOPMENT-BUILD.txt',
                b'Unsigned Surf developer build. Keep this directory intact and run ./surf.\n'
                b'Uses a separate Surf profile. Do not disable the sandbox.\n'
                b'Not a signed release; macOS and release distribution gates remain separate.\n')
        archive_hash = digest(temporary)
        report = {'archive': str(archive), 'sha256': archive_hash,
                  'archive_bytes': temporary.stat().st_size, 'runtime_files': len(files),
                  'runtime_bytes': sum(f.get('bytes', 0) for f in files.values()),
                  'source_revision': provenance['pin']['revision'],
                  'overlay_commit': provenance['overlay_commit'], 'build_id': provenance['build_id'],
                  'runtime_manifest_sha256': provenance['runtime_manifest_sha256']}
        # link() publishes atomically and fails if another packager won the name.
        archive.hardlink_to(temporary)
        with destinations[1].open('x') as stream:
            stream.write(f'{archive_hash}  {archive.name}\n')
        with destinations[2].open('x') as stream:
            stream.write(json.dumps(report, indent=2) + '\n')
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target', choices=['linux-x64'], required=True,
                        help='macOS packaging awaits native validation')
    args = parser.parse_args()
    src = ROOT / '.local/chromium/src'
    out = (src / 'out' / ('Surf-' + args.target)).resolve()
    with output_lock(out):
        report = package(src, out, ROOT / '.local/artifacts', args.target)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
