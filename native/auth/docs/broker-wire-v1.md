# Surf native broker interface v1

Implementation contract for #9/#29/#30, 2026-10-19. This is a strict native
interoperability subset of the accepted backend, not a backend protocol change.
No compatible production broker or registered-device exchange exists in this
workspace. Configuring eight strings/keys does not certify a broker.

Configuration is `<profile>/SurfAuthConfig.json`: `issuer`, `client_id`,
`audience`, `authorization_endpoint`, `token_endpoint`, `revocation_endpoint`,
`api_base_url`, `pinned_jwks`. Endpoint URLs require HTTPS, no userinfo, query or
fragment. Test/invalid/example suffixes and localhost are rejected. No client
secret, dynamic token key URLs, environment credentials or production test mode.

The public native client binds IPv4 `127.0.0.1` at an ephemeral port before
opening the system browser. Redirect is exactly
`http://127.0.0.1:{port}/oauth/callback`. Authorization uses code, S256, random
32-byte verifier/state/nonce, client ID, audience, `openid offline_access`,
required Surf scopes and `max_age=0`. `surf_device_id` is a request hint only:
the broker must independently prove the registered binding before issuing sync
credentials. No refresh parameter can rebind a family. #30 must specify and
review that missing exchange; native does not invent one from bearer claims.

Callback is a bounded HTTP GET on the bound socket, exact path and Host port.
It requires one decoded `state`, `iss`, `code`; state and issuer must equal the
attempt. Any `error` rejects, duplicate query keys reject; extra query keys are
ignored. No callback or tokens are logged. The exact redirect and verifier are
used once for token redemption; the helper process then exits. Nonce is verified
in a mandatory broker ID token. Integration with an actual broker, two different
ports, authorization replay and callback cancellation remains a #30 gate.

Both ID and access JWT protected headers contain exactly `alg`, `typ`, `kid`.
`alg` is `EdDSA`; access `typ` is `at+jwt`, ID `typ` is `JWT`. `kid` must select
one of 1–8 configured public `OKP`/`Ed25519` keys, with no duplicate IDs or private
`d`. Unknown IDs and `local-*` IDs reject. No `jku`, `jwk`, `x5u`, `crit` or other
header fields. Both JWT types use the same pinned broker keyset and issuer.

Access audience is the exact configured API audience; ID audience is the exact
native client ID. `aud` is a single string. `sub` is nonempty and at most 256 UTF-8
bytes; ID and access subjects must match. The ID nonce matches the login attempt.
For both tokens: integer seconds `0 < auth_time <= iat <= now < exp`,
`0 < exp-iat <= 300`; optional `nbf <= now`; zero clock leeway. ID and access
`auth_time` must be equal. Refresh preserves original `auth_time`; lifecycle
actions require fresh authentication within 300 seconds. Extra claims are
ignored. Sync authorization additionally checks exact account/device binding
and `surf:sync`; bootstrap/enrollment require their respective scopes. Claims
never establish a trusted roster or decryption possession.

JSON numeric spelling is `-?(0|[1-9][0-9]*)`, bounded to
[-9007199254740991, 9007199254740991]. `-0` canonicalizes to `0`. Fractions,
exponents, leading zeros, duplicate decoded keys, invalid UTF-8/lone surrogates
and non-ASCII object keys reject. Values can contain valid Unicode. Request and
response cap is 1 MiB; parser nesting cap is 12. This deliberately narrower
domain does not change what ef4a22f accepts.

Token endpoint HTTP 200 JSON requires exact `token_type:"Bearer"`, integer
`expires_in` 1..300, nonempty `access_token` and `refresh_token`; interactive
login additionally requires `id_token`. Extra response fields are ignored. An
access token never substitutes for ID nonce checks. Refresh must return a new
opaque refresh token. Before refresh, a durable pending marker is written;
response loss requires interactive reauthentication, never replay of an old
refresh token. New tokens and clearing that marker commit together in Secret
Service before use. Sign-out fences locally first and reports remote revocation
as confirmed, unconfirmed or not attempted; it does not promise upstream logout.

Errors expose fixed codes only, never provider bodies, JWTs or exception detail.
Tests use generated synthetic keys in memory. `broker-tests` runs positive and
negative fixtures. `auth-wire-check` (test-only, never packaged) accepts one JSON
object per stdin line and emits `{"ok":true}` or a fixed error:

```json
{"config":{},"tokens":{"token_type":"Bearer","expires_in":240,"access_token":"...","id_token":"...","refresh_token":"..."},"nonce":"expected"}
```

Use the eight actual config fields in place of `{}`. For access-only validation,
replace `tokens`/`nonce` with `access_token`, and optionally `subject`, `account_id`,
`device_id` expectations. Inputs are pipes, never command-line arguments.

```sh
cmake -S native/auth -B .local/native-auth -DCMAKE_BUILD_TYPE=Release
cmake --build .local/native-auth --target broker-tests auth-wire-check -j2
.local/native-auth/broker-tests
```
