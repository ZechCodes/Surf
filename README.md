# Surf desktop foundation

Surf is a fun experiment in pushing as far past my comfort zone as possible
with coding agents. I’m building a browser along the way and burning some
tokens for fun.

Surf starts from full upstream Chromium with a small reviewed patch set. This
repository owns the overlay, pinned build inputs, scripts and evidence. The
Linux source build passes native Wayland and X11-via-XWayland smoke checks and
the reviewed Claude compatibility probe. [Built-Surf evidence](docs/build/evidence/linux-x64/README.md)
records the exact artifact and limits. macOS execution remains unvalidated.
Evidence imported from task #2 measures reference binaries separately.

```sh
python3 scripts/surf.py preflight
python3 scripts/surf.py fetch
python3 scripts/surf.py build --target linux-x64 --jobs 16
./scripts/surf
```

Python 3.11+, Git and upstream platform build dependencies are required. Read
[the build guide](docs/build/README.md) before fetching. All large downloads,
profiles and outputs live in ignored `.local/`. No Google credentials are supplied.
Builds preserve upstream sandboxing, site isolation and extension permissions.

- `build/`: source/tool pins and GN configuration.
- `patches/chromium/`: ordered, reviewable upstream modifications.
- `desktop/chromium/`: browser-specific adapter boundary (implementation pending).
- `contracts/`: platform-neutral contracts (pending task #4 review).
- `services/`: backend boundary (pending; no Chromium dependencies).
- `tests/fixtures/`: shared fixture boundary (pending contract approval).
- `probes/claude/`: accepted feasibility probes; no vendor bundle is committed.
- `docs/foundation/`: immutable imported #2 decision and measured baseline.

The desktop shell, history and cloud implementations are downstream work. No
unreviewed task #3/#4 proposals are included as accepted contracts.
