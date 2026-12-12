#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace openmic::test {

inline int& test_checks() {
  static int count = 0;
  return count;
}

inline int& test_failures() {
  static int count = 0;
  return count;
}

inline void record_check(bool passed, const char* expr, const char* file, int line,
                         const char* message = nullptr) {
  ++test_checks();
  if (!passed) {
    ++test_failures();
    if (message != nullptr && message[0] != '\0') {
      std::fprintf(stderr, "[FAIL] %s:%d: (%s) — %s\n", file, line, expr, message);
    } else {
      std::fprintf(stderr, "[FAIL] %s:%d: (%s)\n", file, line, expr);
    }
  }
}

}  // namespace openmic::test

#define TEST_ASSERT(cond) \
  ::openmic::test::record_check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define TEST_ASSERT_MSG(cond, msg) \
  ::openmic::test::record_check(static_cast<bool>(cond), #cond, __FILE__, __LINE__, (msg))

#define TEST_ASSERT_NEAR(actual, expected, eps)                                 \
  ::openmic::test::record_check(                                                \
      std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= \
          static_cast<double>(eps),                                             \
      #actual " ~= " #expected, __FILE__, __LINE__)
