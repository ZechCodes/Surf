# Surf desktop foundation

Surf starts from full upstream Chromium with a small reviewed patch set. This
repository owns the overlay, pinned build inputs, scripts and evidence. The
initial source build and macOS execution are pending; the evidence imported
from task #2 measures reference binaries, not a built Surf application.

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
