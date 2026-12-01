#pragma once
#define RT_LOG_ERROR 1
#define RT_LOG_INFO 2
template <class... Args> inline void TestRuntimeLog(int, const char*, Args...) {}
#define RT_LOG(level, ...) TestRuntimeLog(level, __VA_ARGS__)
