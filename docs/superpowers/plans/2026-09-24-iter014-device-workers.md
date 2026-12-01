# iter014 Device workers implementation plan

> Historical stage record. The later user-approved unified-frame design supersedes the byte-identical small/protocol constraints and old frame geometry below. Final behavior and verification are recorded in `docs/reports/secure-dma/iter-014.md`; commit/push was subsequently authorized.

> Execute this approved design in the existing iter014 worktree. Keep prior uncommitted changes. The coupled scheduler/queue changes are implemented together, then independently reviewed with requesting-code-review.

**Goal:** Each Runtime Device shares N compute workers (default 2) and one dedicated large-copy transport worker; a large request can compute different slices concurrently.

**Architecture:** Preserve ProgressExecutor and the whole-copy path. DeviceServices owns two executors and freezes ASCEND_SECURE_DMA_WORKERS when first created. LargeCopyQueue receives both executors and the compute count. Each round enqueues one transport job and min(N, 4 Host buffers, slice count) crypto jobs. All use the same slice plan and protocol.

**Tech Stack:** C++14, existing Runtime/AICPU paired Host tests, CMake, OpenSSL, Debug/UBSan.

**Spec:** User-approved 2026-09-24 discussion plus docs/design/features/secure-dma-iter014-large-copy.md; the discussion supersedes that document's two-job shared-pool scheduling paragraph.

## Global constraints

- WholeCopy execution, native API slicing, the executor wait policy and both AICPU operators remain byte-identical to the turn baseline.
- No spin, second slice layer, per-stream buffers, new plaintext fallback, or extra per-request threads.
- Positive decimal worker count, default 2, explicit failure for malformed/unstartable settings. Existing shared service retains its frozen count; a new Device service reads the setting.
- H2D publish order remains increasing; D2H releases Device slots after download, not after Host decrypt. Crypto can complete out of order.
- Cancellation and failure wait for every active Host access. Capture keeps buffers per graph/node and protects replay generations.
- Build/scratch artifacts stay outside the vault. No commit or push in this task.

## Task 1: Behavioral regressions (red)

Files: tests/secure_dma_host/test_device_workers.cc, worker_crypto_gate.hpp, worker_large_copy.cc, CMakeLists.txt.

- [x] Test Engine::Create with `ASCEND_SECURE_DMA_WORKERS=0`: assert refusal before submission/allocation; test malformed signs, spaces and overflow plus default/valid cases.
- [x] Build the actual large-copy source with test-only boundary names `SecureSeal -> GatedSeal`, `SecureUnseal -> GatedUnseal`. The gate delegates to the real crypto and can hold selected Host slices; device and small-copy crypto remain untouched.
- [x] Hold two distinct slices at the crypto boundary and require two worker thread IDs; old serialized crypto must fail. Release later slice first; verify no premature Host completion, ordered H2D publication, and exact tail plaintext.
- [x] Hold both crypto workers while an already-ready frame moves, asserting a distinct transport thread progresses. Use Driver boundary observations, not production test hooks.
- [x] Prove Device sharing/freeze and separate Device services by submitting across Engines, then cancelling all held accesses cleanly.
- [x] Run red tests against current implementation and record the actual failure.

## Task 2: Device services and large-copy scheduling

Files: secure_dma_engine.cc, secure_dma_large_copy.h/.cc, test_large_copy.cc.

Interface:
```cpp
LargeCopyQueue(Driver*, uint32_t, const Key&, Dispatch&,
               ProgressExecutor& compute, ProgressExecutor& transport, size_t cryptoWorkers);
```

- [x] Parse/freeze N in DeviceServices; start existing executor with N and transportExecutor with 1. Refuse startup failure and emit worker counts only at info log level.
- [x] Pass both executors and N only to large queue; keep WholeCopy on the existing compute executor.
- [x] Enqueue bounded crypto jobs and one transport job per round. Retain all-enqueue failure cancellation and round guards.
- [x] Split crypto claimed/completed counters. H2D claims a free Host buffer and unique increasing slice under mutex; D2H claims any completed ciphertext buffer and uses its recorded slice. Mark kWorking before releasing the lock. Increment completed only after successful crypto.
- [x] Wake compute and transport executors at cross-stage progress/cancellation; preserve the active-work fence and settle only after all accesses/submissions retire.
- [x] Update direct queue test fixture to pass both executors, then run the red tests to green plus existing eager/graph tests.

## Task 3: Failure, replay and regression verification

- [x] Test out-of-order completion, DMA progress with saturated crypto, cancellation with multiple active crypto steps, enqueue rejection and one-worker operation. Retain existing failure/dependency/finite-admission tests.
- [x] Test captured rounds with multiple crypto jobs and stable allocations; cancellation must prevent reactivation.
- [x] Update info-log tests and design/report/README with N+1 counting, min(N,4) per-request crypto concurrency, same slicing and frozen lifecycle.
- [x] Run complete Debug and UBSan suites; inspect full incremental diff and formatting. Verify frozen files and AICPU baseline hashes unchanged.
- [x] Independently review scheduler/ownership and behavioral tests; fix material findings and re-run affected checks. Mark final validation boundaries explicitly.

## Execution evidence

- Baseline Runtime Debug: 18/18 passed before production edits.
- Red: device_workers_config failed because malformed worker configuration was accepted; device_workers_pipeline failed because the second independently held crypto slice could not enter.
- Final Debug: 20/20, 4.69 s; final UBSan: 20/20, 7.91 s. Both build logs contain no warnings/errors.
- Independent review found no substantive issues; reviewer reran the worker pair, 2/2 passed.
- Core snapshot comparison: only engine.cc, large_copy.cc and large_copy.h changed this turn; native APIs, WholeCopy and ProgressExecutor are byte-identical. No AICPU changes in this task.
- Strict diff check uses cr-at-eol for the repository's existing native API CRLF files.
- This implementation stage did not commit or push. On 2026-09-24 the user subsequently authorized final review and submission of iter014; final verification is recorded in `docs/reports/secure-dma/iter-014.md`. No installation, full CANN product build or hardware performance claim.
