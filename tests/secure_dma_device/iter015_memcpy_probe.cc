// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
// Public ACL-only probe. No private descriptor, chunk sweep or log timing assumptions.
#include "acl/acl.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
struct Options {
    int device = 0;
    std::size_t bytes = 64, samples = 1000, warmup = 100;
    bool h2d = true, asynchronous = true, pinned = true;
};
std::uint64_t Number(const char* text)
{
    if (!text || !*text) {
        throw std::runtime_error("empty decimal argument");
    }
    std::uint64_t value = 0;
    for (const char* p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || value > (UINT64_MAX - std::uint64_t(*p - '0')) / 10U) {
            throw std::runtime_error("expected unsigned decimal argument");
        }
        value = value * 10U + std::uint64_t(*p - '0');
    }
    return value;
}
Options Parse(int argc, char** argv)
{
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string name(argv[i]);
        if (name == "--help") {
            std::puts(
                "--device N --bytes N --samples N --warmup N --direction h2d|d2h --mode sync|async --host "
                "pinned|pageable");
            std::exit(0);
        }
        if (++i == argc) {
            throw std::runtime_error("option requires a value");
        }
        const std::string value(argv[i]);
        if (name == "--bytes" || name == "--samples" || name == "--warmup" || name == "--device") {
            const auto n = Number(argv[i]);
            if (n > std::numeric_limits<std::size_t>::max()) {
                throw std::runtime_error("argument exceeds size_t");
            }
            if (name == "--device") {
                if (n > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
                    throw std::runtime_error("device exceeds int");
                }
                o.device = static_cast<int>(n);
            } else if (name == "--bytes") {
                o.bytes = static_cast<std::size_t>(n);
            } else if (name == "--samples") {
                o.samples = static_cast<std::size_t>(n);
            } else {
                o.warmup = static_cast<std::size_t>(n);
            }
        } else if (name == "--direction" && (value == "h2d" || value == "d2h")) {
            o.h2d = value == "h2d";
        } else if (name == "--mode" && (value == "sync" || value == "async")) {
            o.asynchronous = value == "async";
        } else if (name == "--host" && (value == "pinned" || value == "pageable")) {
            o.pinned = value == "pinned";
        } else {
            throw std::runtime_error("unknown option or invalid value");
        }
    }
    if (!o.bytes || !o.samples || o.samples > 10000000U) {
        throw std::runtime_error("bytes/samples must be positive; samples <= 10000000");
    }
    return o;
}
bool Ok(aclError status, const char* operation)
{
    if (status == ACL_SUCCESS) {
        return true;
    }
    std::fprintf(stderr, "%s failed: %d\n", operation, static_cast<int>(status));
    return false;
}
std::uint8_t Pattern(std::size_t i) { return static_cast<std::uint8_t>(i * 131U + (i >> 8U) + 37U); }
// Cleanup is explicit, only after successful completion proof. On any failed
// submission/wait this process exits without freeing possibly live targets.
// Driver process teardown supplies retirement; timeout is never a free licence.
struct Session {
    aclrtContext context = nullptr;
    aclrtStream stream = nullptr;
    void* host = nullptr;
    void* device = nullptr;
    bool Open(const Options& o)
    {
        if (!Ok(aclInit(nullptr), "aclInit") || !Ok(aclrtSetDevice(o.device), "aclrtSetDevice") ||
            !Ok(aclrtCreateContext(&context, o.device), "aclrtCreateContext") ||
            !Ok(aclrtCreateStream(&stream), "aclrtCreateStream")) {
            return false;
        }
        if (o.pinned) {
            if (!Ok(aclrtMallocHost(&host, o.bytes), "aclrtMallocHost")) {
                return false;
            }
        } else {
            host = std::malloc(o.bytes);
        }
        if (!host) {
            std::fprintf(stderr, "Host allocation failed\n");
            return false;
        }
        if (!Ok(aclrtMalloc(&device, o.bytes, ACL_MEM_MALLOC_NORMAL_ONLY), "aclrtMalloc")) {
            return false;
        }
        auto* bytes = static_cast<std::uint8_t*>(host);
        for (std::size_t i = 0; i < o.bytes; ++i) {
            bytes[i] = o.h2d ? static_cast<std::uint8_t>(Pattern(i) ^ 0xA5U) : Pattern(i);
        }
        if (!Ok(aclrtMemcpy(device, o.bytes, host, o.bytes, ACL_MEMCPY_HOST_TO_DEVICE), "initialize Device data")) {
            return false;
        }
        for (std::size_t i = 0; i < o.bytes; ++i) {
            bytes[i] = o.h2d ? Pattern(i) : static_cast<std::uint8_t>(Pattern(i) ^ 0xA5U);
        }
        return true;
    }
    bool Copy(const Options& o)
    {
        const auto kind = o.h2d ? ACL_MEMCPY_HOST_TO_DEVICE : ACL_MEMCPY_DEVICE_TO_HOST;
        auto* dst = o.h2d ? device : host;
        const auto* src = o.h2d ? host : device;
        if (!o.asynchronous) {
            return Ok(aclrtMemcpy(dst, o.bytes, src, o.bytes, kind), "aclrtMemcpy");
        }
        return Ok(aclrtMemcpyAsync(dst, o.bytes, src, o.bytes, kind, stream), "aclrtMemcpyAsync") &&
               Ok(aclrtSynchronizeStream(stream), "aclrtSynchronizeStream");
    }
    bool Verify(const Options& o)
    {
        if (o.h2d && !Ok(aclrtMemcpy(host, o.bytes, device, o.bytes, ACL_MEMCPY_DEVICE_TO_HOST), "verify H2D")) {
            return false;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(host);
        for (std::size_t i = 0; i < o.bytes; ++i) {
            if (bytes[i] != Pattern(i)) {
                std::fprintf(stderr, "final plaintext mismatch at byte %zu\n", i);
                return false;
            }
        }
        return true;
    }
    bool Close(const Options& o)
    {
        bool ok = Ok(aclrtFree(device), "aclrtFree");
        if (o.pinned) {
            ok = Ok(aclrtFreeHost(host), "aclrtFreeHost") && ok;
        } else {
            std::free(host);
        }
        ok = Ok(aclrtDestroyStream(stream), "aclrtDestroyStream") && ok;
        ok = Ok(aclrtDestroyContext(context), "aclrtDestroyContext") && ok;
        ok = Ok(aclrtResetDevice(o.device), "aclrtResetDevice") && ok;
        return Ok(aclFinalize(), "aclFinalize") && ok;
    }
};
std::uint64_t Percentile(const std::vector<std::uint64_t>& sorted, std::size_t percent)
{
    return sorted[(sorted.size() * percent + 99U) / 100U - 1U];
}
} // namespace
int main(int argc, char** argv)
{
    try {
        const auto options = Parse(argc, argv);
        std::vector<std::uint64_t> samples;
        samples.reserve(options.samples);
        Session session;
        if (!session.Open(options)) {
            return 2;
        }
        for (std::size_t i = 0; i < options.warmup; ++i) {
            if (!session.Copy(options)) {
                return 2;
            }
        }
        for (std::size_t i = 0; i < options.samples; ++i) {
            const auto begin = std::chrono::steady_clock::now();
            if (!session.Copy(options)) {
                return 2;
            }
            const auto end = std::chrono::steady_clock::now();
            samples.push_back(
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count()));
        }
        if (!session.Verify(options) || !session.Close(options)) {
            return 2;
        }
        std::printf(
            "# bytes=%zu direction=%s mode=%s host=%s device=%d warmup=%zu samples=%zu\n", options.bytes,
            options.h2d ? "h2d" : "d2h", options.asynchronous ? "async" : "sync",
            options.pinned ? "pinned" : "pageable", options.device, options.warmup, options.samples);
        std::puts("sample,elapsed_ns");
        for (std::size_t i = 0; i < samples.size(); ++i) {
            std::printf("%zu,%llu\n", i, static_cast<unsigned long long>(samples[i]));
        }
        std::sort(samples.begin(), samples.end());
        std::fprintf(
            stderr, "final_plaintext=ok p50_ns=%llu p95_ns=%llu p99_ns=%llu\n",
            static_cast<unsigned long long>(Percentile(samples, 50)),
            static_cast<unsigned long long>(Percentile(samples, 95)),
            static_cast<unsigned long long>(Percentile(samples, 99)));
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 2;
    }
}
