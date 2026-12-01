# iter-004 integration and iteration reports

> **For agentic workers:** Use executing-plans and dispatching-parallel-agents. The controller owns Runtime reports and delivery; a focused implementer owns the AICPU cipher and its tests. Review the integrated change before delivery.

**Goal:** Make iter-006 contain the user-supplied iter-004 four-lane AES optimization and maintain a reproducible report series for iter-001 through iter-006.

**Architecture:** Retain both legacy and SmallCopy state machines, wire contracts and Runtime OpenSSL implementation. Adapt the reported AArch64 AES core into the AICPU cipher translation unit, guarded for the device/AArch64 target. Keep the existing x86 and Host fallback paths. Reports live in Runtime docs/reports/secure-dma with an index and reusable template.

**Tech Stack:** AICPU C++17, AArch64 extended assembly, local OpenSSL differential verification, Runtime C++14/UBSan test suite, Markdown reports.

**Spec:** User's 2026-09-08 iter-003/iter-004 reports and explicit instruction to integrate iter-004 into iter-006. Source report identifies fe68075; do not fabricate its commit ancestry if the Git object cannot be obtained.

## Constraints

- Original repositories, current iter-006 branches; Runtime push target private, AICPU origin.
- No acceptance edits, true-device deployment, public Runtime push, or iter-005 ParallelFor integration.
- Preserve complete 12-byte request nonce, big-endian 32-bit block counters, 40-byte slots, tail behavior and in-place operation.
- Keep work/build outputs under /tmp. Report source measurements remain attributed to the supplied true-device reports and their original revisions.

## Tasks

- [x] Resolve fe68075 through configured origin. If unavailable, port the full supplied algorithm and identify the new commit as a port rather than a cherry-pick.
- [x] Run the existing differential cipher baseline and add meaningful boundary/in-place/non-aligned coverage. Record baseline timing before changing the performance-preserving function.
- [x] Integrate four states v16-v19, fifteen keys v1-v15, per-group nonce base v24, BE32 counters, fused 64-byte XOR, and serial tail. Preserve architecture guards and declare all register, memory and condition-code effects.
- [x] Verify optimized and unoptimized builds, UBSan, AICPU actual entries, Runtime Host/device state-machine pairing, cross-backend bytes and target code generation. Report local timings separately from true-device performance.
- [x] Create index and reports iter-001 through iter-006. Use supplied iter-002 attachment, full iter-003/004 report metrics, explicit pending status for iter-005, and current code/test facts for iter-006. Preserve provenance, commands, artifact paths and measurement caveats.
- [x] Review compiler constraints, nonce/counter range, tails, graph/SmallCopy compatibility and report links. Update current feature documentation to name the four-lane AES baseline.

**Delivery:** Commit/push both iter-006 repositories once the tests and review pass; record exact paired revisions in the final response and report index.

## Verification result

- Original source commit lookup returned 422; port provenance is explicit. AICPU implementation commit: e7b13850a37e2fe3a1608be126ccc83a386ff317.
- Actual ARM AES versus OpenSSL: 6003 checks pass; original 103 checks pass before and after. AICPU -O0/-O2/-O3/UBSan each 4/4 CTest, Runtime normal/UBSan each 14/14.
- Independent compiler-constraint/tail/counter review found no defect. x86 AES-NI and non-device OpenSSL branches compile with warnings as errors.
- Local Apple M5 before/after benchmark CSVs and methods are saved with reports. Six report pages and all local links checked; iter-001 original and iter-005 feedback remain explicitly unavailable.

Subsequent update, 2026-09-08: iter-005 feedback has now arrived and is archived in [its report](../../reports/secure-dma/iter-005.md). Package #21 passed correctness; parallel execution and performance gain remain unresolved. This does not change the completed integration scope: iter-006 continues to use iter-004 without ParallelFor. The unavailable-feedback statement above records the earlier completion checkpoint.
