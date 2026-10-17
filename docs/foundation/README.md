# Chromium foundation feasibility — task #2

Recommend **full upstream Chromium with a small Surf patch set**. The pinned
155.0.8059.84 reference binary runs the unmodified Claude 1.0.101 extension with
its original ID, starts its MV3 worker, opens a real side-panel context, and
passes the tested browser API operations on Linux. This establishes a viable
foundation for personal-use interoperability. It does **not** establish
authenticated Claude operation or a working Surf source build.

- [Architecture decision and platform/build handoff](architecture-decision.md)
- [Claude compatibility matrix and remaining acceptance gates](claude-compatibility.md)
- [Reproduction instructions](../../probes/claude/README.md)
- [Exact candidate, release status, and downloaded binary hash](evidence/candidate.json)
- [Pinned-version Linux runtime results](evidence/runtime-cft-155.json)
- [Older installed Chromium baseline](evidence/runtime-system-chromium.json)
- [Manifest facts, bundle hashes, and static symbol locations](evidence/claude-static.json)
- [Host measurements](evidence/host-preflight.txt) and [incomplete checkout record](evidence/checkout-attempt.txt)

All observations were made on 2026-10-17. The source compile belongs to #5 by
coordinator direction. macOS checks require a Mac/Xcode runner. Account login,
store installation/update, and Claude Desktop/Code integration remain #14
acceptance gates. Only `docs/foundation/` and `probes/claude/` are deliverables;
ignored `.local/` data contains downloaded vendor packages and scratch profiles,
not source intended for integration.
