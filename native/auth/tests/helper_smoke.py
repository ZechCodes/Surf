#!/usr/bin/env python3
import json, os, pathlib, subprocess, tempfile
root=pathlib.Path(__file__).resolve().parents[3]
helper=root/'.local/native-auth/surf-auth-service'
env=os.environ.copy();env['DBUS_SESSION_BUS_ADDRESS']='unix:path=/tmp/surf-deliberately-unavailable-secret-service'
checks=[]
with tempfile.TemporaryDirectory(prefix='surf-helper-smoke-') as tmp:
    profile=pathlib.Path(tmp)
    def call(text,expected=None):
        result=subprocess.run([str(helper),'--profile',str(profile)],input=text,text=True,capture_output=True,env=env,timeout=10)
        out=json.loads(result.stdout)
        assert out['protocol']==1 and not result.stderr
        if expected:assert out.get('error')==expected,out
        return out
    status=call('{"action":"status"}')
    assert status['result']['status']=='local_only' and status['result']['error']=='broker_not_configured'
    checks.append('missing_broker_local_only')
    call('{"action":"status","action":"sign_in"}','duplicate_or_invalid_key');checks.append('duplicate_request_key_rejected')
    call('x'*1048577,'request_too_large');checks.append('oversize_request_rejected')
    call('{"action":"sign_out"}','secret_store_unavailable');checks.append('missing_secret_store_no_fallback')
    assert (profile/'SurfAuth.disabled').read_text()=='sign_out';checks.append('signout_fence_durable_without_keyring')
    call('{"action":"seal_history"}','sync_disabled');checks.append('pending_signout_blocks_signing')
    assert {p.name for p in profile.iterdir()}=={'SurfAuth.lock','SurfAuth.disabled'};checks.append('no_plaintext_secret_files')
print(json.dumps({'status':'passed','checks':checks},indent=2))
