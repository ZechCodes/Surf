#!/usr/bin/env python3
"""Pinned Chromium acquisition and local Surf development builds (stdlib only)."""
import argparse
import json
import os
from pathlib import Path
import platform
import re
import uuid

import shutil
import subprocess
import time
import tempfile

from runtime_integrity import atomic_json, digest, output_lock, snapshot, SCHEMA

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


def run(args, cwd=None, capture=False):
    cwd = ROOT if cwd is None else cwd
    print('+', ' '.join(map(str, args)), flush=True)
    return subprocess.run(list(map(str, args)), cwd=cwd, env=env(), check=True,
                          text=True, stdout=subprocess.PIPE if capture else None).stdout


def git(*args, cwd=None):
    cwd = SRC if cwd is None else cwd
    return run(['git', *args], cwd=cwd, capture=True).strip()


def write_json(path, value):
    atomic_json(path, value)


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
    # Check already acquired dependencies before sync or its patched-source shortcut.
    if (LOGS / 'fetch.json').exists():
        verify_dependencies()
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
    if (SRC / '.git').exists() and git('status', '--porcelain', '--untracked-files=no', '--ignore-submodules=none'):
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
                                   'dependency_inventory_sha256': digest(LOGS / 'dependency-revisions.txt'),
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
    run(['git', 'diff', '--cached', '--quiet', '--ignore-submodules=none'], cwd=SRC)
    with tempfile.TemporaryDirectory(prefix='surf-index-') as temp:
        check_env = env() | {'GIT_INDEX_FILE': str(Path(temp) / 'index')}
        index_path = Path(git('rev-parse', '--git-path', 'index'))
        if not index_path.is_absolute():
            index_path = SRC / index_path
        shutil.copyfile(index_path, check_env['GIT_INDEX_FILE'])
        for command in [['git', 'apply', '--cached', *map(str, patches())],
                        ['git', 'diff', '--quiet', '--ignore-submodules=none']]:
            subprocess.run(command, cwd=SRC, env=check_env, check=True)


def verify_native_sources():
    """The reviewable native sources must match their recorded Chromium patch."""
    pairs = [(p, SRC / 'surf/native/history' / p.name)
             for p in sorted((ROOT / 'native/history').glob('*')) if p.is_file()]
    glue = ROOT / 'native/auth/chromium'
    pairs += [(p, SRC / p.relative_to(glue)) for p in sorted(glue.rglob('*'))
              if p.is_file()]
    # History sync (#44, patch 0008): the portable client sources and the
    # Chromium service. CMake, README and evidence stay out of Chromium.
    pairs += [(p, SRC / 'surf/native/sync' / p.name)
              for p in sorted((ROOT / 'native/sync').glob('*'))
              if p.is_file() and p.suffix in ('.cc', '.h')]
    sync_glue = ROOT / 'native/sync/chromium'
    pairs += [(p, SRC / p.relative_to(sync_glue))
              for p in sorted(sync_glue.rglob('*')) if p.is_file()]
    for original, patched in pairs:
        if not patched.is_file() or digest(original) != digest(patched):
            raise SystemExit('Native patch/source mismatch: ' + str(original))
    return {str(p.relative_to(ROOT)): digest(p) for p in sorted((ROOT / 'native').rglob('*'))
            if p.is_file()}


# Where the wrapper-built helper lands inside each target's runtime output.
HELPER_RUNTIME_PATH = {'linux-x64': 'surf-auth-service',
                       'mac-arm64': 'Surf.app/Contents/MacOS/surf-auth-service',
                       'mac-x64': 'Surf.app/Contents/MacOS/surf-auth-service'}
MAC_ARCH = {'mac-arm64': 'arm64', 'mac-x64': 'x86_64'}


def mac_helper_link_check(helper, arch):
    """The bundled Mac helper must be single-arch and link only macOS system libraries."""
    archs = subprocess.run(['lipo', '-archs', helper], check=True, text=True,
                           capture_output=True).stdout.split()
    if archs != [arch]:
        raise SystemExit(f'Mac auth helper is not {arch}-only: ' + ' '.join(archs))
    lines = subprocess.run(['otool', '-L', helper], check=True, text=True,
                           capture_output=True).stdout.splitlines()[1:]
    libs = [line.strip().split(' (')[0] for line in lines if line.strip()]
    foreign = [lib for lib in libs
               if not lib.startswith(('/usr/lib/', '/System/Library/'))]
    if foreign:
        raise SystemExit('Mac auth helper links non-system libraries: ' + ', '.join(foreign))


def build_auth_helper(out, target):
    if target == 'linux-x64':
        helper_build = LOCAL / 'native-auth'
        configure = []
    else:
        # OpenSSL >=3.2 links statically (CMakeLists.txt); the default is
        # Homebrew's openssl@3. Nothing from Homebrew may remain a runtime dylib.
        helper_build = LOCAL / ('native-auth-' + target)
        openssl = os.environ.get('OPENSSL_ROOT_DIR') or subprocess.run(
            ['brew', '--prefix', 'openssl@3'], check=True, text=True,
            capture_output=True).stdout.strip()
        configure = ['-DCMAKE_OSX_ARCHITECTURES=' + MAC_ARCH[target],
                     '-DOPENSSL_ROOT_DIR=' + openssl]
    run(['cmake', '-S', ROOT / 'native/auth', '-B', helper_build,
         '-DCMAKE_BUILD_TYPE=Release', *configure])
    run(['cmake', '--build', helper_build, '--target', 'surf-auth-service', '-j2'])
    helper = helper_build / 'surf-auth-service'
    if target.startswith('mac'):
        mac_helper_link_check(helper, MAC_ARCH[target])
    staged = out.parent / 'Surf-native-tools' / 'surf-auth-service'
    staged.parent.mkdir(exist_ok=True)
    if not staged.exists() or digest(staged) != digest(helper):
        shutil.copy2(helper, staged)
    staged.chmod(0o755)
    return digest(staged)


def verify_dependencies():
    """Check acquired Git revisions AND tracked index/worktree state explicitly.

    gclient's ignore-dirty configuration cannot waive these checks. The acquisition
    inventory also covers repositories not represented by a root Git link.
    Non-Git downloads and ignored/untracked generated files are outside this guard.
    """
    marker = json.loads((LOGS / 'fetch.json').read_text())
    if marker['pin'] != PIN:
        raise SystemExit('Acquisition pin differs; fetch the selected pin first.')
    inventory = LOGS / 'dependency-revisions.txt'
    if marker.get('dependency_inventory_sha256', digest(inventory)) != digest(inventory):
        raise SystemExit('Acquired dependency inventory changed after fetch.')
    records = {}
    for line in inventory.read_text().splitlines():
        match = re.fullmatch(r'(src(?:/[^:]+)?): https?://\S+@([0-9a-f]{40})', line)
        if match:
            name, revision = match.groups()
            if name in records or '..' in Path(name).parts:
                raise SystemExit('Invalid dependency inventory path: ' + name)
            records[name] = revision
    if records.get('src') != PIN['revision']:
        raise SystemExit('Dependency inventory does not contain the selected source pin.')
    for name, revision in records.items():
        repo = CHECKOUT / name
        if not (repo / '.git').exists() or not repo.resolve().is_relative_to(CHECKOUT.resolve()):
            raise SystemExit('Missing or escaping acquired Git dependency: ' + name)
        if git('rev-parse', 'HEAD', cwd=repo) != revision:
            raise SystemExit('Acquired dependency revision changed: ' + name)
        if name != 'src':
            if git('status', '--porcelain', '--untracked-files=no',
                   '--ignore-submodules=none', cwd=repo):
                raise SystemExit('Acquired dependency has tracked local changes: ' + name)
    return records


def build(args):
    if not (LOGS / 'fetch.json').exists():
        raise SystemExit('Run fetch successfully (including hooks) before building.')
    dependencies = verify_dependencies()
    patch(None)
    verify_patched_source()
    if args.target.startswith('mac') != (platform.system() == 'Darwin'):
        raise SystemExit('Build target requires its native host OS.')
    out = SRC / 'out' / ('Surf-' + args.target)
    out.mkdir(parents=True, exist_ok=True)
    with output_lock(out):
        build_output(args, out, dependencies)


def build_output(args, out, dependencies):
    # Remove successful state BEFORE args/GN/Ninja can change any runtime output.
    # An exception, SIGINT, SIGTERM or kill during generation/build/capture leaves
    # no packageable success marker. Only the final atomic rename restores it.
    success = out / 'surf-provenance.json'
    success.unlink(missing_ok=True)
    (out / 'surf-runtime-manifest.json').unlink(missing_ok=True)
    overlay = {'commit': git('rev-parse', 'HEAD', cwd=ROOT),
               'status': git('status', '--porcelain', cwd=ROOT)}
    gn_args = (ROOT / 'build/config/common.gn').read_text() + (ROOT / f'build/config/{args.target}.gn').read_text()
    patch_hashes = {p.name: digest(p) for p in patches()}
    native_sources = verify_native_sources()
    helper_hash = (build_auth_helper(out, args.target)
                   if args.target in HELPER_RUNTIME_PATH else None)
    (out / 'args.gn').write_text(gn_args)
    run([SRC / 'buildtools' / ('mac' if platform.system() == 'Darwin' else 'linux64') / 'gn',
         'gen', out, '--fail-on-unused-args'], cwd=SRC)
    start = time.monotonic()
    run([DEPOT / 'autoninja', '-C', out, '-j', str(args.jobs), 'chrome'], cwd=SRC)
    # Catch source changes during the build as well as at its entry.
    if verify_dependencies() != dependencies:
        raise SystemExit('Acquired dependencies changed during build.')
    verify_patched_source()
    if verify_native_sources() != native_sources:
        raise SystemExit('Native sources changed during compilation.')
    if helper_hash and digest(out / HELPER_RUNTIME_PATH[args.target]) != helper_hash:
        raise SystemExit('Built helper differs from the declared runtime dependency.')
    if (overlay != {'commit': git('rev-parse', 'HEAD', cwd=ROOT),
                    'status': git('status', '--porcelain', cwd=ROOT)}
            or patch_hashes != {p.name: digest(p) for p in patches()}
            or (out / 'args.gn').read_text() != gn_args):
        raise SystemExit('Build inputs changed during compilation.')
    runtime = snapshot(SRC, out, args.target)
    binary_relative = 'Surf.app/Contents/MacOS/Surf' if args.target.startswith('mac') else 'chrome'
    binary = out / binary_relative
    binary_hash = digest(binary)
    if runtime['files'].get(binary_relative, {}).get('sha256') != binary_hash:
        raise SystemExit('Runtime inventory omits or mismatches the main executable.')
    if helper_hash and runtime['files'].get(HELPER_RUNTIME_PATH[args.target], {}).get('sha256') != helper_hash:
        raise SystemExit('Runtime inventory omits or mismatches the auth helper.')
    write_json(out / 'surf-runtime-manifest.json', runtime)
    provenance = {'schema_version': SCHEMA, 'build_id': uuid.uuid4().hex,
                  'pin': PIN, 'overlay_commit': overlay['commit'],
                  'overlay_dirty': bool(overlay['status']),
                  'platform': platform.platform(), 'target': args.target, 'jobs': args.jobs,
                  'elapsed_build_seconds': round(time.monotonic()-start, 2), 'gn_args': gn_args,
                  'patch_sha256': patch_hashes, 'git_dependencies': dependencies,
                  'native_source_sha256': native_sources,
                  'auth_helper_sha256': helper_hash,
                  'source_diff': git('diff', '--stat'),
                  'runtime_manifest_sha256': digest(out / 'surf-runtime-manifest.json'),
                  'runtime_capture': 'after successful autoninja and source verification',
                  'completed_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}
    provenance['binary'] = str(binary)
    provenance['binary_sha256'] = binary_hash
    write_json(success, provenance)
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
