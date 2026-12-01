# iter014 unified frame design (approved 2026-09-24)

The user approved common small/large memory and interaction optimizations, retaining the small single-job path and the large pipeline, and explicitly accepted counting the 64-byte frame header within the native 64/256 MiB ceiling. This supersedes earlier requirements to keep small protocol source byte-identical, not the requirement to keep small execution compact.

## Wire contract

`WholeCopyDescriptor` remains 128 bytes, aligned to 64. Its new magic is `0x53444d32U`; old layouts are refused. Offsets: magic u32@0, direction u32@4, deviceAddr u64@8 (H2D destination / D2H source), deviceSlotAddr u64@16, totalLength u32@24, frameLength u32@28, nonce[12]@32 (Device D2H seed), status i32@44 (Host abort only), tag u64@48 (descriptor address), round u64@56 (next expected execution, initialized to 1), state u64@64, padding[56]@72. The second cache line contains no other live field.

State constants: `kCopyBlocked=0`, `kCopyReady=1`, `kCopyComplete=2`. `CompletionWord(status)` packs COMPLETE in low 32 bits and result in high 32 bits. `IsComplete(word)` checks the low 32 bits; `CompletionStatus(word)` decodes the high bits. Native ValueWait always waits for the exact READY word (1). Host writes READY only after its preceding frame/abort transfer completes. Device atomically publishes completion with the existing system barrier as its LAST access to any request-owned memory; all outer logs use saved scalars. An abort separately writes descriptor.status then READY and retains unproven Device storage.

`FramePrefix` is 24 bytes: tag u64@0, round u64@8, magic u32@16 (`0x46524d31U`), version u16@20 (1), direction u8@22, reserved u8@23 (0). It precedes the unchanged 40-byte CTR1 SlotHeader. Ciphertext begins at offset 64. Frame base and transmitted length are multiples of 64; padding after ciphertext is zero. FrameSize(plain) returns align_up(plain+64,64), or zero for zero/over-ceiling lengths. Maximum frame is 256 MiB. FrameSeal / FrameUnseal validate exact sizes, alignment, direction, tag and round, call existing SecureSeal / SecureUnseal, and never read beyond business data. Host generates fresh H2D nonce per execution. Device D2H consumes/advances its seed even after crypto failure; Device advances descriptor.round for consumed executions, refuses wrap, and never requires a per-replay metadata reset.

Shared helper signatures (in mirrored `secure_dma_frame.h`, using sibling crypto/protocol headers):

```cpp
std::uint64_t FrameSize(std::uint64_t plainBytes);
std::int32_t FrameSeal(const Key&, NonceSource&, const void* plain, std::size_t length,
    void* frame, std::size_t capacity, std::uint64_t tag, std::uint64_t round, Direction);
std::int32_t FrameUnseal(const Key&, const void* frame, std::size_t used,
    void* plain, std::size_t length, std::uint64_t tag, std::uint64_t round, Direction);
```

## Host storage and routing

Shared `CopyStorage` allocates one Device block (N descriptors + deviceSlots aligned frames + alignment slack), and one Host block (hostSlots frames + alignment slack). Small: N=1, slots=1/1; large: N slices, slots=2/4. Preserve raw bases for Driver free; quarantine entire Device allocation when completion cannot be proven. Capture owns storage until graph teardown proves safe. No stream pool. Initialize descriptors in bounded batches using the first existing Host frame as scratch before activation; no O(N) Host allocation.

T is the frozen sync/async environment threshold, M the actual native ceiling for the direction. B=min(T,M-64). Dispatch the whole original API request: L<=B small, otherwise large. Large C=floor(B/64)*64 (retain B if B<64). Use only this slicing layer. Default C=16 MiB, full frame=16 MiB+64. At M=T=256 MiB, C=256 MiB-64 and a 256 MiB request has two frames. Size parsing remains strict 1..256 MiB, no silent fallback. Preserve unsecured native paths.

H2D: FrameSeal -> one frame upload -> READY -> completion polls; no separate nonce/status transfer. D2H: READY -> completion polls -> one frame download -> FrameUnseal. Small retains its single complete job; Device production may begin before a prior Host destination dependency completes, but delivery must wait. Large keeps N compute workers + one shared mover, active/generation fences, ordered H2D publication and D2H download-before-reuse. Do not poll D2H when no Host buffer is available. Minimum per frame: 2+P Driver calls (P>=1); initialization K additional calls per eager request or capture, not per replay.

## Delivery and verification

Both fast/profile exports use this same device protocol. Fast remains error-only/no timing. Delete old interop paths/constants and update docs/log fields (requested threshold, effective limit, plain slice and wire frame). Test packet boundaries, old-layout rejection, nonce/round/padding, terminal lifetime, whole-call native routing, exact transfer categories, single allocations, eager/graph concurrency/cancellation/partial failure. Run complete Runtime and AICPU Debug/UBSan, review both worktrees, then commit and push the already authorized iter-014 branches. No deployment or hardware performance claim.
