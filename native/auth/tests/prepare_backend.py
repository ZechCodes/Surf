#!/usr/bin/env python3
"""Extract accepted backend read-only into ignored local test workspace."""
import hashlib, json, pathlib, subprocess, tarfile, io
root=pathlib.Path(__file__).resolve().parents[3]
source=root.parent.parent/'cloudflare-sync-backend'/'surf-code'
commit='ef4a22f2708c61a362a701e46eb747b244780c99'
destination=root/'.local/auth-backend'
destination.mkdir(parents=True,exist_ok=True)
archive=subprocess.check_output(['git','archive',commit,'backend/cloudflare','contracts/sync'],cwd=source)
with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
    tar.extractall(destination,filter='data')
modules=destination/'backend/cloudflare/node_modules'
if not modules.exists(): modules.symlink_to(source/'backend/cloudflare/node_modules',target_is_directory=True)
print(json.dumps({'source_commit':commit,'archive_sha256':hashlib.sha256(archive).hexdigest(),'destination':str(destination)}))
