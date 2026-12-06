#pragma once
#include <iostream>
#include <cmath>
#include <cstring>

// Minimal test framework: each test file is a standalone binary.
// Return 0 = pass, 1 = fail.

static int _test_failures = 0;

#define ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "  FAIL [" << __FILE__ << ":" << __LINE__ << "] " << msg << "\n"; \
            _test_failures++; \
        } else { \
            std::cout << "  pass: " << msg << "\n"; \
        } \
    } while(0)

#define ASSERT_LT(a, b, msg) ASSERT((a) < (b),  msg << " (" << (a) << " < " << (b) << ")")
#define ASSERT_GT(a, b, msg) ASSERT((a) > (b),  msg << " (" << (a) << " > " << (b) << ")")
#define ASSERT_EQ(a, b, msg) ASSERT((a) == (b), msg << " (" << (a) << " == " << (b) << ")")
#define ASSERT_NEAR(a, b, eps, msg) ASSERT(std::abs((a)-(b)) < (eps), msg << " (|" << (a) << " - " << (b) << "| < " << (eps) << ")")

#define TEST_SECTION(name) std::cout << "\n[" << name << "]\n"
#define TEST_RESULT() do { \
    if (_test_failures == 0) { std::cout << "\nPASS\n"; return 0; } \
    else { std::cerr << "\nFAIL (" << _test_failures << " assertion(s))\n"; return 1; } \
} while(0)
