#!/usr/bin/env python3
"""Package a successful native Surf macOS build as a drag-to-Applications DMG,
and check an installed copy (stdlib only; macOS host tools: hdiutil, ditto,
codesign, spctl, lipo, xattr).

  package        Verify the build's provenance and runtime inventory, stage only
                 Surf.app, and write a new DMG with .sha256 and .json sidecars.
  check-install  Verify a DMG against its sidecars, install Surf.app from it,
                 report signing/Gatekeeper status, and run a fresh-profile
                 launch / quit / relaunch history check.

Nothing here signs, notarizes, uploads or deletes an existing artifact.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import plistlib
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from runtime_integrity import SCHEMA, collect, digest, output_lock, verify_snapshot  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / '.local/chromium/src'
ARTIFACTS = ROOT / '.local/artifacts'
APP = 'Surf.app'
EXECUTABLE = f'{APP}/Contents/MacOS/Surf'
ARCH = {'mac-arm64': 'arm64', 'mac-x64': 'x86_64'}
META = '.surf'  # hidden folder in the DMG root: provenance + bundle inventory
NOTICE = b"""Surf developer build for macOS

Drag Surf.app onto the Applications folder in this window.

This build is NOT signed with an Apple Developer ID and NOT notarized. macOS
Gatekeeper will refuse the first launch of a downloaded copy. To open it:
System Settings > Privacy & Security > "Surf was blocked..." > Open Anyway.
If macOS instead says Surf "is damaged and can't be opened" (no Open Anyway
button), and you have checked the DMG against its .sha256 checksum, remove the
download quarantine from the installed copy:
  xattr -dr com.apple.quarantine /Applications/Surf.app

Surf uses its own profile (~/Library/Application Support/Surf), never a Chrome
profile. Do not disable the sandbox.
"""


def host_tool(*args, check=True):
    result = subprocess.run(list(map(str, args)), text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if check and result.returncode:
        raise SystemExit(f'{args[0]} failed ({result.returncode}):\n{result.stdout}')
    return result


def require_macos():
    if platform.system() != 'Darwin':
        raise SystemExit('macOS packaging and install checks run only on a native macOS host.')


def bundle_entries(files):
    return {k: v for k, v in files.items() if k == APP or k.startswith(APP + '/')}


def first_differences(actual, expected, limit=10):
    keys = sorted(k for k in set(actual) | set(expected) if actual.get(k) != expected.get(k))
    return ', '.join(keys[:limit]) + (f' (+{len(keys) - limit} more)' if len(keys) > limit else '')


def signing_status(app):
    """Describe the signature as macOS reports it. Never modifies the bundle."""
    details = host_tool('codesign', '--display', '--verbose=4', app, check=False).stdout
    fields = dict(line.split('=', 1) for line in details.splitlines() if '=' in line)
    authorities = [line.split('=', 1)[1] for line in details.splitlines()
                   if line.startswith('Authority=')]
    verify = host_tool('codesign', '--verify', '--deep', '--strict', '--verbose=2', app, check=False)
    gatekeeper = host_tool('spctl', '--assess', '--type', 'execute', '--verbose=4', app, check=False)
    notarized = host_tool('xcrun', 'stapler', 'validate', app, check=False)
    signature = fields.get('Signature', 'adhoc' if 'adhoc' in fields.get('CodeDirectory v', '') else '')
    return {'signature': signature or ('unsigned' if 'not signed' in details else 'unknown'),
            'authorities': authorities, 'team_identifier': fields.get('TeamIdentifier'),
            'codesign_display': details.strip(),
            'codesign_verify_exit': verify.returncode, 'codesign_verify': verify.stdout.strip(),
            'gatekeeper_exit': gatekeeper.returncode, 'gatekeeper': gatekeeper.stdout.strip(),
            'stapled_ticket': notarized.returncode == 0}


def bundle_identity(app):
    info = plistlib.loads((app / 'Contents/Info.plist').read_bytes())
    archs = host_tool('lipo', '-archs', app / 'Contents/MacOS/Surf').stdout.split()
    return {'bundle_id': info.get('CFBundleIdentifier'), 'name': info.get('CFBundleName'),
            'version': info.get('CFBundleShortVersionString'),
            'minimum_macos': info.get('LSMinimumSystemVersion'), 'architectures': archs}


def package(args):
    require_macos()
    out = (SRC / 'out' / ('Surf-' + args.target)).resolve()
    if not (out / EXECUTABLE).is_file():
        raise SystemExit(f'No built {EXECUTABLE} in {out}; run scripts/surf.py build first.')
    with output_lock(out):
        provenance_path = out / 'surf-provenance.json'
        provenance_bytes = provenance_path.read_bytes()
        provenance = json.loads(provenance_bytes)
        manifest_path = out / 'surf-runtime-manifest.json'
        manifest_bytes = manifest_path.read_bytes()
        manifest = json.loads(manifest_bytes)
        if provenance.get('schema_version') != SCHEMA:
            raise SystemExit('Legacy provenance has no build-completion runtime inventory; build again.')
        if (provenance['target'] != args.target
                or digest(manifest_path) != provenance['runtime_manifest_sha256']
                or digest(out / EXECUTABLE) != provenance['binary_sha256']):
            raise SystemExit('Build provenance does not match the runtime to package.')
        if provenance['overlay_dirty']:
            raise SystemExit('Refusing to package a build made from a dirty overlay checkout.')
        # Same full GN runtime closure check as the Linux packager.
        verify_snapshot(SRC, out, args.target, manifest)
        # GN may list the bundle as one directory or as individual files. Either
        # way, every bundle entry it recorded at build completion must still be
        # byte-identical in the full bundle inventory that ships.
        attested = bundle_entries(manifest['files'])
        if EXECUTABLE not in attested:
            raise SystemExit('Build runtime inventory does not cover Surf.app; cannot attest the bundle.')
        expected = collect(out, [APP])
        drift = {k: v for k, v in attested.items() if expected.get(k) != v}
        if drift:
            raise SystemExit('Surf.app differs from the build-completion inventory: '
                             + first_differences({k: expected.get(k) for k in drift}, drift))
        identity = bundle_identity(out / APP)
        if identity['architectures'] != [ARCH[args.target]]:
            raise SystemExit(f"Executable architectures {identity['architectures']} "
                             f"do not match {args.target}.")
        signing = signing_status(out / APP)

        ARTIFACTS.mkdir(parents=True, exist_ok=True)
        name = (f"surf-{args.target}-{provenance['pin']['version']}-"
                f"{provenance['overlay_commit'][:12]}-{provenance['build_id']}")
        destinations = [ARTIFACTS / (name + ext) for ext in ('.dmg', '.sha256', '.json')]
        if any(p.exists() for p in destinations):
            raise SystemExit('Artifact already exists; preserve it instead of overwriting.')
        with tempfile.TemporaryDirectory(prefix='.surf-dmg-', dir=ARTIFACTS) as temp:
            stage = Path(temp) / 'Surf'
            stage.mkdir()
            # ditto keeps symlinks, modes, extended attributes and signatures.
            host_tool('ditto', out / APP, stage / APP)
            staged = collect(stage, [APP])
            if staged != expected:
                raise SystemExit('Staged Surf.app differs from the build inventory: '
                                 + first_differences(staged, expected))
            (stage / 'Applications').symlink_to('/Applications')
            (stage / 'Read Me.txt').write_bytes(NOTICE)
            (stage / META).mkdir()
            (stage / META / 'surf-provenance.json').write_bytes(provenance_bytes)
            bundle_manifest = (json.dumps({'schema_version': SCHEMA, 'target': args.target,
                                           'files': expected}, indent=2) + '\n').encode()
            (stage / META / 'surf-bundle-manifest.json').write_bytes(bundle_manifest)
            verify_snapshot(SRC, out, args.target, manifest)
            if collect(out, [APP]) != expected:
                raise SystemExit('Surf.app changed while packaging.')
            if provenance_path.read_bytes() != provenance_bytes or manifest_path.read_bytes() != manifest_bytes:
                raise SystemExit('Build success state changed while packaging.')
            image = Path(temp) / 'Surf.dmg'
            host_tool('hdiutil', 'create', '-quiet', '-volname', 'Surf', '-srcfolder', stage,
                      '-fs', 'HFS+', '-format', 'UDZO', '-imagekey', 'zlib-level=9', image)
            host_tool('hdiutil', 'verify', '-quiet', image)
            image_hash = digest(image)
            report = {'dmg': str(destinations[0]), 'sha256': image_hash,
                      'dmg_bytes': image.stat().st_size,
                      'target': args.target, 'bundle': identity, 'signing': signing,
                      'bundle_files': len(expected),
                      'bundle_entries_attested_by_build': len(attested),
                      'bundle_bytes': sum(f.get('bytes', 0) for f in expected.values()),
                      'bundle_manifest_sha256': hashlib.sha256(bundle_manifest).hexdigest(),
                      'source_revision': provenance['pin']['revision'],
                      'chromium_version': provenance['pin']['version'],
                      'overlay_commit': provenance['overlay_commit'], 'build_id': provenance['build_id'],
                      'binary_sha256': provenance['binary_sha256'],
                      'runtime_manifest_sha256': provenance['runtime_manifest_sha256'],
                      'packaging_commit': host_tool('git', '-C', ROOT, 'rev-parse', 'HEAD').stdout.strip(),
                      'packaging_host': {'macos': platform.mac_ver()[0], 'machine': platform.machine()},
                      'created_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}
            # link() publishes atomically and fails if another packager won the name.
            destinations[0].hardlink_to(image)
            with destinations[1].open('x') as stream:
                stream.write(f'{image_hash}  {destinations[0].name}\n')
            with destinations[2].open('x') as stream:
                stream.write(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


def history_rows(profile, url):
    """Read Surf's History DB from a copy; Chromium holds it exclusively while running."""
    database = profile / 'Default' / 'History'
    if not database.exists():
        return []
    with tempfile.TemporaryDirectory() as temp:
        copy = Path(temp) / 'History'
        shutil.copy2(database, copy)
        for suffix in ('-journal', '-wal'):
            if Path(str(database) + suffix).exists():
                shutil.copy2(str(database) + suffix, str(copy) + suffix)
        with sqlite3.connect(f'file:{copy}?mode=ro', uri=True) as db:
            return [{'url': u, 'title': t, 'visit_count': c} for u, t, c in db.execute(
                'SELECT url, title, visit_count FROM urls WHERE url = ? OR url = ?',
                (url, url.rstrip('/') + '/'))]


def detach(mount):
    """Detach the DMG; a busy volume gets one forced retry. Raise rather than let
    temporary-directory cleanup hit the read-only mounted volume."""
    if host_tool('hdiutil', 'detach', '-quiet', mount, check=False).returncode:
        time.sleep(2)
        host_tool('hdiutil', 'detach', '-force', mount)


def run_instance(executable, profile, extra, seconds, screenshot):
    """Launch, wait, optionally screenshot, then quit with SIGTERM (Chromium's
    graceful shutdown path) and wait for a clean exit."""
    started = time.monotonic()
    process = subprocess.Popen([str(executable), f'--user-data-dir={profile}', '--no-first-run',
                                '--no-default-browser-check', *extra],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    time.sleep(seconds)
    alive = process.poll() is None
    shot = None
    if screenshot and alive:
        # Exit 0 is not evidence: without Screen Recording permission the image
        # shows only the desktop. Inspect each PNG for the Surf window.
        shot = {'path': str(screenshot),
                'exit': host_tool('screencapture', '-x', screenshot, check=False).returncode,
                'verified': 'inspect manually: Surf window must be visible'}
    if alive:
        process.send_signal(signal.SIGTERM)
    try:
        _, stderr = process.communicate(timeout=60)
    except subprocess.TimeoutExpired:
        process.kill()
        _, stderr = process.communicate()
        return {'alive_after_wait': alive, 'exit': 'killed after 60 s', 'stderr_tail': stderr[-2000:],
                'screenshot': shot}
    return {'alive_after_wait': alive, 'exit': process.returncode,
            'seconds': round(time.monotonic() - started, 1), 'stderr_tail': stderr[-2000:],
            'screenshot': shot}


def check_install(args):
    require_macos()
    dmg = Path(args.dmg).resolve()
    sidecar = dmg.with_suffix('.json')
    report = json.loads(sidecar.read_text())
    checksum = dmg.with_suffix('.sha256').read_text().split()
    result = {'dmg': str(dmg), 'expected_sha256': report['sha256'], 'actual_sha256': digest(dmg),
              'host': {'macos': platform.mac_ver()[0], 'machine': platform.machine()}}
    if not (result['actual_sha256'] == report['sha256'] == checksum[0] and checksum[1] == dmg.name):
        raise SystemExit('DMG checksum does not match its .sha256/.json sidecars.')
    host_tool('hdiutil', 'verify', '-quiet', dmg)
    applications = Path(args.applications).expanduser().resolve()
    installed = applications / APP
    if installed.exists() and not args.replace:
        raise SystemExit(f'{installed} exists; pass --replace to overwrite it.')
    with tempfile.TemporaryDirectory(prefix='surf-dmg-mount-') as mount:
        host_tool('hdiutil', 'attach', '-readonly', '-nobrowse', '-noautoopen',
                  '-mountpoint', mount, dmg)
        try:
            volume = Path(mount)
            result['volume_entries'] = sorted(p.name for p in volume.iterdir())
            if os.readlink(volume / 'Applications') != '/Applications':
                raise SystemExit('DMG Applications shortcut is missing or wrong.')
            bundle_manifest_bytes = (volume / META / 'surf-bundle-manifest.json').read_bytes()
            if hashlib.sha256(bundle_manifest_bytes).hexdigest() != report['bundle_manifest_sha256']:
                raise SystemExit('DMG bundle inventory does not match the sidecar report.')
            expected = json.loads(bundle_manifest_bytes)['files']
            if installed.exists():
                shutil.rmtree(installed)
            applications.mkdir(parents=True, exist_ok=True)
            host_tool('ditto', volume / APP, installed)
        finally:
            detach(mount)
    actual = collect(applications, [APP])
    if actual != expected:
        raise SystemExit('Installed Surf.app differs from the packaged inventory: '
                         + first_differences(actual, expected))
    result['installed'] = str(installed)
    result['installed_matches_inventory'] = True
    result['quarantine'] = host_tool('xattr', '-p', 'com.apple.quarantine', installed,
                                     check=False).stdout.strip() or None
    result['bundle'] = bundle_identity(installed)
    result['signing'] = signing_status(installed)

    shots = Path(args.screenshots).expanduser().resolve() if args.screenshots else None
    if shots:
        shots.mkdir(parents=True, exist_ok=True)
    profile = Path(tempfile.mkdtemp(prefix='surf-install-check-'))
    executable = installed / 'Contents/MacOS/Surf'
    try:
        first = run_instance(executable, profile, [args.url], args.wait,
                             shots / 'first-launch.png' if shots else None)
        first['history'] = history_rows(profile, args.url)
        second = run_instance(executable, profile, [], args.wait,
                              shots / 'relaunch.png' if shots else None)
        second['history'] = history_rows(profile, args.url)
        result['launch'] = {'profile': str(profile), 'url': args.url,
                            'first': first, 'relaunch': second}
        passed = (first['alive_after_wait'] and first['exit'] == 0 and first['history']
                  and second['alive_after_wait'] and second['exit'] == 0 and second['history'])
        result['launch_relaunch_pass'] = bool(passed)
    finally:
        if args.keep_profile:
            result['profile_kept'] = str(profile)
        else:
            shutil.rmtree(profile, ignore_errors=True)
    print(json.dumps(result, indent=2))
    if not result['launch_relaunch_pass']:
        raise SystemExit('Launch/relaunch history check FAILED (see report above).')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    subs = parser.add_subparsers(dest='command', required=True)
    p = subs.add_parser('package', help='build a DMG from a verified native build')
    p.add_argument('--target', choices=sorted(ARCH), required=True)
    p.set_defaults(fn=package)
    c = subs.add_parser('check-install', help='install from a DMG and run launch/relaunch checks')
    c.add_argument('--dmg', required=True)
    c.add_argument('--applications', default='~/Applications',
                   help='install folder (default ~/Applications; no admin rights needed)')
    c.add_argument('--replace', action='store_true', help='overwrite an existing Surf.app there')
    c.add_argument('--url', default='https://example.com/')
    c.add_argument('--wait', type=float, default=15, help='seconds each instance runs before quit')
    c.add_argument('--screenshots', help='folder for first-launch.png and relaunch.png')
    c.add_argument('--keep-profile', action='store_true')
    c.set_defaults(fn=check_install)
    args = parser.parse_args()
    args.fn(args)


if __name__ == '__main__':
    main()
