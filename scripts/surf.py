#!/usr/bin/env python3
"""Pinned Chromium acquisition and local Surf development builds (stdlib only)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import time
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / '.local'
CHECKOUT = LOCAL / 'chromium'
SRC = CHECKOUT / 'src'
DEPOT = LOCAL / 'depot_tools'
PIN = json.loads((ROOT / 'build/upstream.json').read_text())
LOGS = LOCAL / 'logs'


def env():
    result = dict(os.environ)
    result.update(PATH=str(DEPOT) + os.pathsep + result['PATH'],
                  DEPOT_TOOLS_UPDATE='0', DEPOT_TOOLS_METRICS='0')
    return result


def run(args, cwd=ROOT, capture=False):
    print('+', ' '.join(map(str, args)), flush=True)
    return subprocess.run(list(map(str, args)), cwd=cwd, env=env(), check=True,
                          text=True, stdout=subprocess.PIPE if capture else None).stdout


def git(*args, cwd=SRC):
    return run(['git', *args], cwd=cwd, capture=True).strip()


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + '\n')


def preflight(_):
    LOCAL.mkdir(exist_ok=True)
    disk = shutil.disk_usage(LOCAL)
    report = {'time_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
              'platform': platform.platform(), 'machine': platform.machine(),
              'cpus': os.cpu_count(), 'free_disk_gib': round(disk.free / 2**30, 2),
              'display': os.environ.get('DISPLAY'),
              'wayland_display': os.environ.get('WAYLAND_DISPLAY'),
              'tools': {x: shutil.which(x) for x in ['git', 'python3', 'node', 'pkg-config', 'xcodebuild']}}
    if Path('/proc/meminfo').exists():
        report['meminfo'] = Path('/proc/meminfo').read_text()
    write_json(LOGS / 'preflight.json', report)
    print(json.dumps(report, indent=2))
    if disk.free < 150 * 2**30:
        raise SystemExit('Need at least 150 GiB free before acquisition; budget 300+ GiB for source and build.')
    if platform.system() not in ['Linux', 'Darwin']:
        raise SystemExit('Only native Linux and macOS build hosts are configured.')


def fetch(_):
    preflight(None)
    if not DEPOT.exists():
        run(['git', 'clone', PIN['depot_tools_repository'], DEPOT])
    if git('status', '--porcelain', cwd=DEPOT):
        raise SystemExit('depot_tools has local changes; preserve them before fetching.')
    run(['git', 'checkout', '--detach', PIN['depot_tools_revision']], cwd=DEPOT)
    run([DEPOT / 'ensure_bootstrap'])
    run([DEPOT / 'python-bin/python3', '--version'])
    CHECKOUT.mkdir(parents=True, exist_ok=True)
    config = "solutions = " + repr([{'name': 'src', 'url': PIN['repository'],
        'managed': False, 'custom_deps': {}, 'custom_vars': {}}]) + '\n'
    config_path = CHECKOUT / '.gclient'
    if config_path.exists() and config_path.read_text() != config:
        raise SystemExit('Existing .gclient differs; inspect it before proceeding.')
    config_path.write_text(config)
    # Refuse to let gclient discard Surf patches or unrelated source modifications.
    if (SRC / '.git').exists() and git('status', '--porcelain', '--untracked-files=no'):
        marker = LOGS / 'fetch.json'
        if (marker.exists() and json.loads(marker.read_text())['pin'] == PIN
                and git('rev-parse', 'HEAD') == PIN['revision']):
            verify_patched_source()
            print('Pinned source/hooks already acquired; only recorded Surf patches are present.')
            return
        raise SystemExit('Source is modified. Reverse only the recorded Surf patches before sync.')
    run([DEPOT / 'gclient', 'sync', '--no-history', '--nohooks', '--revision',
         'src@' + PIN['revision'], '--jobs', '8'], cwd=CHECKOUT)
    if git('rev-parse', 'HEAD') != PIN['revision']:
        raise SystemExit('Source revision does not match pin.')
    run([DEPOT / 'gclient', 'runhooks'], cwd=CHECKOUT)
    (LOGS / 'dependency-revisions.txt').write_text(run([DEPOT / 'gclient', 'revinfo', '--actual'], cwd=CHECKOUT, capture=True))
    write_json(LOGS / 'fetch.json', {'pin': PIN, 'source_head': git('rev-parse', 'HEAD'),
                                   'dependencies': git('status', '--porcelain', '--untracked-files=no'),
                                   'completed_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())})


def patches():
    return sorted((ROOT / 'patches/chromium').glob('*.patch'))


def patch(_):
    if git('rev-parse', 'HEAD') != PIN['revision']:
        raise SystemExit('Unexpected Chromium revision; use update rehearsal for a new revision.')
    for item in patches():
        reversed_check = subprocess.run(['git', 'apply', '--reverse', '--check', str(item)],
                                        cwd=SRC, capture_output=True)
        if reversed_check.returncode == 0:
            print('Already applied:', item.name)
        else:
            run(['git', 'apply', '--check', item], cwd=SRC)
            run(['git', 'apply', item], cwd=SRC)


def verify_patched_source():
    # A temporary Git index represents exactly upstream + our patches. Comparing
    # it to disk detects extra modifications, including edits in patched files.
    run(['git', 'diff', '--cached', '--quiet'], cwd=SRC)
    with tempfile.TemporaryDirectory(prefix='surf-index-') as temp:
        check_env = env() | {'GIT_INDEX_FILE': str(Path(temp) / 'index')}
        index_path = Path(git('rev-parse', '--git-path', 'index'))
        if not index_path.is_absolute():
            index_path = SRC / index_path
        shutil.copyfile(index_path, check_env['GIT_INDEX_FILE'])
        for command in [['git', 'apply', '--cached', *map(str, patches())],
                        ['git', 'diff', '--quiet']]:
            subprocess.run(command, cwd=SRC, env=check_env, check=True)


def build(args):
    if not (LOGS / 'fetch.json').exists():
        raise SystemExit('Run fetch successfully (including hooks) before building.')
    patch(None)
    verify_patched_source()
    if args.target.startswith('mac') != (platform.system() == 'Darwin'):
        raise SystemExit('Build target requires its native host OS.')
    out = SRC / 'out' / ('Surf-' + args.target)
    out.mkdir(parents=True, exist_ok=True)
    gn_args = (ROOT / 'build/config/common.gn').read_text() + (ROOT / f'build/config/{args.target}.gn').read_text()
    (out / 'args.gn').write_text(gn_args)
    run([SRC / 'buildtools' / ('mac' if platform.system() == 'Darwin' else 'linux64') / 'gn',
         'gen', out, '--fail-on-unused-args'], cwd=SRC)
    start = time.monotonic()
    run([DEPOT / 'autoninja', '-C', out, '-j', str(args.jobs), 'chrome'], cwd=SRC)
    provenance = {'pin': PIN, 'overlay_commit': git('rev-parse', 'HEAD', cwd=ROOT),
                  'overlay_dirty': bool(git('status', '--porcelain', cwd=ROOT)),
                  'platform': platform.platform(), 'target': args.target, 'jobs': args.jobs,
                  'elapsed_build_seconds': round(time.monotonic()-start, 2), 'gn_args': gn_args,
                  'patch_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in patches()},
                  'source_diff': git('diff', '--stat'),
                  'completed_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}
    binary = out / ('Surf.app/Contents/MacOS/Surf' if args.target.startswith('mac') else 'chrome')
    provenance['binary'] = str(binary)
    with binary.open('rb') as stream:
        provenance['binary_sha256'] = hashlib.file_digest(stream, 'sha256').hexdigest()
    write_json(out / 'surf-provenance.json', provenance)
    print('Built:', binary)


def status(_):
    for folder in [DEPOT, SRC]:
        if (folder / '.git').exists():
            print(folder, git('rev-parse', 'HEAD', cwd=folder))
    run(['du', '-sh', LOCAL])
    print('Free GiB:', round(shutil.disk_usage(LOCAL).free / 2**30, 2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest='command', required=True)
    for cmd, fn in [('preflight', preflight), ('fetch', fetch), ('patch', patch), ('status', status)]:
        subs.add_parser(cmd).set_defaults(fn=fn)
    p = subs.add_parser('build'); p.set_defaults(fn=build)
    p.add_argument('--target', choices=['linux-x64', 'mac-arm64', 'mac-x64'], required=True)
    p.add_argument('--jobs', type=int, default=min(os.cpu_count() or 4, 16))
    args = parser.parse_args()
    if getattr(args, 'jobs', 1) < 1:
        parser.error('--jobs must be positive')
    args.fn(args)


if __name__ == '__main__':
    main()
