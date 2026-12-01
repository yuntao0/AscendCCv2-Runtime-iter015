# Secure DMA Host checks

Standalone tests compile the three independent eager-small, graph-small and large protocols, plus executor, transport, Engine and routes. The paired tests use all three real AICPU Device readers selected explicitly by the Host route; Driver, Stream and dispatch boundaries use fixtures. A separate dispatch target compiles the real loader/launch implementation against production argument types, replacing only the external loader/device calls. No CANN installation or acceptance repository is needed.

```sh
cmake -S tests/secure_dma_host -B /tmp/secure-dma-host -DCMAKE_BUILD_TYPE=Debug \
  -DAICPU_SOURCE_DIR=/path/to/matching/iter015-aicpu
cmake --build /tmp/secure-dma-host -j4
ctest --test-dir /tmp/secure-dma-host --output-on-failure
```

Point `OPENSSL_ROOT_DIR` at OpenSSL if discovery needs help (Homebrew: `/opt/homebrew/opt/openssl@3`). Python 3 extracts unchanged production function bodies for API, Context, batch and slicing tests. Use Debug so assertions run; use a separate build directory and `-DSECURE_DMA_UBSAN=ON` to enable undefined behavior checks. All targets use C++14 and treat warnings as errors.

| Test | Coverage |
| --- | --- |
| copy_slicing | Production base/David 1D and contiguous 2D bodies; secure routing takes the full original request before native loops, uses mode-specific 40B eager or 64B graph overhead within actual 64/256 MiB ceilings and handles aligned/nonaligned thresholds; unsecured loops, short native realSize, error stops, capture/default streams remain covered; no giant payload allocation |
| copy_limits | Independent frozen sync/async limits, strict 1..256 MiB configuration, removed shared key rejection, captured async limit, pageable batch sync mode, whole-request geometry and inclusive wire ceilings |
| large_copy | Real paired reader, tails, one allocation per side containing two Device slots / four Host frames, per-slice nonce, Host/event dependencies, full completion/release, cancellation and partial submission; bounded native queue and progress watchdog |
| device_workers_config / device_workers_pipeline | Production Engine and large-copy scheduling; test-only Host crypto gates delegate to real crypto. Default two compute plus one transport thread, configured 1/3/6 workers, Device sharing/frozen settings, independent Devices, malformed/unstartable settings, out-of-order crypto, DMA progress while compute workers are occupied, cancellation/failure fences for multiple active slices, and retained parallel graph rounds |
| framed_paths | Protected plaintext tails, aligned header/frame boundaries and zero padding, malformed/stale frames and packed errors, one allocation per side, batched descriptor initialization, exact content/address-classified Driver calls for eager and three replay rounds in both directions, small D2H early production and no large D2H polling when Host slots are full |
| executor | Fair scheduling, exclusive task execution, wake races, allocation rejection and draining shutdown |
| callback_notify | Generic Runtime callback/notify behavior retained independently of the removed secure callback path |
| host_completion | Stream/Event dependency tracking, Host delivery, completion errors and timeout handling |
| copy_pair | Real Host/device roundtrips, exact 16 MiB boundary, large eager/capture acceptance, graph replay and nonce freshness, Context/card isolation, allocation/submission failures and lifetime safety |
| graph_large_copy | Per-graph/per-original-copy-node retained two Device/four Host buffers, 12 replay rounds with fresh input/nonces and stable addresses/allocation counts, mixed small/large nodes, independent graphs, overlap denial, partial capture and replay cancellation, active Host access fence, stop-proof-dependent destruction and Engine shutdown |
| capture_graph_hooks | Extracted production graph methods: Host activation before native launch, shape/Host producer restrictions, busy resource rejection, activation/launch rollback, Host completion, large-only whole-graph admission and concurrent launch handling; small-only behavior unchanged |
| secure_routes | Unified sync/async/2D/capture routing, DEFAULT/EX inference, configurable frozen limits, malformed settings, batch preflight and synchronous D2H completion |
| copy_logging_default / copy_logging_info | Real encrypted calls: Device compute/transport/total worker settings, quiet successful defaults, error-visible unsupported SQ refusal and successful eager/captured large pipeline identity, sync/default and async/explicit streams, entry snapshots versus separately allocated ValueWait/operator streams, per-replay launch streams and round/slot records, stable graph request/control identities, PID and completion records; production submit observer snapshots before object retirement, isolates threads and restores nested/throwing scopes |
| api_entries | Actual MemCopySync, MemCopySyncEx, MemCopy2DSync and MemcpyHostTask function bodies: ciphertext transport, large acceptance, the real pageable/registered batch loop with distinct sync/async limits, and secure-off native behavior |
| context_policy | Actual policy/acquisition bodies: invalid switch values, missing dependencies, failed/throwing Engine creation, cached decisions and rejection after shutdown |
| batch_loop | Actual batch loop: preserve the first failure, report its index and stop before later copies |
| host_completion_api | Completion integration against the public Runtime header types |
| small_eager_contract_wire / small_eager_contract_d2h_start | Exact eager CTR1 L+40 and Driver transfer order; D2H Device production while the first Host worker Driver call is paused |
| small_eager_pair | Signed failure completion, missing key, allocation failure, partial submission and cancellation fence |
| protocol_separation | Independent ES15/GS15/LG15 types, actual Host selection and matching real reader in eager/capture and both directions |
| mode_geometry | 40B/64B overhead, native ceilings, thresholds and rejection of capture-state changes after route preparation |
| operator_dispatch / operator_dispatch_info | Production Dispatch: all six fixed default/fast/profile names, matching 16-byte attribute NodeDef in builtin and sideload launches, frozen selection, invalid values, missing selected variant and submission errors without retry/fallback, binary cleanup and operator-selection logs |

These tests do not validate the full CANN product build, real scheduler, driver DMA visibility, device watchdog or end-to-end latency. The sibling AICPU suite also exercises the official operator entry and compares the device AES backend with OpenSSL. See the [iter-015 report](../../docs/reports/secure-dma/iter-015.md) for the current scope and validation boundaries.

The commands above are for the designated test environment. Per the current instruction, this cleanup does not execute local builds or tests; earlier results do not verify the current cleanup diff.
