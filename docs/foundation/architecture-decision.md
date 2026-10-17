# ADR: preserve the full Chromium browser layer

Status: proposed for review, with Linux reference-runtime evidence.
Date: 2026-10-17. Owner: task #2; implementation handoff: #5 and #14.

## Decision

Base Surf on upstream `chromium/src`, retaining browser profiles, extension
services, browser permissions, tabs/groups, the side-panel coordinator, sandbox,
and site isolation. Keep Surf changes concentrated in browser UI, branding,
configuration, and packaging. Do not replace the browser layer with an embedded
renderer or simulate extension APIs in application JavaScript.

The initial source pin is **155.0.8059.84**, commit
`5869fe313571d75152b77813cf0a4ee26a4e6df0`, from
[`chromium/src`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.84).
ChromiumDash identified this as Linux Stable. Google's
[October 15 release](https://chromereleases.googleblog.com/2026/10/stable-channel-update-for-desktop_01886704284.html)
confirms Linux .84 and Windows/macOS .84/.85, including ten security fixes.
This is a maintained stable starting point as checked on October 17, not a
permanent freeze. Check release/security status again before building a release.

## Alternatives

| Base | Extension fit | Linux/macOS and update burden | UI tradeoff | Decision |
| --- | --- | --- | --- | --- |
| Full Chromium | Preserves the actual browser extension framework. Exact revision's Chrome for Testing binary passes the scoped Claude probes. Unbranded Surf and CWS still require verification. | Both supported upstream; Surf owns packaging, patch rebases, and timely security releases. Heavy source builds. | Native Views/C++ work is substantial; existing browser UI/permissions remain usable. | Select: best control over the features Surf must retain. |
| Brave derivative | Full Chromium browser lineage and existing store integration; not runtime-tested here. Claude's missing-sidePanel message names Brave, but official Claude support still excludes it. | Actively maintained: v1.97.59 published October 16, based on Chromium 155.0.8059.85. Linux/macOS packages and Chromium upgrades already exist; Surf would track both Brave and Chromium. | Existing browser UI helps, but removing/reworking Brave-specific features expands patch and service dependencies. | Credible fallback; no demonstrated advantage for Surf's minimal patch goal. |
| CEF | Modern CEF has a Chrome browser layer and extension integration; do not claim it cannot load extensions. Claude sidePanel, tab-group semantics, native host lookup, store and auth integration are untested. | Linux/macOS binary distributions reduce initial compilation work. Surf must update CEF and verify its Chromium version/security lag. | Embedding API helps application integration; a browser-quality custom shell still needs correct browser UI/service ownership. | Defer: adds an integration boundary without proving this required extension surface. |
| Electron | Officially offers a subset of extension APIs; arbitrary CWS extension compatibility is a non-goal. Its documented surface does not cover this MV3/browser-UI requirement as a whole. | Convenient Linux/macOS distribution; app still owns Electron security updates and packaging. | Fast web UI, but rebuilding sidePanel/tabs/debugger integration would be a separate compatibility project. | Reject for this requirement. |

Sources: [Brave release](https://github.com/brave/brave-browser/releases/tag/v1.97.59),
[Brave source](https://github.com/brave/brave-core),
[CEF architecture](https://github.com/chromiumembedded/cef/blob/master/docs/architecture.md),
[CEF distributions](https://chromiumembedded.github.io/cef/general_usage),
[Electron extension contract](https://www.electronjs.org/docs/latest/api/extensions).
The tradeoff assessments are engineering judgments, not vendor guarantees.

## Proposed platform contract

| Platform | Proposed scope | Evidence here |
| --- | --- | --- |
| Linux x86_64, Ubuntu 24.04 LTS | Primary packaged target; GNOME Wayland and X11 validation | Not run on Ubuntu. Existing host is Arch-derived Omarchy; runtime probes are headless. |
| Linux x86_64, Arch/Hyprland Wayland | Secondary smoke coverage; rolling distribution, no fixed version guarantee | Host resource preflight only; no compositor/UI claim from headless tests. |
| macOS arm64 | Candidate runtime floor 13.0; release test matrix depends on available Mac runners | Source floor verified, no Mac build or launch. |
| macOS x86_64 | Pending product support-cost choice | No artifact or runtime evidence. Do not promise support. |

The candidate's
[`mac_sdk.gni`](https://chromium.googlesource.com/chromium/src/+/5869fe313571d75152b77813cf0a4ee26a4e6df0/build/config/mac/mac_sdk.gni)
sets deployment and launch floors to 13.0; the official SDK is 26.5 / build
25F70. [`mac_sdk_overrides.gni`](https://chromium.googlesource.com/chromium/src/+/5869fe313571d75152b77813cf0a4ee26a4e6df0/build/config/mac/mac_sdk_overrides.gni)
sets the SDK minimum to 15. The SDK requirement is distinct from the runtime
floor. A native arm64 Mac with APFS, a suitable Xcode installation, its SDK,
accepted Xcode license, Git/Python/depot_tools, and build storage is required.
The host macOS version must support the selected Xcode; this spike did not
validate an exact Xcode/host pairing. Signing/notarization credentials and a
release updater are later packaging prerequisites, not needed for a local
unsigned launch. See [upstream Mac build instructions](https://chromium.googlesource.com/chromium/src/+/main/docs/mac_build_instructions.md).

## Build resources and measured evidence

The initial Linux measurement was 32 logical CPUs, 125 GiB physical memory,
79 GiB available, 251 GiB swap, and 740 GiB free workspace storage. It exceeds
the upstream Linux minimum of 8 GB RAM and 100 GB disk. Use a supported Ubuntu
builder for reproducibility; this Arch host may need dependency adjustments.
[Upstream Linux instructions](https://chromium.googlesource.com/chromium/src/+/main/docs/linux/build_instructions.md)
describe dependencies, hooks, GN and `autoninja`.

Planning estimates, **not measured build results**: allocate 250–350 GiB per
source/build workspace, 64–128 GiB RAM and 16–32 logical CPUs; reserve several
hours (initial budget 2–8 hours) for a clean local compile and dependencies.
Keep separate storage for symbols/release outputs. Mac planning budget:
32–64 GiB unified memory and at least 250 GiB free APFS space. Measure elapsed
time, peak memory and output size in #5 before using these estimates for CI cost.

| Check | Result | Interpretation |
| --- | --- | --- |
| Installed Arch Chromium 152.0.7977.82 | Fresh-profile extension API probe completed; 329 ms to CDP, 9,296 ms total | Older discovery baseline; not source pin verification. |
| Official Chrome for Testing 155.0.8059.84 | CDP reports exact revision `5869fe…6df0`; 275 ms to CDP, 10,142 ms total | Same-version reference-browser evidence; Google test binary, not unbranded Surf. |
| Linux source checkout/build | Sync started, then stopped per coordinator direction; no compile | Neither a hardware blocker nor a successful build. Full bootstrap is #5. |
| macOS source build/launch | Unverified | No macOS hardware/Xcode runner available. |

Runtime JSON records launch-to-CDP time and total probe time. The final two
probes ran concurrently. These are single warm-machine observations, not
startup benchmarks or build timings. Both
runs use full Chrome headless mode, a fresh profile, remote-debugging **pipe**,
and `--site-per-process`. `chrome://sandbox` reports namespace and seccomp-BPF
sandboxing; `chrome://process-internals` reports Site Per Process. Renderer
processes report `NoNewPrivs: 1` and `Seccomp: 2`. Normal unsandboxed broker/
browser processes are not evidence that every child is sandboxed. No sandbox,
web-security, or site-isolation disabling switches were used.

Captured stderr includes software-WebGL deprecation/performance messages and
Google push-registration errors. The tested APIs still completed. GPU/WebGL,
Google push services and visible OS notifications are not validated by this
run; no suggested unsafe rendering flag was enabled to suppress those logs.

## #5 implementation handoff

1. Recheck maintained stable/security release status; retain the pin or record
   the reason and new SHA before updating it. Do not base Surf on the older
   installed 152 binary.
2. Reuse this workspace's `probes/claude/.local/depot_tools` if useful; its SHA is
   in `evidence/candidate.json`. The partial `probes/claude/.local/chromium`
   contains only `.gclient` and an initialized `src` Git directory (88 KiB at
   stop). It has **no useful checked-out Chromium source**. It is not an offline
   cache; a normal source transfer is still needed. No background sync remains.
3. In #5's managed build directory, sync source and dependencies at the exact SHA,
   install build dependencies, run hooks, and build `chrome`. Suggested initial
   development arguments (validate against the pin): `is_debug=false`,
   `is_component_build=true`, `symbol_level=1`, `is_official_build=false`,
   `is_chrome_branded=false`. Use native `target_cpu="x64"` on Linux and
   `target_cpu="arm64"` on Mac. These are development builds, not release settings.
4. Record the complete command, toolchain/depot_tools SHA, GN arguments,
   dependency lock state, wall time, peak memory, disk usage, output hash and
   actual browser revision. Launch the produced binary with a separate profile;
   rerun these probes, then verify real Wayland/X11/macOS UI.
5. Keep the existing browser security/extension UI. Give Surf its own profile,
   application identity and updater; never point it at a live Chrome profile.
   Browser branding must not change Claude's extension ID or OAuth redirect.

## Update strategy

Use a small, ordered, documented patch series over a pinned stable commit and
its DEPS. Track upstream stable security releases daily; proposed operating
target is same-day triage and a validated security update within 48 hours,
with urgent exploited issues prioritized. This is a staffing commitment to
confirm, not a capability already implemented. Avoid long-lived feature
branches that accumulate engine changes. Trial each next milestone in CI
before stable promotion; rebase UI patches, then run browser regression,
extension probes, signed-install/update and profile-migration checks.

Record binary provenance and extension hashes per run. The live store can
update independently of the browser; test both a retained known CRX and the
current store package, with explicit review when the hash changes. Do not pin
users forever to an old extension. Rollback design must account for profile
schema changes; do not silently launch an older binary on a migrated profile.

## Source, licenses, and services

Chromium's [top-level license](https://chromium.googlesource.com/chromium/src/+/5869fe313571d75152b77813cf0a4ee26a4e6df0/LICENSE)
is BSD-style; third-party components have their own notices/licenses. Preserve
generated credits and audit the release's actual dependencies. Brave's added
code uses [MPL 2.0](https://github.com/brave/brave-core/blob/master/LICENSE),
CEF has a BSD license, and Electron's framework uses
[MIT](https://github.com/electron/electron/blob/main/LICENSE), each in addition
to bundled dependencies. The proprietary Claude extension is fetched locally
for inspection; its bundles and CRX are not deliverables or assumed licensed
for rebundling. This is a source/dependency inventory, not legal clearance.

Build dependencies include Google-hosted source/DEPS, depot_tools, CIPD and
downloaded toolchains/sysroots. Reference tests additionally used Google's
Chrome for Testing archive. Store delivery/update relies on Google CWS and
`clients2.google.com`. Chromium does not confer Chrome's proprietary service
credentials: [Google API access](https://www.chromium.org/developers/how-tos/api-keys/),
Sync, Safe Browsing setup, proprietary codecs and DRM must be evaluated for
Surf individually. Do not invent a Google service identity or inherit keys
from another browser. Claude service endpoints and telemetry dependencies are
listed in the compatibility report. Surf's own update signing/hosting remains
an explicit operational dependency.
