#!/usr/bin/env python3
"""R1–R3 regressions: real Git, actual build orchestration and package writer.

Only GN and compilation are replaced by tiny executable fixture programs. No
network, Chromium checkout, retained build output or reviewer source is mutated.
"""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
import runtime_integrity as runtime


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def git(repo, *args):
    return subprocess.check_output(['git', '--no-optional-locks', *args], cwd=repo,
                                   stderr=subprocess.PIPE).decode().strip()


def commit(repo):
    git(repo, 'add', '.')
    git(repo, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@localhost',
        '-c', 'commit.gpgsign=false', 'commit', '-qm', 'Fixture')


class IntegrityTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='surf-integrity-test-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.surf = load('surf_fixture', ROOT / 'scripts/surf.py')
        self.pkg = load('package_fixture', ROOT / 'scripts/package-runtime.py')
        self.surf.ROOT = self.root
        self.surf.LOCAL = self.root / '.local'
        self.surf.CHECKOUT = self.surf.LOCAL / 'chromium'
        self.surf.SRC = self.surf.CHECKOUT / 'src'
        self.surf.LOGS = self.surf.LOCAL / 'logs'
        self.surf.DEPOT = self.surf.LOCAL / 'depot_tools'
        self.src = self.surf.SRC
        self.src.mkdir(parents=True)
        self.surf.LOGS.mkdir()
        self.surf.DEPOT.mkdir()
        self.out = self.src / 'out/Surf-linux-x64'
        self.out.mkdir(parents=True)
        for folder in ['build', 'patches', 'native']:
            shutil.copytree(ROOT / folder, self.root / folder)
        fixture = ROOT / 'tests/bootstrap/fixtures'
        for name in json.loads((fixture / 'manifest.json').read_text())['files']:
            dest = self.src / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(fixture / name, dest)
        (self.src / '.gitignore').write_text('out/\nbuildtools/\n')
        git(self.src, 'init', '-q')
        self.dep = self.src / 'v8'
        self.dep.mkdir()
        git(self.dep, 'init', '-q')
        (self.dep / 'dependency.cc').write_text('original dependency\n')
        commit(self.dep)
        self.dep_head = git(self.dep, 'rev-parse', 'HEAD')
        (self.src / '.gitmodules').write_text('[submodule "v8"]\n path = v8\n url = https://example.invalid/v8.git\n')
        commit(self.src)
        self.surf.PIN = dict(self.surf.PIN, revision=git(self.src, 'rev-parse', 'HEAD'))
        git(self.src, 'config', 'diff.ignoreSubmodules', 'dirty')
        git(self.src, 'config', 'submodule.v8.ignore', 'all')
        git(self.dep, 'config', 'diff.ignoreSubmodules', 'dirty')
        # A separately acquired Git repository, not visible through root gitlinks.
        self.extra = self.src / 'external'
        self.extra.mkdir()
        git(self.extra, 'init', '-q')
        (self.extra / 'extra.cc').write_text('external dependency\n')
        commit(self.extra)
        inventory = ''.join(f'{name}: https://example.invalid/repo.git@{sha}\n' for name, sha in [
            ('src', self.surf.PIN['revision']), ('src/v8', self.dep_head),
            ('src/external', git(self.extra, 'rev-parse', 'HEAD'))])
        (self.surf.LOGS / 'dependency-revisions.txt').write_text(inventory)
        self.surf.write_json(self.surf.LOGS / 'fetch.json', {'pin': self.surf.PIN,
            'dependency_inventory_sha256': runtime.digest(self.surf.LOGS / 'dependency-revisions.txt')})
        # Tiny build tools exercise the actual orchestration without compiling.
        gn = self.src / 'buildtools/linux64/gn'
        gn.parent.mkdir(parents=True)
        gn.write_text('''#!/usr/bin/env python3
import json,os,sys
from pathlib import Path
out=Path(sys.argv[2])
if sys.argv[1]=='desc':
 print(json.dumps({'//chrome:chrome':{'runtime_deps':json.loads((out/'deps.json').read_text())}}))
elif os.environ.get('SURF_FIXTURE_MODE')=='gn-failure':
 (out/'resources.pak').write_text('interrupted generation')
 sys.exit(9)
''')
        gn.chmod(0o755)
        cmake = self.surf.DEPOT / 'cmake'
        cmake.write_text('''#!/usr/bin/env python3
import sys
from pathlib import Path
if '--build' in sys.argv:
 out=Path(sys.argv[sys.argv.index('--build')+1]); out.mkdir(parents=True,exist_ok=True)
 (out/'surf-auth-service').write_text('fixture privileged helper')
 (out/'surf-auth-service').chmod(0o755)
''')
        cmake.chmod(0o755)
        ninja = self.surf.DEPOT / 'autoninja'
        ninja.write_text('''#!/usr/bin/env python3
import json,os,sys,time,shutil
from pathlib import Path
out=Path(sys.argv[2]); mode=os.environ.get('SURF_FIXTURE_MODE')
if mode in ('compile-failure','interrupt'):
 (out/'libfeature.so').write_text('partly rebuilt library')
 (out/'interrupted.marker').touch()
 if mode=='interrupt': time.sleep(60)
 sys.exit(9)
for name,data in [('chrome','fixture executable'),('libfeature.so','fixture library'),('resources.pak','fixture resource')]:
 (out/name).write_text(data)
 (out/name).chmod(0o755 if name=='chrome' else 0o644)
(out/'assets').mkdir(exist_ok=True)
(out/'assets'/'data').write_text('nested asset')
if not (out/'feature-link').is_symlink(): (out/'feature-link').symlink_to('libfeature.so')
shutil.copy2(out.parent/'Surf-native-tools/surf-auth-service',out/'surf-auth-service')
(out/'deps.json').write_text(json.dumps(['chrome','libfeature.so','resources.pak','feature-link','assets','surf-auth-service']))
''')
        ninja.chmod(0o755)
        git(self.root, 'init', '-q')
        (self.root / '.gitignore').write_text('.local/\n')
        commit(self.root)
        self.args = type('Args', (), {'target': 'linux-x64', 'jobs': 1})()
        self.artifacts = self.root / 'artifacts'

    def build(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.surf.build(self.args)

    def package(self):
        with runtime.output_lock(self.out):
            return self.pkg.package(self.src, self.out, self.artifacts, 'linux-x64')

    def test_clean_patches_and_dependency_controls(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.surf.patch(None)
            self.surf.verify_patched_source()
            self.surf.verify_dependencies()
            original = (self.dep / 'dependency.cc').read_bytes()
            for staged in [False, True]:
                with self.subTest(staged=staged):
                    (self.dep / 'dependency.cc').write_text('uncommitted dependency change')
                    if staged:
                        git(self.dep, 'add', '.')
                    with self.assertRaises(SystemExit):
                        self.surf.verify_dependencies()
                    with self.assertRaises(subprocess.CalledProcessError):
                        self.surf.verify_patched_source()
                    git(self.dep, 'reset', '--hard', self.dep_head)  # scratch fixture only
            self.assertEqual((self.dep / 'dependency.cc').read_bytes(), original)
            (self.dep / 'dependency.cc').write_text('committed change')
            commit(self.dep)
            with self.assertRaises(SystemExit):
                self.surf.verify_dependencies()
            with self.assertRaises(subprocess.CalledProcessError):
                self.surf.verify_patched_source()

    def test_non_gitlink_dependency_dirty_rejected(self):
        (self.extra / 'extra.cc').write_text('modified unlinked dependency')
        with self.assertRaises(SystemExit):
            self.surf.verify_dependencies()

    def test_clean_fetch_shortcut_preserves_source(self):
        self.surf.patch(None)
        git(self.surf.DEPOT, 'init', '-q')
        (self.surf.DEPOT / 'tracked').write_text('depot fixture')
        commit(self.surf.DEPOT)
        self.surf.PIN['depot_tools_revision'] = git(self.surf.DEPOT, 'rev-parse', 'HEAD')
        marker = self.surf.LOGS / 'fetch.json'
        value = json.loads(marker.read_text())
        value['pin'] = self.surf.PIN
        marker.write_text(json.dumps(value))
        original_run = self.surf.run
        def fixture_run(args, **kwargs):
            if str(args[0]) in [str(self.surf.DEPOT / 'ensure_bootstrap'),
                                str(self.surf.DEPOT / 'python-bin/python3')]:
                return ''
            self.assertNotIn('gclient', str(args[0]), 'clean shortcut unexpectedly syncs')
            return original_run(args, **kwargs)
        before = git(self.src, 'diff', '--binary')
        with patch.object(self.surf, 'preflight'), patch.object(self.surf, 'run', side_effect=fixture_run):
            self.surf.fetch(None)
        self.assertEqual(git(self.src, 'diff', '--binary'), before)

    def test_fetch_shortcut_rejects_dirty_dependency_before_tools(self):
        self.surf.patch(None)
        (self.dep / 'dependency.cc').write_text('dirty before fetch reuse')
        with patch.object(self.surf, 'preflight', side_effect=AssertionError('fetch reached tools')):
            with self.assertRaises(SystemExit):
                self.surf.fetch(None)

    def test_build_rejects_dirty_dependency_before_output_changes(self):
        (self.dep / 'dependency.cc').write_text('dirty before compile')
        with self.assertRaises(SystemExit):
            self.build()
        self.assertFalse((self.out / 'args.gn').exists())

    def test_dependency_inventory_and_missing_repo_rejected(self):
        with self.subTest('inventory bytes'):
            p = self.surf.LOGS / 'dependency-revisions.txt'
            original = p.read_bytes()
            p.write_bytes(original + b'\n')
            with self.assertRaises(SystemExit):
                self.surf.verify_dependencies()
            p.write_bytes(original)
        shutil.rmtree(self.extra)  # scratch only
        with self.assertRaises(SystemExit):
            self.surf.verify_dependencies()

    def test_unrelated_main_source_edit_rejected(self):
        self.surf.patch(None)
        p = self.src / 'chrome/common/chrome_paths_linux.cc'
        p.write_text(p.read_text() + '\n// unrelated edit\n')
        with self.assertRaises(subprocess.CalledProcessError):
            self.surf.verify_patched_source()

    def test_successful_build_package_and_archive_metadata(self):
        self.build()
        before = {n: (self.out / n).read_bytes() for n in ['surf-provenance.json','surf-runtime-manifest.json']}
        report = self.package()
        with tarfile.open(report['archive']) as tar:
            entries = tar.getmembers()
            expected = json.loads(before['surf-runtime-manifest.json'])['files']
            self.assertEqual(set(tar.getnames()), set(expected) | runtime.RESERVED - {'.surf-build.lock'})
            self.assertEqual(len(entries), len(set(tar.getnames())))
            for name, entry in expected.items():
                member = tar.getmember(name)
                self.assertEqual(member.mode, entry['mode'])
                self.assertEqual((member.uid, member.gid, member.mtime), (0, 0, 0))
                if entry['type'] == 'file':
                    self.assertTrue(member.isfile())
                    self.assertEqual(hashlib.sha256(tar.extractfile(member).read()).hexdigest(), entry['sha256'])
                elif entry['type'] == 'symlink':
                    self.assertTrue(member.issym())
                    self.assertEqual(member.linkname, entry['target'])
                else:
                    self.assertTrue(member.isdir())
        self.assertEqual(before, {n: (self.out / n).read_bytes() for n in before})
        with self.assertRaisesRegex(SystemExit, 'already exists'):
            self.package()

    def test_changed_runtime_bytes_rejected(self):
        for name in ['chrome', 'libfeature.so', 'resources.pak', 'assets/data', 'surf-auth-service']:
            with self.subTest(name=name):
                self.build()
                (self.out / name).write_text('post-success contamination')
                with self.assertRaises(SystemExit):
                    self.package()
                self.assertFalse(self.artifacts.exists())

    def test_native_source_patch_mismatch_rejected(self):
        self.surf.patch(None)
        source = self.root / 'native/history/store.cc'
        source.write_text(source.read_text() + '\n// unstaged native edit\n')
        with self.assertRaisesRegex(SystemExit, 'Native patch/source mismatch'):
            self.build()
        self.assertFalse((self.out / 'surf-provenance.json').exists())

    def test_runtime_membership_rejected(self):
        for mutation in ['add-file', 'add-directory', 'remove-file', 'add-dep', 'remove-dep', 'rename']:
            with self.subTest(mutation=mutation):
                self.build()
                deps = self.out / 'deps.json'
                if mutation == 'add-file':
                    (self.out / 'assets/new').write_text('new resource')
                elif mutation == 'add-directory':
                    (self.out / 'assets/empty').mkdir()
                elif mutation == 'remove-file':
                    (self.out / 'assets/data').unlink()
                elif mutation == 'rename':
                    (self.out / 'resources.pak').rename(self.out / 'renamed.pak')
                    deps.write_text(deps.read_text().replace('resources.pak', 'renamed.pak'))
                elif mutation == 'add-dep':
                    (self.out / 'extra.pak').write_text('extra')
                    deps.write_text(json.dumps(json.loads(deps.read_text()) + ['extra.pak']))
                else:
                    deps.write_text(json.dumps([n for n in json.loads(deps.read_text()) if n != 'resources.pak']))
                with self.assertRaises((SystemExit, FileNotFoundError)):
                    self.package()
                (self.out / 'assets/new').unlink(missing_ok=True)
                if (self.out / 'assets/empty').exists():
                    (self.out / 'assets/empty').rmdir()

    def test_runtime_modes_and_symlink_metadata_rejected(self):
        for mutation in ['executable-mode', 'directory-mode', 'symlink-target', 'file-to-link']:
            with self.subTest(mutation=mutation):
                self.build()
                if mutation == 'executable-mode':
                    (self.out / 'chrome').chmod(0o644)
                elif mutation == 'directory-mode':
                    (self.out / 'assets').chmod(0o700)
                elif mutation == 'symlink-target':
                    (self.out / 'feature-link').unlink()
                    (self.out / 'feature-link').symlink_to('./libfeature.so')
                else:
                    (self.out / 'resources.pak').unlink()
                    (self.out / 'resources.pak').symlink_to('libfeature.so')
                with self.assertRaises(SystemExit):
                    self.package()
                if (self.out / 'resources.pak').is_symlink():
                    (self.out / 'resources.pak').unlink()

    def test_legacy_and_modified_manifest_rejected(self):
        self.build()
        success = self.out / 'surf-provenance.json'
        prov = json.loads(success.read_text())
        del prov['schema_version']
        success.write_text(json.dumps(prov))
        with self.assertRaisesRegex(SystemExit, 'Legacy'):
            self.package()
        self.build()
        manifest = self.out / 'surf-runtime-manifest.json'
        manifest.write_text(manifest.read_text() + '\n')
        with self.assertRaisesRegex(SystemExit, 'provenance'):
            self.package()

    def test_failed_incremental_build_invalidates_success(self):
        for mode in ['gn-failure', 'compile-failure']:
            with self.subTest(mode=mode):
                self.build()
                with patch.dict(os.environ, SURF_FIXTURE_MODE=mode):
                    with self.assertRaises(subprocess.CalledProcessError):
                        self.build()
                self.assertFalse((self.out / 'surf-provenance.json').exists())
                with self.assertRaises(FileNotFoundError):
                    self.package()

    def test_success_after_failed_incremental_gets_new_identity(self):
        self.build()
        first = json.loads((self.out / 'surf-provenance.json').read_text())['build_id']
        with patch.dict(os.environ, SURF_FIXTURE_MODE='compile-failure'):
            with self.assertRaises(subprocess.CalledProcessError):
                self.build()
        self.build()
        report = self.package()
        self.assertNotEqual(report['build_id'], first)

    def test_dependency_change_during_compile_rejected(self):
        self.build()
        original_run = self.surf.run
        def dirty_compile(args, **kwargs):
            result = original_run(args, **kwargs)
            if str(args[0]) == str(self.surf.DEPOT / 'autoninja'):
                (self.dep / 'dependency.cc').write_text('changed during compile')
            return result
        with patch.object(self.surf, 'run', side_effect=dirty_compile):
            with self.assertRaisesRegex(SystemExit, 'tracked local changes'):
                self.build()
        self.assertFalse((self.out / 'surf-provenance.json').exists())

    def test_capture_failure_does_not_restore_success(self):
        self.build()
        with patch.object(self.surf, 'snapshot', side_effect=OSError('interrupted capture')):
            with self.assertRaises(OSError):
                self.build()
        self.assertFalse((self.out / 'surf-provenance.json').exists())

    def test_interrupted_incremental_build_invalidates_success(self):
        self.build()
        driver = self.root / 'driver.py'
        driver.write_text(f'''import sys
sys.path.insert(0, {str(ROOT / 'scripts')!r})
import surf
from pathlib import Path
import json
surf.ROOT=Path({str(self.root)!r})
surf.LOCAL=surf.ROOT/'.local'; surf.CHECKOUT=surf.LOCAL/'chromium'
surf.SRC=surf.CHECKOUT/'src'; surf.LOGS=surf.LOCAL/'logs'; surf.DEPOT=surf.LOCAL/'depot_tools'
surf.PIN=json.loads((surf.LOGS/'fetch.json').read_text())['pin']
surf.build(type('Args',(),{{'target':'linux-x64','jobs':1}})())
''')
        proc = subprocess.Popen([sys.executable, str(driver)], start_new_session=True,
            env=dict(os.environ, SURF_FIXTURE_MODE='interrupt'), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 15
            while not (self.out / 'interrupted.marker').exists() and time.monotonic() < deadline:
                if proc.poll() is not None:
                    self.fail('fixture exited before interruption')
                time.sleep(0.02)
            self.assertTrue((self.out / 'interrupted.marker').exists())
            os.killpg(proc.pid, signal.SIGINT)
            self.assertNotEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
        self.assertFalse((self.out / 'surf-provenance.json').exists())
        self.assertEqual((self.out / 'libfeature.so').read_text(), 'partly rebuilt library')
        with self.assertRaises(FileNotFoundError):
            self.package()

    def test_mutation_during_staging_rejected(self):
        self.build()
        original = shutil.copy2
        def contaminated(source, dest, **kwargs):
            result = original(source, dest, **kwargs)
            if Path(dest).name == 'libfeature.so':
                Path(dest).write_text('changed during staging')
            return result
        with patch.object(self.pkg.shutil, 'copy2', side_effect=contaminated):
            with self.assertRaisesRegex(SystemExit, 'staging'):
                self.package()
        self.assertFalse(list(self.artifacts.glob('*.tar.gz')))

    def test_type_and_mode_mutations_during_staging_rejected(self):
        for mutation in ['type', 'mode']:
            with self.subTest(mutation=mutation):
                self.build()
                original = shutil.copy2
                outside = self.root / 'untouched-outside'
                outside.write_text('must stay untouched')
                outside.chmod(0o600)
                def contaminated(source, dest, **kwargs):
                    result = original(source, dest, **kwargs)
                    if Path(dest).name == 'libfeature.so':
                        if mutation == 'type':
                            Path(dest).unlink()
                            Path(dest).symlink_to(outside)
                        else:
                            Path(dest).chmod(0o755)
                    return result
                with patch.object(self.pkg.shutil, 'copy2', side_effect=contaminated):
                    with self.assertRaisesRegex(SystemExit, 'staging'):
                        self.package()
                self.assertEqual(outside.stat().st_mode & 0o777, 0o600)
                self.assertFalse(list(self.artifacts.glob('*.tar.gz')))

    def test_lock_excludes_incremental_build_and_package(self):
        self.build()
        with runtime.output_lock(self.out):
            with self.assertRaisesRegex(SystemExit, 'already owns'):
                self.build()
            with self.assertRaisesRegex(SystemExit, 'already owns'):
                self.package()

    def test_escaping_and_special_runtime_rejected(self):
        self.build()
        (self.out / 'absolute-link').symlink_to(self.out / 'chrome')
        (self.out / 'escape-link').symlink_to('../outside')
        os.mkfifo(self.out / 'fifo')
        for name in [str(self.out / 'chrome'), '../outside', 'absolute-link', 'escape-link', 'fifo', 'surf-provenance.json']:
            with self.subTest(name=name):
                with self.assertRaises((ValueError, FileNotFoundError)):
                    runtime.collect(self.out, [name])


class CheckoutFreeCheckerTests(unittest.TestCase):
    def test_checker_without_chromium_checkout(self):
        with tempfile.TemporaryDirectory(prefix='surf-checker-') as temp:
            overlay = Path(temp)
            # A minimal distribution of the checker's inputs, not a Git workspace.
            for folder in ['scripts', 'patches', 'build', 'tests/bootstrap/fixtures']:
                shutil.copytree(ROOT / folder, overlay / folder, ignore=shutil.ignore_patterns('__pycache__'))
            self.assertFalse((overlay / '.local').exists())
            result = subprocess.run([sys.executable, 'scripts/check-bootstrap.py',
                '--fixture-dir', 'tests/bootstrap/fixtures'], cwd=overlay, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('PASS:', result.stdout)
            self.assertFalse((overlay / '.local').exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
