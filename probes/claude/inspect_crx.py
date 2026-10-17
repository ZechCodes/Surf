#!/usr/bin/env python3
"""Fetch/inspect the pinned public Claude CRX; retain vendor code only in .local.

No package dependencies. Does not authenticate, modify vendor code, or claim to
verify Google's CRX signatures. HTTPS provenance, SHA-256 and public-key-derived
identity are recorded separately from runtime loading.
"""
import argparse
import base64
import datetime
import hashlib
import io
import json
from pathlib import Path
import re
import stat
import struct
import tempfile
import urllib.request
import zipfile

EXTENSION_ID = "fcoeoabgfenejglbffodgkkbkcdhcgfn"
EXPECTED_SHA256 = "c903bbd649dd9907f55888c904693d8b113ddbca0e2fb33b39c75c41857fee2b"
URL = ("https://clients2.google.com/service/update2/crx?response=redirect"
       "&prodversion=150.0.0.0&acceptformat=crx3&x=id%3D" + EXTENSION_ID + "%26uc")
PATTERNS = ["launchWebAuthFlow", "getRedirectURL", "connectNative", "sendNativeMessage",
            "sidePanel.setOptions", "sidePanel.open", "unsupported_browser", "code_challenge",
            "REDIRECT_URI", "com.anthropic.claude_browser_extension",
            "com.anthropic.claude_code_browser_extension", "navigator.userAgentData",
            "navigator.brave", "chrome.system.display", "chrome.identity.getAuthToken"]


def inspect(data, destination):
    if len(data) < 12:
        raise ValueError("Truncated CRX")
    magic, version, header_size = struct.unpack("<4sII", data[:12])
    if magic != b"Cr24" or version != 3 or 12 + header_size >= len(data):
        raise ValueError("Expected CRX3")
    archive = zipfile.ZipFile(io.BytesIO(data[12 + header_size:]))
    if sum(i.file_size for i in archive.infolist()) > 100 * 1024 * 1024:
        raise ValueError("Unexpected expanded package size")
    for info in archive.infolist():
        path = destination / info.filename
        if not path.resolve().is_relative_to(destination.resolve()):
            raise ValueError("Unsafe archive path")
        if stat.S_ISLNK(info.external_attr >> 16):
            raise ValueError("Symlinks are not expected in the extension")
    archive.extractall(destination)
    manifest_bytes = archive.read("manifest.json")
    manifest = json.loads(manifest_bytes)
    key_hash = hashlib.sha256(base64.b64decode(manifest["key"], validate=True)).hexdigest()[:32]
    derived_id = "".join(chr(ord("a") + int(c, 16)) for c in key_hash)
    if derived_id != EXTENSION_ID:
        raise ValueError(f"Unexpected extension ID: {derived_id}")
    inventory, matches, file_hashes = set(), [], {}
    for file in sorted(destination.rglob("*.js")):
        content = file.read_bytes()
        text = content.decode("utf-8")
        name = str(file.relative_to(destination))
        file_hashes[name] = hashlib.sha256(content).hexdigest()
        inventory.update(re.findall(r"(?<![\w.])chrome\.[A-Za-z_$][\w$]*(?:\.[A-Za-z_$][\w$]*)*", text))
        for pattern in PATTERNS:
            offsets = [m.start() for m in re.finditer(re.escape(pattern), text)]
            if offsets:
                matches.append({"file": name, "pattern": pattern, "character_offsets": offsets})
    # Do not republish implementation bundles or embed large source excerpts.
    facts = {k: v for k, v in manifest.items() if k not in ("key", "description", "icons")}
    return {"retrieved_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "source_url": URL, "crx_sha256": hashlib.sha256(data).hexdigest(), "crx_bytes": len(data),
            "manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
            "derived_extension_id": derived_id, "manifest": facts,
            "signature_verification": "not performed by this parser; runtime uses unpacked extension",
            "js_sha256": file_hashes, "chrome_symbol_inventory": sorted(inventory),
            "inventory_caveat": "Lexical candidates, not an AST/call graph: strings may match, aliases and computed calls may be missed.",
            "static_matches": matches, "offset_unit": "Python Unicode character index; not line or byte offset"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--crx", type=Path, help="Use an existing CRX instead of downloading")
    parser.add_argument("--allow-new-version", action="store_true", help="Explicitly inspect a changed store package")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    local = Path(__file__).resolve().parent / ".local"
    local.mkdir(exist_ok=True)
    crx = args.crx or local / "claude.crx"
    if not args.crx:
        with urllib.request.urlopen(URL, timeout=60) as response:
            data = response.read(30 * 1024 * 1024 + 1)
        if len(data) > 30 * 1024 * 1024:
            raise ValueError("Unexpected package size")
        crx.write_bytes(data)
    data = crx.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest != EXPECTED_SHA256 and not args.allow_new_version:
        raise ValueError(f"Store artifact changed ({digest}); review with --allow-new-version")
    destination = Path(tempfile.mkdtemp(prefix="extension-" + digest[:12] + "-", dir=local))
    result = inspect(data, destination)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({"extension_directory": str(destination), "version": result["manifest"]["version"],
                      "id": result["derived_extension_id"], "sha256": digest, "report": str(args.output)}))


if __name__ == "__main__":
    main()
