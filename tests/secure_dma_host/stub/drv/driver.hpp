#pragma once
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_small_graph_protocol.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <set>
#include <atomic>
#include <thread>
#include <vector>
namespace cce {
namespace runtime {
// Test-only Driver boundary. Track allocation card and byte range; production code supplies every ID.
class Driver {
public:
    struct Allocation {
        std::uint64_t bytes;
        std::uint32_t card;
        bool host;
    };
    enum class TransferCategory { kPayload, kReady, kCompletion, kInitialization, kAbort, kOther };
    struct TransferRecord {
        TransferCategory category;
        rtMemcpyKind_t kind;
        std::uint64_t bytes;
        std::uintptr_t dst, src;
        std::uint64_t word;
    };
    std::vector<TransferRecord> transfers;
    std::mutex mutex;
    const std::thread::id apiThread = std::this_thread::get_id();
    std::atomic<bool> holdWorkerCopies{false}, workerCopyWaiting{false};
    std::map<const void*, rtMemLocationType> locations;
    bool failAttributes = false;
    std::vector<std::vector<std::uint8_t>> wirePayloads;
    rtError_t PtrGetAttributes(const void* pointer, rtPtrAttributes_t* attributes) {
        if (failAttributes) { return RT_ERROR_INVALID_VALUE; }
        auto found = locations.find(pointer);
        attributes->location.type = found == locations.end() ? RT_MEMORY_LOC_HOST : found->second;
        attributes->location.id = 0;
        return RT_ERROR_NONE;
    }
    std::map<void*, Allocation> allocations;
    // Descriptor batches and their frame addresses are learned from actual initialization DMA.
    // Size alone cannot distinguish an aligned payload from a multi-descriptor batch.
    std::set<std::uintptr_t> descriptors;
    std::map<std::uintptr_t, std::uint32_t> descriptorMagics, frameMagics;
    std::map<std::uintptr_t, std::uint64_t> frames;
    unsigned deviceAllocs = 0, hostAllocs = 0, deviceFrees = 0, hostFrees = 0, memsets = 0;
    bool failHost = false, failDevice = false;
    std::atomic<bool> holdCipherReads{false}, cipherReadWaiting{false}, failCopies{false};
    std::uint32_t runMode = RT_RUN_MODE_ONLINE;
    std::uint32_t GetRunMode() const { return runMode; }
    std::map<std::uint32_t, std::set<std::thread::id>> copyThreads;
    ~Driver()
    {
        for (const auto& a : allocations) {
            std::free(a.first);
        }
    }
    rtError_t DevMemAlloc(void** ptr, std::uint64_t size, rtMemType_t, std::uint32_t card)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (failDevice) {
            *ptr = nullptr;
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        *ptr = std::malloc(size);
        if (!*ptr) {
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        std::memset(*ptr, 0xa5, size);
        allocations[*ptr] = {size, card, false};
        ++deviceAllocs;
        return RT_ERROR_NONE;
    }
    rtError_t HostMemAlloc(void** ptr, std::uint64_t size, std::uint32_t card)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (failHost) {
            *ptr = nullptr;
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        *ptr = std::malloc(size);
        if (!*ptr) {
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        allocations[*ptr] = {size, card, true};
        ++hostAllocs;
        return RT_ERROR_NONE;
    }
    rtError_t DevMemFree(void* ptr, std::uint32_t card)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = allocations.find(ptr);
        if (it == allocations.end() || it->second.card != card || it->second.host) {
            throw std::runtime_error("wrong-card or duplicate device free");
        }
        const auto begin = reinterpret_cast<std::uintptr_t>(ptr);
        const auto end = begin + it->second.bytes;
        for (auto descriptor = descriptors.lower_bound(begin); descriptor != descriptors.end() && *descriptor < end;) {
            descriptor = descriptors.erase(descriptor);
        }
        for (auto frame = frames.lower_bound(begin); frame != frames.end() && frame->first < end;) {
            frame = frames.erase(frame);
        }
        allocations.erase(it);
        std::free(ptr);
        ++deviceFrees;
        return RT_ERROR_NONE;
    }
    rtError_t HostMemFree(void* ptr)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = allocations.find(ptr);
        if (it == allocations.end() || !it->second.host) {
            throw std::runtime_error("bad host free");
        }
        allocations.erase(it);
        std::free(ptr);
        ++hostFrees;
        return RT_ERROR_NONE;
    }
    rtError_t MemSetSync(const void* ptr, std::uint64_t maximum, std::uint32_t value, std::uint64_t bytes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (bytes > maximum) {
            return RT_ERROR_INVALID_VALUE;
        }
        std::memset(const_cast<void*>(ptr), value, bytes);
        ++memsets;
        return RT_ERROR_NONE;
    }
    rtError_t MemCopySync(void* dst, std::uint64_t maximum, const void* src, std::uint64_t bytes,
                          rtMemcpyKind_t kind, bool, std::uint32_t) {
        return MemCopySync(dst, maximum, src, bytes, kind);
    }
    rtError_t MemCopy2D(void* dst, std::uint64_t dstPitch, const void* src, std::uint64_t srcPitch,
                        std::uint64_t width, std::uint64_t height, rtMemcpyKind_t kind,
                        std::uint32_t, std::uint64_t, void*) {
        for (std::uint64_t row = 0; row < height; ++row) {
            const auto error = MemCopySync(static_cast<std::uint8_t*>(dst) + row * dstPitch, width,
                static_cast<const std::uint8_t*>(src) + row * srcPitch, width, kind);
            if (error != RT_ERROR_NONE) { return error; }
        }
        return RT_ERROR_NONE;
    }
    rtError_t MemCopySync(void* dst, std::uint64_t maximum, const void* src, std::uint64_t bytes, rtMemcpyKind_t kind)
    {
        // Gate the external Driver boundary, outside its mutex; Device execution stays independent.
        if (std::this_thread::get_id() != apiThread && holdWorkerCopies.load()) {
            workerCopyWaiting = true;
            while (holdWorkerCopies.load()) { std::this_thread::yield(); }
        }
        TransferCategory category;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (failCopies.load() || bytes > maximum) { return RT_ERROR_INVALID_VALUE; }
            category = Classify(dst, src, bytes, kind);
        }
        if (kind == RT_MEMCPY_DEVICE_TO_HOST && category == TransferCategory::kPayload) {
            cipherReadWaiting.store(true);
            while (holdCipherReads.load()) { std::this_thread::yield(); }
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (failCopies.load()) { return RT_ERROR_INVALID_VALUE; }
        for (const auto& allocation : allocations) {
            const auto begin = reinterpret_cast<std::uintptr_t>(allocation.first);
            const auto address = reinterpret_cast<std::uintptr_t>(kind == RT_MEMCPY_HOST_TO_DEVICE ? dst : src);
            if (!allocation.second.host && address >= begin && address - begin < allocation.second.bytes) {
                copyThreads[allocation.second.card].insert(std::this_thread::get_id());
                break;
            }
        }
        std::uint64_t word = 0;
        if (bytes <= sizeof(word)) { std::memcpy(&word, src, bytes); }
        transfers.push_back({category, kind, bytes, reinterpret_cast<std::uintptr_t>(dst),
            reinterpret_cast<std::uintptr_t>(src), word});
        if (category == TransferCategory::kPayload) {
            const auto* begin = static_cast<const std::uint8_t*>(src);
            wirePayloads.emplace_back(begin, begin + bytes);
        }
        std::memcpy(dst, src, bytes);
        return RT_ERROR_NONE;
    }
private:
    bool InDeviceAllocation(std::uintptr_t address, std::uint64_t bytes) const
    {
        for (const auto& allocation : allocations) {
            const auto begin = reinterpret_cast<std::uintptr_t>(allocation.first);
            if (!allocation.second.host && address >= begin && address - begin <= allocation.second.bytes &&
                bytes <= allocation.second.bytes - (address - begin)) { return true; }
        }
        return false;
    }
    TransferCategory Classify(void* dst, const void* src, std::uint64_t bytes, rtMemcpyKind_t kind)
    {
        using secure_dma::SmallGraphDescriptor;
        const auto address = reinterpret_cast<std::uintptr_t>(kind == RT_MEMCPY_HOST_TO_DEVICE ? dst : src);
        if (!InDeviceAllocation(address, bytes)) { return TransferCategory::kOther; }
        const auto frame = frames.find(address);
        if (frame != frames.end() && bytes >= 41U && bytes <= frame->second) {
            std::uint32_t magic = 0;
            const bool eager = frameMagics[address] == secure_dma::kSmallEagerMagic;
            std::memcpy(&magic, static_cast<const std::uint8_t*>(src) + (eager ? 0U : 16U), sizeof(magic));
            return magic == (eager ? secure_dma::kSlotMagic : 0x46524d31U) ? TransferCategory::kPayload : TransferCategory::kOther;
        }
        if (kind == RT_MEMCPY_HOST_TO_DEVICE && bytes >= sizeof(SmallGraphDescriptor) &&
            bytes % sizeof(SmallGraphDescriptor) == 0) {
            bool initialization = true;
            for (std::uint64_t offset = 0; offset < bytes; offset += sizeof(SmallGraphDescriptor)) {
                std::uint32_t magic = 0;
                std::memcpy(&magic, static_cast<const std::uint8_t*>(src) + offset, sizeof(magic));
                if (magic != secure_dma::kSmallGraphMagic && magic != secure_dma::kLargeMagic && magic != secure_dma::kSmallEagerMagic) { initialization = false; break; }
            }
            if (initialization) {
                for (std::uint64_t offset = 0; offset < bytes; offset += sizeof(SmallGraphDescriptor)) {
                    std::uint32_t magic = 0;
                    const auto* bytesAt = static_cast<const std::uint8_t*>(src) + offset;
                    std::memcpy(&magic, bytesAt, sizeof(magic));
                    std::uintptr_t slot = 0;
                    std::uint64_t wire = 0;
                    if (magic == secure_dma::kSmallEagerMagic) {
                        secure_dma::EagerSmallDescriptor descriptor{};
                        std::memcpy(&descriptor, bytesAt, sizeof(descriptor));
                        slot = descriptor.deviceSlotAddr; wire = descriptor.totalLength + 40U;
                    } else if (magic == secure_dma::kSmallGraphMagic) {
                        secure_dma::SmallGraphDescriptor descriptor{};
                        std::memcpy(&descriptor, bytesAt, sizeof(descriptor));
                        slot = descriptor.deviceSlotAddr; wire = descriptor.frameLength;
                    } else {
                        secure_dma::LargeCopyDescriptor descriptor{};
                        std::memcpy(&descriptor, bytesAt, sizeof(descriptor));
                        slot = descriptor.deviceSlotAddr; wire = descriptor.frameLength;
                    }
                    descriptors.insert(address + offset); descriptorMagics[address + offset] = magic;
                    frameMagics[slot] = magic;
                    frames[slot] = std::max(frames[slot], wire);
                }
                return TransferCategory::kInitialization;
            }
        }
        for (const auto& descriptor : descriptors) {
            if (address == descriptor + offsetof(SmallGraphDescriptor, state) && bytes == sizeof(std::uint64_t)) {
                return kind == RT_MEMCPY_HOST_TO_DEVICE ? TransferCategory::kReady : TransferCategory::kCompletion;
            }
            if (address == descriptor + (descriptorMagics[descriptor] == secure_dma::kSmallEagerMagic ? offsetof(secure_dma::EagerSmallDescriptor, abortStatus) : offsetof(SmallGraphDescriptor, status)) && bytes == sizeof(std::int32_t)) {
                return kind == RT_MEMCPY_HOST_TO_DEVICE ? TransferCategory::kAbort : TransferCategory::kOther;
            }
        }
        return TransferCategory::kOther;
    }
};
} // namespace runtime
} // namespace cce
