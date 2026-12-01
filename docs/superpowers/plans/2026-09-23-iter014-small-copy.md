# iter014 small-copy consolidation implementation plan

> Historical plan: the 2026-09-24 native slicing and separate sync/async limits supersede the shared limit below. See [the current iter-014 report](../../reports/secure-dma/iter-014.md).

> For agentic workers: execute this authorized plan inline with superpowers:executing-plans; use test-driven-development and request an independent review when the implementation is ready.

**Goal:** Retain one whole-packet encrypted path, reject larger copies before staging or task submission, and cover public synchronous and asynchronous H2D/D2H entry points.

**Architecture:** Reuse WholeCopy for packets up to a Context-frozen byte limit. Keep an explicit large-copy submission interface that returns RT_ERROR_FEATURE_NOT_SUPPORT. Synchronous routing submits on the Context default stream and waits for native and Host completion. Existing capture and host-producer restrictions remain fail-closed.

**Tech Stack:** C++14 Runtime, C++17 AICPU, local CMake/CTest Debug and UBSan.

**Spec:** User instructions in this task on 2026-09-23: remove large-copy implementation, retain rejecting interface, retain clean small-copy path, enable synchronous/asynchronous APIs; default 16 MB configurable by environment. 16 MB is interpreted as 16 MiB as stated in the conversation.

## Global constraints

- Work only in iter014-runtime and iter014-aicpu, both based on iter007; preserve unrelated work.
- ASCEND_SECURE_MEMCPY_MAX_BYTES defaults to 16777216, accepts positive decimal bytes through UINT32_MAX; malformed values refuse engine creation.
- Above-limit requests fail before payload allocation, graph attachment or task submission. No plaintext fallback while secure mode is armed.
- Remove chunked planner/progress/control/pool/replay/device code, obsolete flags, dedicated tests and build entries; preserve real WholeCopy completion/lifetime behavior.
- Preserve public zero-length and direction validation semantics supplied by API decorators; H2H/D2D retain normal behavior.
- Continuous 2D uses total width*height with checked multiplication. UVM, strided 2D and unsupported capture shapes remain explicit refusals.
- No product build/hardware performance claim from local tests. Preserve existing CRLF in product files.

## Task 1: bounded WholeCopy and removal of chunked code

- [x] Add a regression in test_whole_copy_pair.cc asserting 16MiB+1 fails without allocations/submissions in eager and capture; run and observe failure.
- [x] Replace TransferPlan with four whole-packet fields; add strict ReadMaxPacketBytes and CopyLarge rejecting interface.
- [x] Reduce Engine to shared executor, registered Dispatch and WholeCopyQueue. Gate eager/capture with the same frozen limit; remove the alternate-path flag.
- [x] Delete chunked-only Runtime/AICPU sources, protocol structures, trace/callback helpers and tests; simplify build lists and device dispatch to the retained protocol.
- [x] Verify default boundary, configured boundary, invalid configuration, unsupported old magics, real device pair roundtrips, replay nonce freshness, and existing completion/error/lifetime tests.

## Task 2: all public H2D/D2H entry routes

- [x] Add route tests with real Engine/WholeCopy and real AICPU reader plus fake Driver/Stream; sync returns only after Host D2H drain, errors propagate, oversize is refused without work.
- [x] Add TryRouteSync and TryRoute2dSync; synchronous adapters use Context default stream and preserve capture rejection. Share direction/engine/UVM/2D checks with async routing.
- [x] Connect MemCopySync, MemCopySyncEx, MemCopy2DSync, and Stars MemcpyHostTask; retain unsupported-platform refusal.
- [x] Route synchronous batch through validated per-item secure sync calls; route David optimized async batch through the shared encrypted loop when enabled. Preserve failure index.
- [x] Audit ACL/RT/RTS wrappers, default-kind resolution and descriptor copies to distinguish real H2D/D2H routes from D2D-only/unsupported entries. Test production API bodies where the local fixture can isolate them.

## Task 3: verification and final report

- [x] Update iter-014.md and AICPU README to describe only final behavior, new flag, entry coverage and unsupported shapes.
- [x] Run Debug and UBSan CTest for both worktrees, protocol mirror checks, CRLF-aware whitespace checks, dead-symbol/build-list scan and independent review.
- [x] Fix any findings; report evidence and real-hardware limitations. Leave working-tree changes uncommitted unless user requests integration.

## Completion evidence

Runtime Debug and UBSan each passed 11/11; AICPU fast and diagnostic builds each passed 4/4 in Debug and UBSan on the final source tree. Independent review P2 (DEFAULT same-side routing after secure arming failure) fixed with RED/GREEN regression and re-reviewed. Mirrored contracts, current CMake references, deleted-source references and original line endings checked. API-body extraction uses a dedicated generated include directory to avoid old build executable names shadowing standard C++ headers. Both worktrees are based on iter007; the user authorized committing the completed changes on 2026-09-23. Full CANN build, deployment and hardware execution were not performed.

## Follow-up: no silent fallback

- [x] Delete both plaintext cipher backends and their source-list entries; reject the old NO_CRYPTO macro and AICPU ON option. Confirm unchanged AES algorithm bodies.
- [x] Parse the master switch without allocation; reject all set values except exact 0/1, cache failures, and poison admission after Engine shutdown. Test extracted production policy/Acquire/Shutdown bodies.
- [x] Stop the batch loop on every nonzero error, preserve the original error and failIdx, and retain Context validity checks and RAII protection. Test the extracted production loop.
- [x] Confirm four production API bodies never call native payload copy after arming failure.
- [x] Complete final Debug/UBSan suites (Runtime 9/9 each, AICPU 4/4 each), static checks and scoped independent re-review. No outstanding substantive findings; no full CANN build or hardware execution.

## Follow-up: operator variants and route/stream diagnostics

- [x] Compile fast (default, errors only, no profiling) and diagnostic (stage timings and normal logs) operators from the same crypto/protocol source. Test both variants in Debug and UBSan and inspect fast object symbols.
- [x] Add opt-in Runtime route and lifecycle logs with copied request, device, Context, caller stream and per-replay identities; keep normal execution quiet by default.
- [x] Distinguish entry stream snapshots from actual ValueWait/operator destination streams at submission; snapshot task identity before send and preserve thread/nested-scope isolation.
- [x] Fix review findings for missing Driver transfer identity and first-replay refusal phase. Final Runtime Debug/UBSan each passed 11/11, including submission-time object retirement and logging regressions. Independent re-review has no remaining substantive findings.
