# iter-007 fixed buffers and STARS mailbox implementation

User-approved scope: each copy owns preallocated Host/Device buffers. H2D runs ValueWait(FULL) then decrypt; D2H runs ValueWait(EMPTY) then encrypt. Host independently prepares/drains. No segmentation, callback-triggered Host jobs, keystream precomputation, iter-005, acceptance changes or device deployment. Same graph never overlaps replay. Preserve multi-card, multi-Context and per-node isolation and observable Host completion semantics. Base Runtime 4f299905; AICPU e7b13850.

## Global Constraints

- Full transfer uses one exclusive ciphertext slot; no 64 KiB selection gate for this path. CTR1 length format bounds still apply.
- EMPTY=0 and FULL=1 are 64-bit states, on a separate 64-byte cache line. Payload completion precedes state publication. Device operator never polls.
- Graph capture allocates and freezes addresses; replay performs no HostMemAlloc/DevMemAlloc. Capture execution activates independent Host jobs before device launch. No overlapping replay.
- Device AES stays iter-004. Host OpenSSL stays unchanged. Fresh H2D nonce per round; D2H nonce initialized randomly per node and incremented locally with overflow refusal.
- Host D2H completion includes plaintext delivery, and stream/event completion must observe it. Failures poison resources and surface errors; no plaintext fallback after partial submission.
- Writes and builds stay outside Obsidian vault; original iter-007 branches are authorized. Do not push public Runtime origin.

## Task 1: Fixed protocol and AICPU operator

Work only in /Users/zhuhuifeng/Projects/AscendCCv2/aicpu (already iter-007). Read this as complete requirements. No subagents. Do not commit until tests pass; commit your own files only, never push.

Add ms_kernels/src/secure_dma/secure_dma_fixed_protocol.h, secure_dma_fixed_device.h/.cc. FixedControlBlock is alignas(64), exactly 128 bytes: uint32 magic=0x53444631 (SDF1), uint32 direction, uint64 srcAddr, uint64 dstAddr, uint64 totalLength, uint64 deviceSlotAddr, int32 status, uint32 reserved, uint8 nonce[12], uint32 reservedNonce, uint64 state at offset 64, uint8 padding[56]. Constants kFixedControlMagic, kFixedEmpty=0ULL, kFixedFull=1ULL. Include existing secure_dma_protocol.h. Static asserts for size/alignment/offsets. Function RunFixedDeviceSide(uint64 anchorAddr,uint64 traceAddr). Entry RunDeviceSide dispatches magic before legacy resolution. Header range and alignment validated before dereference; lengths >0 and <=UINT32_MAX, pointers no overflow, reserved zero, valid direction. Ciphertext slot uses existing SecureSlotSize / SecureSeal / SecureUnseal CTR1 wire.

H2D invocation expects FULL immediately; observes barrier, checks status and format; verifies slot nonce equals descriptor nonce, decrypts to dst, writes final status then EMPTY as final access. Wrong state returns error immediately (no polling). D2H expects EMPTY; validates status and generates ciphertext from src using descriptor nonce, then increments nonce as a 96-bit big endian integer for next invocation (refuse wrap, never reuse); publishes status then FULL as final access. Do not wait for Host ACK. On error publish terminal opposite state with nonzero status so Host can finish. An incoming nonzero status is a Host abort and must not touch business buffers. Resolve key by same weak SecureDmaResolveKey mechanism and wipe key. Device neither allocates nor starts threads. Empty/full values are constant across replay.

First add meaningful failing device tests, build/run to establish RED; then implement. Test real RunDeviceSide entry in both directions with Host counterparty: tail lengths, >64KiB full slot, two H2D/D2H rounds, D2H nonce changes, wrong state returns promptly, malformed descriptor/slot, missing key, abort leaves dst intact, nonce wrap refusal, legacy suites unchanged. Update official CMake source/single-TU/export manifests and static checks as existing repo requires. Keep protocol header standalone for Runtime byte-identical mirroring.

Build tools /tmp/ascend-ctr-tools/bin/cmake and ctest; OpenSSL /opt/homebrew/opt/openssl@3. Baseline/final builds outside repo/vault. Record exact commands, RED reason, GREEN counts, commit and concerns in task-1-report.md next to this brief. Return only status, commit, test summary, concerns.

## Task 2: Runtime independent Host progress and completion

Work only in /Users/zhuhuifeng/Projects/AscendCCv2/runtime (iter-007), base 4f299905. No subagents. Read runtime-integration-notes.md next to this brief for verified production paths and pitfalls. Own Runtime production code/tests/source lists; parent owns iteration design/report docs and plan. AICPU Task 1 is implemented; mirror /Users/zhuhuifeng/Projects/AscendCCv2/aicpu/ms_kernels/src/secure_dma/secure_dma_fixed_protocol.h byte-identically. Real function RunFixedDeviceSide and same official RunDeviceSide entry now exist; old device code remains unchanged. No AES/iter005, acceptance or true machine edits. No public push. Commit your files once tests pass; report exact RED/GREEN commands/counts, boundaries, commits in task-2-report.md next to brief.


Implement fixed bidirectional queue, real STARS ValueWait dispatch, graph activation hooks and completion tracking. Mirror Task 1 protocol verbatim. Use independent bounded Host worker progress, not stream callbacks. Submit exactly ValueWait + SecureDma for selected copies. Driver sync ciphertext copies in worker are acceptable and must complete before flag publication. Preserve legacy opt-out path. Default new path on supported David online platform/software-SQ graph, with ASCEND_SECURE_DMA_FIXED_BUFFER=0 rollback. Full length bounded by CTR1; unsupported sizes fail closed or explicit legacy routing before any submission.

Integrate graph replay and stream/event synchronization/query completion and teardown. Do not snapshot H2D sources before their producer dependencies; handle graph-internal Host dependencies explicitly or refuse such unsupported capture forms instead of silently corrupting. User source must obey normal async lifetime rules. Add paired Host/real-device tests and meaningful completion tests: late Host drain blocks observed completion, no callbacks, stable graph addresses and allocations across replay, fresh nonces, per-node isolation, >64KiB, errors, partial submission, cancellation and graph destruction.

## Task 3: Integration, documentation and verification

Run both repositories normal tests, Runtime UBSan and AICPU CTR differential/static checks. Update existing iter-007 design/report to describe final two-node protocol, lifecycle, rollback, integration boundaries and exact local evidence. No hardware performance claims. Independent review and fix relevant findings before committing iteration branches. Append project shadow timeline silently before final response.
