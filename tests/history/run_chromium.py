#!/usr/bin/env python3
"""Build/run real HistoryBackend tests using a READ-ONLY pinned component build.

Only focused history objects are compiled. All sources, temporary profiles,
objects, executable, commands and results are written under this workspace.
No ninja build, GN generation, source checkout mutation, or full browser compile.
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import resource

resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

ROOT = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--chromium-src', required=True, type=Path)
parser.add_argument('--build-dir', default='out/Surf-linux-x64')
args = parser.parse_args()
src = args.chromium_src.resolve()
build = (src / args.build_dir).resolve()
work = ROOT / '.local/history-native'
stage = work / 'src'
work.mkdir(parents=True, exist_ok=True)
stage.mkdir(exist_ok=True)
pin = json.loads((ROOT / 'build/upstream.json').read_text())['revision']
head = subprocess.check_output(['git', '-C', str(src), 'rev-parse', 'HEAD'], text=True).strip()
if head != pin:
    sys.exit('Pinned Chromium HEAD mismatch')
patch = ROOT / 'patches/chromium/0006-surf-history.patch'
paths = [line[6:] for line in patch.read_text().splitlines() if line.startswith('--- a/')]
for relative in paths:
    target = stage / relative
    target.parent.mkdir(parents=True, exist_ok=True)
    # Exact committed originals, even if the supplied build has other patches.
    target.write_bytes(subprocess.check_output(['git', '-C', str(src), 'show', f'{pin}:{relative}']))
subprocess.run(['patch', '--batch', '-p1', '-i', str(patch)], cwd=stage, check=True)
(stage / 'surf').mkdir(exist_ok=True)
if not (stage / 'surf/native').exists():
    (stage / 'surf/native').symlink_to(ROOT / 'native', target_is_directory=True)


def compiler_flags(ninja_file):
    variables = {}
    for line in ninja_file.read_text().splitlines():
        if line and not line.startswith(' ') and ' = ' in line:
            key, value = line.split(' = ', 1)
            variables[key] = value
    raw = []
    for key in ('defines', 'include_dirs', 'cflags', 'cflags_cc'):
        raw.extend(shlex.split(variables[key]))
    result = [str(src / 'third_party/llvm-build/Release+Asserts/bin/clang++'), '-I' + str(stage)]
    # Reuse real target ABI/defines/sysroot/plugins. Read libc++ headers instead
    # of cached modules: their recorded relative cwd belongs to another build.
    for value in raw:
        if value in ('-DUSE_LIBCXX_MODULES', '-fmodules', '-fno-implicit-module-maps', '-fno-implicit-modules'):
            continue
        if value.startswith('-fmodule'):
            if result[-1] == '-Xclang':
                result.pop()
            continue
        if value.startswith('-fcrash-diagnostics-dir='):
            value = '-fcrash-diagnostics-dir=' + str(work / 'crash-diagnostics')
        for prefix in ('-I', '-isystem', '--sysroot=', '--warning-suppression-mappings=', 'config-path=', 'raw-ptr-exclude-path='):
            if value.startswith(prefix):
                path = value[len(prefix):]
                if path and not path.startswith('/'):
                    value = prefix + str((build / path).resolve())
                break
        else:
            if value.startswith('../../'):
                value = str((build / value).resolve())
        value = value.replace('../../skia/config', str(src / 'skia/config'))
        result.append(value)
    return result + ['-O0', '-g0', '-fno-color-diagnostics']


commands = []

def run(command):
    commands.append(command)
    (work / 'commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    result = subprocess.run(command, cwd=ROOT, env={**os.environ, 'TMPDIR': str(work / 'profiles')})
    if result.returncode:
        sys.exit(result.returncode)


(work / 'profiles').mkdir(exist_ok=True)
flags = compiler_flags(build / 'obj/components/history/core/browser/browser.ninja')
run([flags[0], '-std=c++20', '-Werror', '-Wunsafe-buffer-usage', '-Wall',
     '-Wextra', '-fsyntax-only', str(ROOT / 'native/history/store.cc')])
objects = []
sources = [ROOT / f'native/history/{name}.cc' for name in ('store', 'chromium_database', 'chromium_history')]
sources += [stage / f'components/history/core/browser/{name}.cc' for name in ('history_backend', 'history_database', 'visit_tracker', 'url_database', 'visit_database')]
sources += [ROOT / 'tests/history/chromium_adapter_test.cc']
for source in sources:
    obj = work / (source.stem + '.o')
    objects.append(str(obj))
    print('COMPILE', source.relative_to(ROOT), flush=True)
    run(flags + ['-c', str(source), '-o', str(obj)])
# Also check the service/UI hook with the owning target's exact include flags.
run(flags + ['-fsyntax-only', str(stage / 'components/history/core/browser/history_service.cc')])
tab_flags = compiler_flags(build / 'obj/chrome/browser/history/impl.ninja')
run(tab_flags + ['-fsyntax-only', str(stage / 'chrome/browser/history/history_tab_helper.cc')])

# Source-set objects are not archived; the remainder of dependency resolution
# uses existing component archives/shared libraries, never rebuilt here.
objects += [str(p) for p in sorted((build / 'obj/components/query_parser/query_parser').glob('*.o'))]
objects += [str(build / 'obj/components/sync/base/features/features.o')]
archives = [str(p) for p in sorted((build / 'obj').rglob('*.a'))]
shared = [str(p) for p in sorted(build.glob('*.so'))]
executable = work / 'chromium_adapter_test'
print(f'LINK focused executable ({len(archives)} available archives, {len(shared)} components)', flush=True)
run([flags[0], '-fuse-ld=lld', '-nostdlib++', '-Wl,--gc-sections', '-Wl,--as-needed',
     '-Wl,-rpath,' + str(build), '-Wl,-rpath-link,' + str(build)] + objects +
    ['-Wl,--start-group'] + archives + ['-Wl,--end-group'] + shared +
    ['-ldl', '-pthread', '-lm', '-o', str(executable)])
icu = work / 'icudtl.dat'
if not icu.exists():
    icu.symlink_to(build / 'icudtl.dat')
print('RUN real Chromium HistoryBackend tests', flush=True)
run([str(executable)])
# Independent-review regressions link the same newly compiled production objects.
regression_source = ROOT / 'tests/history/chromium_regression_test.cc'
regression_object = work / 'chromium_regression_test.o'
run(flags + ['-c', str(regression_source), '-o', str(regression_object)])
regression_link = next(c.copy() for c in commands if '-fuse-ld=lld' in c)
regression_link[regression_link.index(str(work / 'chromium_adapter_test.o'))] = str(regression_object)
regression_executable = work / 'chromium_regression_test'
regression_link[-1] = str(regression_executable)
run(regression_link)
run([str(regression_executable)])
print('Exact command arrays:', work / 'commands.json', flush=True)
