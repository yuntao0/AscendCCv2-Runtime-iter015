#pragma once
#include <cstdint>
namespace cce { namespace runtime {
class UvmCallback {
public:
    static const void*& Marked() { static const void* address = nullptr; return address; }
    static bool IsUvmMem(const void* address, std::uint64_t) { return address && address == Marked(); }
};
}}
