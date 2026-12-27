#pragma once

// check.h -- a minimal check macro for the unit tests: a failed CHECK is
// counted and reported, the test goes on; main returns g_Failures

#include <cstdio>

inline int g_Failures = 0;

#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); g_Failures++; } } while (0)
