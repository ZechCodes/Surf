# Account dialog worker wait compatibility

Compiler successor 1c1c8d1 aborts at runtime when the account dialog's helper
completes. The shell's disposable-profile stderr identifies SIGABRT and the
AssertBaseSyncPrimitivesAllowed -> Process::WaitForExitWithTimeout -> Invoke
stack. TaskTracker installed ScopedDisallowBaseSyncPrimitives, while blocking IO
was allowed. The first 32 stderr lines are preserved in evidence.

Pinned source confirms the mechanism: base/process/process_posix.cc:340 asserts
for nonzero wait timeouts, and base/task/thread_pool/task_tracker.cc:457 disallows
sync primitives unless the task carries the separate trait. MayBlock covers pipe
IO but not that process wait. No systemd core was available for PID 3046707; the
bounded kernel journal search showed no OOM kill. No core extraction was needed.

This narrow successor adds WithBaseSyncPrimitives alongside MayBlock on only the
existing worker task. It retains the 2-second exit wait, 240-second request limit,
UI callback handling and IO limits. The pinned API documents this trait for process
waits. Although deprecated, it remains supported; the scoped alternative requires
a shared friendship change outside this dedicated adapter's ownership.

Client syntax compilation with the actual UI target flags and unsafe-buffer errors
passed; exact command/source hash is in runtime-traits-check.json. Replacement
0005 patch reproduces the four overlay files exactly and git diff --check passes.
Patch SHA-256: 7afac5fd490875952ac38faa370c3a18171c867ddaa385ad7f89dea373ff2c40.
Helper SHA-256 is unchanged: ad9516300ac59820b7a8467d730b0333584e00e262e460999a1feb0fb65c135e.

The shell owner must rebuild and rerun the real dialog before claiming the abort
resolved in runtime. No full browser build or dialog launch ran here. No lifecycle,
key-store or helper source changed; existing lifecycle findings remain unresolved.
Original commits and previous evidence are preserved.
