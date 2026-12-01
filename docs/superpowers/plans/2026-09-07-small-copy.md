# iter-006 small-copy implementation plan

> **For agentic workers:** Use focused parallel implementers for the independent protocol and executor units; the controller integrates memory ownership and the Engine, then requests a whole-change review.

**Goal:** Reduce repeated setup work for H2D/D2H, with D2H latency as the primary workload, while retaining stream completion and per-request memory ownership.

**Architecture:** Each Runtime Device shares a cooperative Host executor and a 4 MiB idle-cache budget. Each Context Engine owns its key and a separate buffer cache; requests and buffers never migrate between Contexts. In-flight requests hold exclusive memory; a request makes bounded protocol steps and yields while its device peer is not ready. Captured nodes retain their stable channel and serialize reuse of that channel across replays.

**Tech Stack:** C++14, existing internal Driver APIs, OpenSSL AES-256-CTR, existing AICPU CTR wire protocol.

**Spec:** User-approved design in this task: long-lived resources, request-exclusive borrowing, completion-gated reuse, constant Host workers, single-chunk short transfers, fresh nonce per transfer/replay.

## Global constraints

- Work in the original Runtime/AICPU checkouts on `iter-006`; no extra checkout or CTR repository.
- No acceptance repository changes or deployment to the real machine.
- Runtime pushes target `private`, never public `origin`.
- No new dependency on BAR mappings, Host-mapped AICPU memory, or alternate operator dispatch.
- Preserve `[callback][operator]` stream ordering and the graph channel ABI.
- Buffers must not be freed or reused without proof the device stopped, except when no device task was ever submitted.
- No persistent build products in the repositories or Obsidian vault.

## Task 1: Chunk planning and cooperative protocol

Files: `secure_dma_transfer.cc`, `secure_dma_ctrl.cc`, new `secure_dma_host_progress.h/.cc`, `tests/secure_dma_host/test_host_progress.cc`.

Interface: `HostProgress(plan, resources, context)`, `bool Step()`, `bool Waiting() const`, `const TransferOutcome &Outcome() const`.

- [x] Reproduce the default 16/64/256 KiB over-fragmentation and assert one chunk; explicit smaller chunk overrides still split.
- [x] Test that a step waiting on a peer returns immediately and other requests can progress.
- [x] Test both data directions, chunk tails, refusal/timeout, and completion proof.
- [x] Implement bounded protocol stages; preserve the blocking reference helper.
- [x] Initialize header and all chunk states in one transport write; test reuse starts with empty states.

## Task 2: Constant-worker executor

Files: new `secure_dma_executor.h/.cc`, `tests/secure_dma_host/test_executor.cc`.

Interface: `ProgressTask::Step()/Waiting()`, `ProgressExecutor::Start(workers)`, `Enqueue(shared_ptr<ProgressTask>)`, `Wake()`, `Shutdown()`.

- [x] Test one blocked request cannot starve a ready request, and the same request cannot run on two workers.
- [x] Test shutdown drains and prevents new submissions.
- [x] Implement fair rescheduling and condition-variable idle waits, with bounded delayed polling for waiting requests.

## Task 3: Buffer cache and Engine integration

Files: new `secure_dma_memory.cc`, updated `secure_dma_runtime.h/.cc`, `secure_dma_engine.h/.cc`, standalone fake-driver and engine tests.

- [x] Test warm buffer reuse, concurrent lease exclusivity, size classes, cold allocation failure and bounded idle cache.
- [x] Test that unsubmitted allocations are freed safely and uncertain device completion never returns an allocation to the cache.
- [x] Move memory implementation out of dispatch adapter; expose a per-Context `TransferMemoryPool`.
- [x] Retain 4/16/64 KiB single-chunk buffers, cap cached bytes; oversized transfers retain uncached allocation.
- [x] Replace detached per-transfer threads with `ProgressTask` requests; callback activation must preserve stream order.
- [x] Move graph replay preparation onto the executor and serialize channel publication/cleanup per captured node.
- [x] Keep fresh seeds, clear old control words before publication, and return leases after Host cleanup and device-stop proof.
- [x] Test production Engine paths with fake Driver/Dispatch: sequential reuse, multi-stream D2H, delayed callbacks, repeated graph replay, submission failures and shutdown.

## Task 4: Build, regression and review

- [x] Wire new sources into runtime/v200/tiny/cmodel variants and add standalone CMake host checks within Runtime.
- [x] Run warning-as-error host builds, CTest, AICPU operator regression and CTR backend comparisons.
- [x] Review ownership, graph overlap, error cleanup and every new source-list entry.
- [x] Commit and push the completed `iter-006` change to the private feature branch; do not merge it to main.

## Validation boundary

The standalone suite exercises actual protocol, memory adapter and Engine code against a fake Driver/Dispatch. It proves local behavior, not CANN scheduling or true device latency. Report full Linux/CANN build and performance as unverified until real-machine validation.
