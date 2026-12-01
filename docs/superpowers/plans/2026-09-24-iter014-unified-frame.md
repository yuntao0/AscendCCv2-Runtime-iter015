# iter014 unified frame implementation plan

> For agentic workers: use superpowers:subagent-driven-development for the bounded device and route/test tasks; root implements shared Host storage and both queues. Preserve all earlier uncommitted iter014 changes. Final commits are made only by root after paired verification.

**Goal:** Common aligned frames and packed completion for small and large secure copies, with one allocation per side and strict native wire ceilings.

**Architecture:** The approved wire contract is shared by Runtime and AICPU. Small retains one task; large retains two Device slots, four Host frames and Device-shared crypto/mover executors. Descriptor initialization batches through existing storage.

**Tech Stack:** C++14 Runtime, C++17 AICPU, paired CPU fixtures, OpenSSL, Debug and UBSan.

**Spec:** `docs/design/features/secure-dma-iter014-unified-frame.md`.

## Global constraints

- Existing isolated iter014 worktrees; no reset of prior changes, no artifacts in the Obsidian vault.
- 64-byte frame header/alignment; 128-byte descriptors; terminal word is the last Device request access.
- Count header/padding within native 64/256 MiB ceiling; no old-layout/plaintext fallback.
- Preserve compact small scheduling and large cancellation/replay ownership; two operator exports only.

## Task 1: Protocol and device

Files: mirrored whole_copy_protocol.h/frame.h; AICPU whole_copy_device.inc and operator tests.

- [x] Add regression refusing old magic and checking 64-byte frame/data alignment and packed errors; show red on the old device protocol.
- [x] Implement exact spec field offsets, frame helpers and single-frame operator for both fast/profile. Keep CTR1/AES unchanged.
- [x] Check tag/round/length/direction and zero padding; consume D2H nonce and round without wrap; finish via one `PublishDoubleWord`.
- [x] Run AICPU Debug/UBSan including terminal page-revocation and nonce/round failure tests; review against spec.

## Task 2: Shared Host storage and queue migration (root)

Files: new header-only `secure_dma_storage.h`, whole_copy.cc, large_copy.cc.

- [x] Add paired assertions for 1 Device/1 Host allocation and classify every Driver transfer; demonstrate old allocation/call layout fails.
- [x] `CopyStorage` computes overflow-safe layout, allocates aligned blocks, initializes descriptors in bounded batches, and releases raw bases with quarantine support.
- [x] Replace small and large allocation/crypto/transfer with common frames and packed completion; retain admission, active work, dependency, generation and graph ownership gates.
- [x] Skip D2H polling with no Host capacity; publish READY before waiting on prior Host delivery where safe; keep final delivery dependent.
- [x] Run paired eager/graph/cancel/worker regressions and review lifetime fences.

## Task 3: Routing and tests

Files: Engine/route/transfer/log headers and implementations; native API extraction fixtures; Runtime tests/stubs.

- [x] Add failing 64/256 MiB inclusive-wire and nonaligned threshold boundary cases.
- [x] Derive B=min(T,M-64), C=aligned B; select from original request before native loops. Preserve unsecured behavior and strict configuration errors.
- [x] Adapt Driver observation to the new frame/descriptor identifiers, not payload-size guesses. Update allocation/nonce assertions without deleting coverage.
- [x] Verify zero padding, input/output guards, single allocations, batched initialization and no nonce/status microcopies in small/large/eager/replay.

## Task 4: Integration and delivery

- [x] Run complete Runtime Debug/UBSan and AICPU Debug/UBSan with warning-as-error; inspect logs and protocol mirror.
- [x] Independently review host lifetime, route/native limits and operators. Fix material findings with regression checks.
- [x] Replace stale report/design/README statements with final behavior, call counts and native-boundary examples; record actual limits of CPU evidence.
Delivery after this verified plan snapshot: stage only iter014 assets, inspect staged diff, commit both repositories and ordinary-push the authorized remote `iter-014`; Git and the local execution ledger record the final hashes/status.

## Decisions / evidence

- User explicitly accepted 256 MiB payload requiring two frames when the 64-byte header counts toward 256 MiB.
- User confirmed memory/interaction optimization applies equally to small and large; the prior small-byte-freeze is superseded for protocol/storage adaptation, not for introducing pipeline complexity into small.
- Baseline before this change: Runtime 20/20 Debug and UBSan; AICPU 4/4 Debug and UBSan. These are not evidence for the new protocol.

## Final verification evidence

Runtime Debug21/21 (9.82s), UBSan21/21 (12.26s); AICPU Debug5/5 (3.05s), UBSan5/5 (4.76s), zero warning/error in four build logs. Three read-only reviewers found no material functional issue. Eager round and selected-pipeline failure diagnostics were corrected after both regression assertions failed, re-reviewed, and included in the final Runtime runs. Protocol mirrors, C++14 header syntax, fast object clock/profile exclusion and exactly two exports checked. CPU fixtures do not establish full CANN integration, real DMA coherence or performance.
