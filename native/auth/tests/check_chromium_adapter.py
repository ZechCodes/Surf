#!/usr/bin/env python3
"""Syntax-check our overlay using the pinned build flags; never builds Chromium.

Only reads the shell owner's source/build tree. All command/evidence output stays
in this workspace. No dependency generation or object writes in the shared tree.
"""
import argparse, pathlib, shlex, subprocess, json, sys
root=pathlib.Path(__file__).resolve().parents[3]
parser=argparse.ArgumentParser()
parser.add_argument('--chromium-src',type=pathlib.Path,required=True,
                    help='Read-only integrated source tree with the account UI targets generated')
source=parser.parse_args().chromium_src.resolve()
build=source/'out/Surf-linux-x64'
overlay=root/'native/auth/chromium'
results=[]
for file in sorted(overlay.rglob('*.cc')):
    target='obj/chrome/browser/ui/ui/'+file.stem+'.o'
    commands=subprocess.check_output([str(source/'third_party/ninja/ninja'),'-C',str(build),'-t','commands','-s',target],text=True,errors='replace')
    line=next(line for line in commands.splitlines() if ' -c ../../'+str(file.relative_to(overlay))+' ' in line)
    args=shlex.split(line)
    clean=[];skip=False
    for arg in args:
        if skip:skip=False;continue
        if arg in ('-o','-MF','-c'):skip=True;continue
        if arg in ('-MD','-MMD'):continue
        clean.append(arg)
    clean.insert(1,'-I'+str(overlay))
    # Keep actual UI target/module flags and enforce diagnostics even though the
    # overlay path is outside Chromium's source-path enforcement list.
    clean+=['-Werror=unsafe-buffer-usage','-ferror-limit=0',
            '-fno-color-diagnostics','-fsyntax-only']
    result=subprocess.run(clean+[str(file)],cwd=build,text=True,capture_output=True)
    results.append({'file':str(file.relative_to(root)),'target':target,
                    'command':clean+[str(file)],'exit_code':result.returncode,
                    'diagnostics':result.stderr})
(root/'.local/native-auth').mkdir(parents=True,exist_ok=True)
out=root/'.local/native-auth/adapter-check.json'
out.write_text(json.dumps(results,indent=2)+'\n')
for result in results:
    print(result['file'],result['exit_code'])
    if result['exit_code']:print(result['diagnostics'][:12000])
sys.exit(any(r['exit_code'] for r in results))
