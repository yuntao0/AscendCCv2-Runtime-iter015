#!/usr/bin/env python3
"""Compile unchanged production slicing bodies against recording submission boundaries."""
import argparse
import re
from pathlib import Path

def extract(source, marker):
    start = source.find(marker)
    if start < 0 or source.find(marker, start + 1) >= 0:
        raise ValueError(f'expected one definition: {marker}')
    brace = source.index('{', start)
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == '{':
            depth += 1
        elif source[pos] == '}':
            depth -= 1
            if depth == 0:
                return source[start:pos + 1]
    raise ValueError(f'unterminated definition: {marker}')

p = argparse.ArgumentParser()
p.add_argument('root', type=Path)
p.add_argument('output', type=Path)
a = p.parse_args()
a.output.mkdir(parents=True, exist_ok=True)
api = (a.root / 'src/runtime/api/api.hpp').read_text()
size = extract(api, 'static inline uint64_t CalculateMemcpyAsyncSingleMaxSize(')
base_info = (a.root / 'src/runtime/core/inc/spec/base_info.hpp').read_text()
task_base = (a.root / 'src/runtime/core/inc/task/task_base.hpp').read_text()
constants = []
for source, name in [(api, 'MEMCPY_ASYNC_UB_SIZE'), (base_info, 'MEMCPY_ASYNC_UNIT_SIZE'),
                     (base_info, 'MAX_MEMCPY_SIZE_OF_D2D')]:
    constants.append(re.search(r'constexpr uint(?:32|64)_t ' + name + r' = [^;]+;', source).group(0))
for name in ['RT_MEMCPY_DIR_D2D_UB', 'RT_MEMCPY_DIR_D2D_PCIe']:
    value = re.search(name + r' = (\d+)', task_base).group(1)
    constants.append(f'constexpr uint32_t {name} = {value};')
(a.output / 'copy_slice_size.generated.inc').write_text('\n'.join(constants + [size]) + '\n')
base = (a.root / 'src/runtime/core/src/api_impl/api_impl.cc').read_text()
david = (a.root / 'src/runtime/core/src/api_impl/api_impl_david.cc').read_text()
engine = (a.root / 'src/runtime/core/src/memory/secure_dma/secure_dma_engine.cc').read_text()
route = (a.root / 'src/runtime/core/src/memory/secure_dma/secure_dma_route.cc').read_text()
bodies = [extract(base, 'static void ConvertMappedAddrToDevice('),
          extract(base, 'static rtError_t LaunchAsyncCopy('),
          extract(base, 'rtError_t ApiImpl::MemcpyAsync('),
          extract(david, 'rtError_t ApiImplDavid::MemcpyAsync('),
          extract(base, 'rtError_t ApiImpl::MemCopy2DAsync('),
          extract(david, 'rtError_t ApiImplDavid::MemCopy2DAsync(')]
(a.output / 'copy_slicing.generated.inc').write_text(
    'namespace cce { namespace runtime {\n' + '\n\n'.join(bodies) + '\n}}\nnamespace secure_dma {\n' +
    extract(engine, 'rtError_t Engine::CheckSize(') + '\n' +
    extract(engine, 'rtError_t Engine::CopySync(') + '\n' +
    extract(route, 'bool AsyncCopyRoute::TryLargeCopy(') + '\n' +
    extract(route, 'rtError_t AsyncCopyRoute::Submit(') + '\n}\n')
