# SmallCopy two-word protocol implementation plan

> **For agentic workers:** The controller owns the wire contract and Engine integration. Focused parallel implementers own Host progress and the AICPU operator with their respective tests after the wire contract is frozen. Request an independent whole-change review before committing.

**Goal:** Implement the user-approved single-packet H2D/D2H protocol, reducing eager Host transport calls to 4 / 5 on an immediately-ready successful transfer.

**Architecture:** One immutable 64-byte request descriptor contains two separately written command/event words. H2D uses INPUT_READY -> STOPPED; D2H uses CIPHER_READY -> HOST_ACK -> STOPPED. Existing per-Device workers, per-Context pools and exclusive memory leases remain the owners. New wire magics distinguish SmallCopy while legacy transfers still use the original operator and protocol.

**Tech Stack:** Runtime C++14, AICPU C++17 host test, existing OpenSSL / device AES-256-CTR and Driver transport.

**Spec:** User-approved design in this task, 2026-09-07: remove startup handshake, chunk arrays and hot-path fingerprints; keep D2H plaintext completion and device-stop proof; support both eager and graph with multi-card / multi-Context isolation.

## Global constraints

- Original Runtime and AICPU repositories, existing `iter-006` branches. Push Runtime `private`, AICPU `origin`; do not merge main or touch acceptance/deploy hardware.
- Keep 40-byte CTR slot header and ciphertext encoding. Fresh 12-byte random nonce per request/replay, carried in SmallControlBlock and used once by either producer.
- Host exclusively writes hostCommand after setup; device exclusively writes deviceEvent. STOPPED encodes status in one word and is the device's last memory access.
- Ready publication is a separate ordered operation after ciphertext writes. Do not assume a DMA read of status plus payload is an atomic snapshot.
- Buffers return only after Host retirement plus proven device stop; failed/unproven submissions retain device allocations until reset.
- Default threshold is 65536 bytes, configurable once from `ASCEND_SECURE_DMA_SMALL_COPY_MAX`, 0 disables, allowed 0..65536. Only one-chunk plans qualify; graph freezes this choice at capture.
- No temporary artifacts inside repositories or the vault; builds and reports under /tmp.

## Task 1: Wire contract and device operator

Files: mirrored `secure_dma_small_protocol.h`; AICPU new `secure_dma_small_device.h/.cc`, existing `secure_dma_device.cc`, `ms_kernels/secure_dma_v2.cmake`, new operator test.

Interface: `int32_t RunSmallDeviceSide(uint64_t anchorAddr, uint64_t traceAddr)` accepts direct SmallControlBlock or a Channel carrying kSmallChannelMagic. Graph takes ctrlAddr and clears it; nonce is in the descriptor, not Channel. No hostUp/deviceUp/fingerprint access. Reject malformed metadata or missing key with a terminal deviceEvent. Support Host Abort in both waits. Publish STOPPED only after crypto/key cleanup and all device-buffer accesses.

- [x] Add tests through the actual exported SecureDma entry for H2D, D2H, graph, refusal, abort, wrong header/length, tails and completion ordering; run them against an unimplemented/rejecting handler to observe failure.
- [x] Implement the operator and wire its sources into the shared platform/test source list.
- [x] Run AICPU host CTest with warnings as errors and preserve legacy cases.

## Task 2: Cooperative Host SmallCopy

Files: new `secure_dma_small_progress.h/.cc` and `tests/secure_dma_host/test_small_progress.cc`.

Interface:
```cpp
SmallHostProgress(const TransferPlan&, const TransferResources&, const TransferContext&, const uint8_t nonce[12]);
bool Step();
bool Waiting() const;
const TransferOutcome& Outcome() const;
```

- [x] Test byte-exact H2D/D2H, immediate bounded waits, device errors, malformed slot, abort, timeout and stop-proof handling. Count transport calls after setup: H2D exactly 3, D2H exactly 4, including one payload call.
- [x] Implement one-phase Step with no sleeping. Failure writes Host Abort and attempts a bounded stop wait; no extra diagnostic transport calls on success.
- [x] Run warning-as-error C++14 build and tests.

## Task 3: Engine routing and graph lifecycle

Files: `secure_dma_engine.cc`, four Runtime source lists, host CMake and fake Dispatch/Driver tests.

- [x] Initialize a SmallControlBlock in one write; route based on one-chunk size and configured limit. Preserve legacy route with threshold 0 and oversized/multi-chunk input.
- [x] Generate one fresh 12-byte nonce and select SmallHostProgress; no business-source access before callback activation.
- [x] Capture kSmallChannelMagic; publish only ctrlAddr for small replays because nonce lives in the descriptor. Prepare the matching failure descriptor and reuse existing serialized round/refusal/quarantine rules.
- [x] Extend fake-device execution for small protocol and test production Engine multi-stream, multi-card, different Context keys, close-one/keep-one, both replay directions, fresh nonce, memory failure and delayed refusal.
- [x] Check H2D=4 / D2H=5 eager transport calls under a controlled immediately-ready peer, size threshold routing, and both legacy/small CTest variants.

## Task 4: Integrated verification, review, delivery

- [x] Run Host and AICPU CTest, mirrored wire comparison, build-source list checks, UBSan and CTR backend regression. Exercise actual device and Host code together if the standalone boundaries permit it.
- [x] Review publication order, terminal error handling, callbacks, Context teardown, graph rounds and all failure ownership paths; fix actionable issues and rerun covering tests.
- [x] Update protocol documentation and test instructions with configurable threshold, call counts, graph overhead and paired-artifact requirement.
**Delivery:** Commit and push both iter-006 branches after the checks above; record the exact SHA pair in the delivery message. Real Linux/CANN execution and latency remain unverified.

## Verification record

- Host C++14 warnings-as-errors CTest: 14/14 passed; UBSan: 14/14 passed. Includes 17 SmallHostProgress cases and a 128-transfer actual Host/device state-machine pairing.
- AICPU C++17 warnings-as-errors CTest: 3/3 passed; UBSan: 3/3 passed. SmallCopy actual-entry suite: 289 checks, including malformed anchor alignment/range and STOPPED page revocation.
- OpenSSL versus ARM AES CTR: 103 checks passed. Small wire headers are identical; all four Runtime source lists and the shared AICPU manifest include the new implementation exactly once.
- TDD failures established before implementation; the later misaligned-anchor regression also failed under UBSan before the entry guard was added.
- Independent production-code review found no further actionable defect after the anchor guard fix.
