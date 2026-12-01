#pragma once
#include "runtime/base.h"
#define RT_LOG_ERROR 1
#define RT_LOG_INFO 2
#ifdef SECURE_DMA_TEST_RUNTIME_LOG
#include <cstdio>
#define RT_LOG(level, fmt, ...) do { (void)(level); std::fprintf(stderr, "[RUNTIME] " fmt "\n", ##__VA_ARGS__); } while (false)
#else
template <class... Args>
inline void TestRuntimeLog(int, const char*, Args...)
{}
#define RT_LOG(level, ...) TestRuntimeLog(level, __VA_ARGS__)
#endif
