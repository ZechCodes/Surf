# Claude 1.0.101 compatibility spike

Conclusion: **proceed with full Chromium for the personal-use Surf foundation**.
The unmodified distributed extension starts and the scoped APIs work in the
exact-revision Linux reference browser. No concrete client-side brand block
prevented these operations. Authenticated service access, vendor host pairing,
store delivery and a built Surf binary remain unverified; do not market Claude
support from this spike.

## Artifact and evidence boundaries

| Item | Value |
| --- | --- |
| Store identity | `fcoeoabgfenejglbffodgkkbkcdhcgfn` |
| Downloaded version | 1.0.101, MV3, minimum Chrome 116 |
| CRX size | 6,947,866 bytes |
| CRX SHA-256 | `c903bbd649dd9907f55888c904693d8b113ddbca0e2fb33b39c75c41857fee2b` |
| Reference browser | Chrome for Testing 155.0.8059.84, CDP revision `5869fe313571d75152b77813cf0a4ee26a4e6df0` |
| Older baseline | Arch Chromium 152.0.7977.82, revision `d04cdb24d67b081f6cf80200ffc5233f44b61109` |
| Operating environment | Linux x86_64, fresh profiles, full-browser headless mode |
| Install used | CRX retrieved over HTTPS, extracted unmodified, loaded unpacked with its supplied public manifest key |

The [store listing](https://chromewebstore.google.com/detail/claude/fcoeoabgfenejglbffodgkkbkcdhcgfn)
and downloaded manifest agree on the version. The key hashes to the production
extension ID; the same ID appears at runtime. The parser does not cryptographically
validate CRX signatures. Unpacked loading does not exercise signed-store
installation, publisher verification, or update delivery.

Evidence is in `evidence/claude-static.json`, `runtime-cft-155.json`, and
`runtime-system-chromium.json`. Static evidence includes per-JavaScript-file
SHA-256 hashes and character offsets of important code patterns. Its symbol
inventory is a lexical search, not an exhaustive call graph: telemetry strings
can resemble APIs and computed/aliased calls can be missed. Findings below
combine direct code inspection with the explicitly identified runtime checks.

## Reproducible compatibility matrix

Runtime results below apply to both Linux binaries unless stated otherwise.
“Verified” means this specific probe passed, not that every method, lifecycle,
or product workflow in that family is supported.

| Requirement | Static package finding | Runtime evidence | Remaining gate |
| --- | --- | --- | --- |
| MV3 worker | Module `service-worker-loader.js` imports bundled worker | Worker target starts; extension runtime manifest/ID readable | Idle suspension, wake/restart, browser relaunch and extension-update recovery |
| `sidePanel` | Dynamically sets `sidepanel.html`; no manifest `side_panel` default needed | Options roundtrip; actual trusted input click opens `SIDE_PANEL` context | Headed toolbar/shortcut UX, resize, active-tab switching, Surf's future panel integration |
| User gesture enforcement | Opening happens from action/command handlers | Worker/CDP-evaluation call without a valid extension gesture is rejected; actual mouse click on a temporary extension-page probe button succeeds | Preserve normal gesture enforcement; do not bypass it |
| `debugger` | Attach/detach/sendCommand and event handling present | Attach to public example tab, evaluate title through CDP, detach | Screenshot/input automation, conflicting DevTools debugger, blocked URLs and permission UX |
| `tabGroups`, `tabs` | Group, query, update, create/remove/activate/navigation methods present | Create tab; create and title/color group; read it back | Multi-window movement, closure/recovery, background workflow semantics |
| `storage`, managed policy | Local/session use and managed schema declared | Local/session set/get/remove; managed store read | Persistence across restart, managed deployment, migration, encrypted token lifecycle |
| `activeTab`, `<all_urls>`, `scripting` | Broad host grant plus content scripts at start/idle/end | Script executes in public example page and reads origin/title | `activeTab`-only grant not isolated by this broad-permission test; cross-origin frames and user consent |
| `alarms` | Scheduling/keepalive code present | Create/read/clear alarm | Actual firing, restart persistence, sleeping-machine schedules |
| `notifications` | Creates and clears notifications | Permission level is granted | Visible OS notification delivery and clicks, Wayland/macOS integration |
| `webNavigation` | Frame enumeration and navigation listeners | `getAllFrames` returns loaded example page | Safety interception, event sequencing, redirects |
| `declarativeNetRequestWithHostAccess` | Session rule modifies Anthropic request headers | Extension-installed session rule is present with expected platform/version/UA fields | Actual outgoing server request/header acceptance not captured |
| `offscreen` | Offscreen HTML for background work/audio | Create or observe document; `hasDocument` succeeds | Audible output, long-lived background behavior |
| `nativeMessaging` | Connects to two Anthropic host names | Isolated synthetic stdio host returns ping/pong; nonexistent host yields expected error | Real Desktop/Code host discovery, pairing, version negotiation, update behavior |
| `unlimitedStorage` | Declared permission | Granted permission observed | Quota/stress behavior not exercised |
| `downloads` | Download/search/change handling | Empty download search succeeds | Download initiation/completion, prompts and file opening |
| `identity` | `getRedirectURL` and silent `launchWebAuthFlow` | Correct production `.chromiumapp.org` redirect generated | Silent reauthentication, cookies, token exchange and account restrictions |
| `system.display` | **Not declared or referenced as that API in this package** | `chrome.system` undefined in extension context | Not a failure for 1.0.101; recheck on extension updates |
| Action, commands, windows, runtime messages | Badge/action/commands, windows methods, internal/external messaging | Worker and extension-page UI load; login button opens OAuth tab | Toolbar action, Ctrl/Cmd+E, external web messages, window management are not comprehensively tested |
| Authentication entry | PKCE S256, production client/redirect, authorize tab | Login document renders; its real login button opens the expected OAuth authorize URL | Successful login/callback/token refresh, paid-account entitlement, authenticated task |

The help page still lists `system.display` and omits the package's `identity`
permission. Use the downloaded manifest as the version-specific API inventory,
not a reconstructed manifest from help text.

## Identity, login, and browser checks

The production OAuth client is `dae2cad8-15c5-43d2-9046-fcaecc135fa4` with
callback `chrome-extension://fcoeoabgfenejglbffodgkkbkcdhcgfn/oauth_callback.html`.
The bundled production config differs from its development ID/client. Normal
interactive login opens `https://claude.ai/oauth/authorize` in a tab with state,
PKCE S256, requested scopes and the production redirect. Static code exchanges
the authorization code at `https://platform.claude.com/v1/oauth/token` and uses
`https://api.anthropic.com` for authenticated APIs. Silent reauthentication uses
`chrome.identity.getRedirectURL()` and `launchWebAuthFlow`.

The actual interactive entry URL was observed at runtime; evidence records its
parameter names, client and redirect, not random state/challenge values. No
credentials, existing profiles, cookies or tokens were imported. The flow was
stopped before account authentication. There is no `oauth_callback.html` file
in this package, so the configured callback alone must not be presented as
proof of a working completion path. The extension also declares external
messages and content scripts for `claude.ai` and its subdomains. Completion of
the vendor's callback/message flow is an authenticated #14 test, not a reason
to fabricate a replacement callback or skip PKCE.

[Anthropic's installation guidance](https://support.claude.com/en/articles/12012173-get-started-with-claude-in-chrome)
limits official browser support to Google Chrome and requires a paid plan.
Static worker code, however, checks for `chrome.sidePanel` and its missing-API
message names Chrome, Edge and Brave. A separate brand detector recognizes
Edge/Chrome/Chromium for bridge metadata. This is evidence that official policy
and client capability checks are different, not proof that backend policies
allow every derivative. The inspected code has no demonstrated Surf-specific
block; minified/remote code and server-side checks are not exhaustively ruled out.

Preserving the supplied public key when loading unpacked retains the production
ID and origin without modifying vendor JavaScript. It does not grant the
publisher's signing key, store identity, paid entitlement or server approval.
Do not re-key/repack the extension under a new ID, change the OAuth client,
spoof brand responses, or disable account/browser controls to make a test pass.
No such adaptation was needed for the tested surface.

## Native messaging adaptation boundary

The worker attempts `com.anthropic.claude_browser_extension` (Desktop) and
`com.anthropic.claude_code_browser_extension` (Claude Code), with a ping/pong
handshake. The probe's **different** host, `com.surf.foundation_probe`, proves
only browser stdio transport and origin registration. It lives entirely inside
the disposable user-data directory and accepts only the production Claude
origin. It is not an Anthropic host and does not emulate account pairing.

[Native host lookup](https://developer.chrome.com/docs/extensions/develop/concepts/native-messaging)
is browser- and OS-specific. Stock Chrome and Chromium use different default
user/system locations; Surf branding/profile paths can introduce another
location. Existing vendor installers may register only known browsers. The
minimal future adaptation is to register an already-installed genuine host in
Surf's explicit host directory while preserving its absolute executable path,
exact allowed extension origin, user consent and vendor handshake. Verify the
real installation before choosing that adaptation; do not search or copy user
credentials or silently widen `allowed_origins`. This spike changed no global
native manifests and made no Desktop/Code compatibility claim.

## Services and installation assumptions

| Dependency | Role evidenced by package/source | Status |
| --- | --- | --- |
| Google CWS / `clients2.google.com` | Extension distribution/update URL | CRX download works; normal Surf store install/update unverified |
| `claude.ai`, `*.claude.ai` | Login, content scripts, external messaging | OAuth tab entry observed; authenticated web-message flow unverified |
| `platform.claude.com` | OAuth token exchange | Static only |
| `api.anthropic.com` over HTTPS/WSS | APIs and streaming | Static endpoint/DNR evidence; authenticated traffic unverified |
| `bridge.claudeusercontent.com` and staging counterpart | CSP permits remote bridge WebSockets | Static only; staging permission does not prove production use |
| Sentry ingest and Datadog browser intake | CSP permits telemetry endpoints | Static permission, not proof every endpoint is contacted |
| Claude Desktop / Claude Code native hosts | Local product bridge | Synthetic host transport verified; actual products untested |

The probe relies on internet access for `example.com` and login entry. A visible
login document is not a successful account session. Normal store installation,
CRX validation, publisher updates, Chrome service integrations, and unbranded
browser acceptance must all be checked on Surf itself. Personal-use
interoperability remains a plausible goal despite unsupported vendor policy;
there is no basis yet for a general product-support commitment.

## #14 acceptance gates before a compatibility claim

1. Build and launch Surf at the selected revision on each promised platform.
   Run these probes again, with real toolbar action and keyboard shortcut
   checks, process isolation checks, and no security-disabling flags.
2. Install from the normal store path in a fresh Surf profile. Record the signed
   artifact identity, consent prompts, persistence, and an actual store update;
   separately preserve the unpacked diagnostic path for reproducibility.
3. With a consenting paid-account owner, complete normal login/PKCE/callback,
   token refresh, logout/revocation and entitlement errors. Do not attach token
   stores or unredacted auth URLs to task evidence.
4. Execute bounded browser tasks on controlled test pages: read, screenshot,
   click/type, cross-origin frame, tab group, navigation, permission refusal,
   downloads and user interruption. Test worker idle/restart and browser restart.
5. Test genuine Desktop/Code host discovery and pairing on Linux/macOS where
   those products support the workflow. Separate an absent installer registration
   from a host protocol or backend rejection before adapting paths.
6. If the server rejects Surf identity/origin or requires unsupported behavior,
   return the exact response and reproducible trigger for a product decision.
   Keep authenticated functionality labeled unverified until that gate passes.
