"""Runtime snapshots shared by build completion and packaging (no standalone capture)."""
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import tempfile

SCHEMA = 2
RESERVED = {'surf-provenance.json', 'surf-runtime-manifest.json', 'surf',
            'SURF-DEVELOPMENT-BUILD.txt', '.surf-build.lock'}


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def atomic_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        try:
            stream.write((json.dumps(value, indent=2) + '\n').encode())
            stream.flush()
            os.fsync(stream.fileno())
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)


@contextmanager
def output_lock(out):
    # Both supported hosts have flock. Lock file stays in place so another process
    # cannot acquire a different inode while this one still owns the lock.
    with (out / '.surf-build.lock').open('a') as stream:
        try:
            fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit('Surf build/package already owns this output directory.')
        yield


def runtime_deps(src, out, target):
    host = 'mac' if target.startswith('mac') else 'linux64'
    raw = subprocess.check_output([str(src / 'buildtools' / host / 'gn'),
        'desc', str(out), '//chrome:chrome', 'runtime_deps', '--format=json'],
        cwd=src, text=True)
    return sorted(set(json.loads(raw)['//chrome:chrome']['runtime_deps']))


def collect(out, paths):
    """Inventory the shipped closure, including parent directories and link targets.

    Modes matter; ownership and timestamps do not (the archive normalizes them).
    Hardlinks are shipped as independent regular files. No special files, escaping
    paths, or paths through symlink parents are accepted.
    """
    out = out.resolve()
    selected = {}

    def add(path, descend=True):
        relative = path.relative_to(out)
        if '..' in relative.parts or not path.resolve().is_relative_to(out):
            raise ValueError(f'Runtime dependency escapes output: {path}')
        if relative == Path('.'):
            raise ValueError('Runtime dependency must not be the entire output directory')
        if relative.parts[0] in RESERVED:
            raise ValueError(f'Runtime collides with package metadata: {relative}')
        key = relative.as_posix()
        if key in selected and not descend:
            return
        if path.parent != out:
            if path.parent.is_symlink():
                raise ValueError(f'Runtime path traverses a symlink directory: {path}')
            add(path.parent, descend=False)
        # A directory previously recorded as a parent must still be expanded if
        # GN also explicitly lists that directory.
        info = path.lstat()
        mode = stat.S_IMODE(info.st_mode)
        if mode & 0o6000:
            raise ValueError(f'Privileged runtime mode is not supported: {path}')
        if stat.S_ISLNK(info.st_mode):
            if key in selected:
                return
            target = os.readlink(path)
            if os.path.isabs(target):
                raise ValueError(f'Nonportable absolute runtime symlink: {path}')
            selected[key] = {'type': 'symlink', 'mode': mode, 'target': target}
            add(path.resolve(strict=True))
        elif stat.S_ISDIR(info.st_mode):
            selected[key] = {'type': 'directory', 'mode': mode}
            if descend:
                for child in sorted(path.iterdir()):
                    add(child)
        elif stat.S_ISREG(info.st_mode):
            if key not in selected:
                selected[key] = {'type': 'file', 'mode': mode,
                                 'bytes': info.st_size, 'sha256': digest(path)}
        else:
            raise ValueError(f'Unsupported runtime file type: {path}')

    for name in sorted(set(paths)):
        if Path(name).is_absolute():
            raise ValueError(f'Absolute runtime dependency: {name}')
        add(out / name)
    return dict(sorted(selected.items()))


def snapshot(src, out, target):
    deps = runtime_deps(src, out, target)
    return {'schema_version': SCHEMA, 'target': target,
            'runtime_deps': deps, 'files': collect(out, deps)}


def verify_snapshot(src, out, target, expected):
    if expected.get('schema_version') != SCHEMA or expected.get('target') != target:
        raise SystemExit('Missing supported build-completion runtime inventory; build again.')
    actual = snapshot(src, out, target)
    if actual != expected:
        changed = sorted(k for k in set(actual['files']) | set(expected['files'])
                         if actual['files'].get(k) != expected['files'].get(k))
        raise SystemExit('Runtime differs from successful build (membership/bytes/metadata): '
                         + ', '.join(changed[:10]) +
                         ('; GN runtime dependency list changed' if actual['runtime_deps'] != expected['runtime_deps'] else ''))
