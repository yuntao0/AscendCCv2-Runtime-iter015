#include "batch_loop_fixture.hpp"
#include <cassert>
namespace cce { namespace runtime {
#include "batch_loop.generated.inc"
}}
using namespace cce::runtime;

int main() {
    Stream stream;
    Context context(&stream);
    ActiveContext() = &context;
    void* dsts[] = {reinterpret_cast<void*>(1), reinterpret_cast<void*>(2)};
    void* srcs[] = {reinterpret_cast<void*>(3), reinterpret_cast<void*>(4)};
    const std::size_t maxima[] = {8, 8};
    const std::size_t sizes[] = {8, 8};
    const rtMemcpyBatchAttr attrs[] = {{}};
    const std::size_t attrIndexes[] = {0};
    std::size_t failed = 99;

    ApiImpl unsupported;
    unsupported.asyncResults = {RT_ERROR_DRV_NOT_SUPPORT, RT_ERROR_NONE};
    assert(unsupported.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                       &failed, &stream) == RT_ERROR_DRV_NOT_SUPPORT);
    assert(failed == 0 && unsupported.asyncCalls == 1);

    ApiImpl syncError;
    syncError.pageable = true;
    StreamResult() = RT_ERROR_INVALID_VALUE;
    StreamCalls() = 0;
    failed = 99;
    assert(syncError.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                     &failed, &stream) == RT_ERROR_INVALID_VALUE);
    assert(failed == 0 && StreamCalls() == 1 && syncError.syncCalls == 0);
    assert(SawContextProtection() && context.protectedUses == 0);
    StreamResult() = RT_ERROR_NONE;

    ApiImpl copyError;
    copyError.asyncResults = {RT_ERROR_INVALID_VALUE, RT_ERROR_NONE};
    failed = 99;
    assert(copyError.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                     &failed, &stream) == RT_ERROR_INVALID_VALUE);
    assert(failed == 0 && copyError.asyncCalls == 1);

    ApiImpl missingContext;
    missingContext.pageable = true;
    ActiveContext() = nullptr;
    failed = 99;
    assert(missingContext.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                         &failed, &stream) == RT_ERROR_CONTEXT_NULL);
    assert(failed == 0 && missingContext.syncCalls == 0);
    ActiveContext() = &context;

    context.valid = false;
    failed = 99;
    assert(missingContext.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                         &failed, &stream) == RT_ERROR_CONTEXT_NULL);
    assert(failed == 0 && missingContext.syncCalls == 0 && context.protectedUses == 0);
    context.valid = true;

    Context noDefault(nullptr);
    ActiveContext() = &noDefault;
    failed = 99;
    assert(missingContext.LoopMemcpyAsync(dsts, maxima, srcs, sizes, 2, attrs, attrIndexes, 1,
                                         &failed, nullptr) == RT_ERROR_STREAM_NULL);
    assert(failed == 0 && missingContext.syncCalls == 0);
}
