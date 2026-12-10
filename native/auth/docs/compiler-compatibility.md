# Compiler compatibility successor to 78bdb97

This revision only corrects the browser adapters and their compilation check.
The frozen lifecycle candidate, helper implementation/binary, and original
review evidence are unchanged. Known lifecycle defects remain unresolved.

The write loop now uses a bounded string_view suffix instead of raw pointer
arithmetic. Actions retain their original order in std::array and reject an
out-of-range index. The footer hook takes BrowserWindowInterface*, matching
BrowserView::browser() in pinned Chromium, without a downcast.

The replacement 0005 patch still adds the same four files and touches no shared
GN registration. Its application was checked in an isolated temporary directory
and all four resulting files match the overlay byte-for-byte. Patch identity:
`c7622f656c4302400a99937bcd7d1bff2c2038fc78dd045a08d8641b819ef2ca`.
The production helper remains
`ad9516300ac59820b7a8467d730b0333584e00e262e460999a1feb0fb65c135e`.

The original syntax check used an unrelated crypto-dialog target and did not
establish compilation under the actual UI owning-target/module context. The
revised checker reads each actual UI object command from the shell tree, changes
only overlay include/source and output options, and enforces unsafe-buffer
warnings as errors. No shared tree files or objects are written.

Client syntax check passed. Dialog initially stopped with only a diagnostic-limit
fatal error; repeating that command with unlimited diagnostic count and no color
passed with no diagnostics. These flags do not suppress warnings or errors.
Exact commands/results, including the initial failure, are in
`evidence/compiler-compatibility-check.json`; source/patch identities are in
`evidence/compiler-compatibility-manifest.json`. No full browser build ran here.
The shell owner must still verify the actual owning targets and linked dialog.

Recheck:

```sh
python3 native/auth/tests/check_chromium_adapter.py --chromium-src /path/to/integrated/chromium/src
```

The helper release manifest and other original evidence describe 78bdb97;
they are deliberately not rewritten to describe this compiler successor.
