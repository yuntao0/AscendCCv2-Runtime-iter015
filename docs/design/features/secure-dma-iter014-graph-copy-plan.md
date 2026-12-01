# iter014 graph large-copy implementation plan

> Historical stage record. The later user-approved unified-frame design supersedes the byte-identical small/protocol constraints and old frame geometry below. Final behavior and verification are recorded in `docs/reports/secure-dma/iter-014.md`; commit/push was subsequently authorized.

**Goal:** Enable captured large H2D/D2H copies with resources retained per graph and original copy node across replays.

**Spec:** [Large-copy design](secure-dma-iter014-large-copy.md), confirmed graph ownership section.

**Architecture:** Extend LargeCopyRequest with CaptureResource lifecycle while retaining the existing eager pipeline. The graph retains two Device payload slots, four Host buffers and per-slice descriptors; each replay gets fresh progress jobs, completion and round identity. Extend graph activation dispatch to recognize these resources without changing WholeCopy behavior.

**Constraints:** Freeze small WholeCopy code, protocol, AICPU and native API loops. One slicing layer, existing independent sync/async limits and native maximum. No plaintext fallback, no per-Stream slot pool, no per-replay buffer allocation. Preserve existing graph shape restrictions and reject overlapping replay. Do not commit or deploy as part of this implementation turn.

## 1. Graph lifecycle integration

- [x] Add failing tests using extracted production CaptureModel methods, exercising non-WholeCopy Host-driven resources, mixed nodes, admission, activation rollback and Host completion.
- [x] Introduce `CaptureResource::RequiresHostActivation() const`, defaulting to `IsWholeCopy()`; LargeCopyRequest overrides true. Extend CaptureModel checks and activation to this predicate, retaining exact WholeCopy behavior.
- [x] Verify single captured stream, no Host-boundary/conditional shape, busy resource and failed launch handling remain enforced for both resource types.

```cpp
bool RequiresHostActivation() const override { return true; }
assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
assert(resource->activations == 1);
```

## 2. Large-copy capture and replay

- [x] Add a paired Runtime/AICPU test: capture a three-plus-tail-slice copy, activate and replay with changing plaintext, assert correct output, stable control/payload addresses, two slots per node, unchanged allocation counts and fresh nonce each round. Run it against current capture refusal to prove failure.
- [x] Add optional CaptureModel ownership to LargeCopyQueue::Copy. Capture allocates/registers resources and records tasks without activating Host work; eager continues activating before bounded native submission.
- [x] Implement capture activation/reset under the request lock, keeping D2H device-owned nonce across replays. Round-tag jobs so pending jobs from a completed round cannot work on a later round. Retain graph buffers on completion; fence active Host accesses and quarantine unproven Device accesses on cancellation/destruction.
- [x] Exercise independent nodes/graphs, partial capture submission, replay cancellation, Driver transport failure, overlap rejection, never-executed destruction, proved and unproved Device retirement.

```cpp
assert(engine->PrepareCaptured(out.data(), in.data(), in.size(), direction, &capture, &graph) == RT_ERROR_NONE);
assert(graph.resources.front()->Activate(&replay));
capture.Replay();
assert(HostCompletion::WaitStream(&replay, 2000) == RT_ERROR_NONE);
assert(out == in);
```

## 3. Integration, logging and validation

- [x] Route supported captured large requests to the new lifecycle; retain explicit refusal for missing graph ownership, unsupported SQ/platform and synchronous capture. Small branch stays byte-for-byte unchanged.
- [x] Update old large-capture-refusal assertions to check supported replay or concrete unsupported cases. Add graph identity, actual replay stream and round to large logs, retaining eager slice identity.
- [x] Run Debug and UBSan suites with the matching AICPU checkout. Compare frozen small/native files against the starting snapshot; independently review lifecycle and integration changes.
- [x] Update design/report with implemented behavior, exact checks and remaining hardware limits; keep work uncommitted.

Commands (build directories are outside the vault):

```sh
cmake -S tests/secure_dma_host -B /tmp/iter014-graph-debug -DCMAKE_BUILD_TYPE=Debug -DAICPU_SOURCE_DIR=/Users/zhuhuifeng/Projects/AscendCCv2/.worktrees/iter014-aicpu -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3
cmake --build /tmp/iter014-graph-debug -j4
ctest --test-dir /tmp/iter014-graph-debug --output-on-failure
```

Repeat with `/tmp/iter014-graph-ubsan` and `-DSECURE_DMA_UBSAN=ON` for undefined behavior checks. Full CANN build and hardware DMA/scheduling are outside the available host harness.

## Completion evidence

- Debug: 16/16 passed, 8.61 s; UBSan: 16/16 passed, 11.21 s.
- Independent final lifecycle review: no remaining substantive findings; reviewer reran graph pair/hooks 2/2.
- Six frozen small/native files match the starting snapshot; seven small execution/crypto/protocol files match b5221c462; AICPU working tree unchanged.
- Large-only whole-graph admission closes the review finding where a copy node completed before a trailing graph kernel. Small-only admission is preserved.
- This implementation stage left changes uncommitted in the existing iter014 worktree. On 2026-09-24 the user subsequently authorized final review and submission of iter014; final verification is recorded in `docs/reports/secure-dma/iter-014.md`. No hardware or full CANN product validation.
