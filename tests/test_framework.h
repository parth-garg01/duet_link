// A very small test harness.
//
// The project has no external test dependency on purpose: the build has to work
// on a machine with no package manager and no network. This provides the few
// things the suite actually uses, reports every failure with file and line, and
// returns a non zero exit code so CTest and CI see the result.
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace ipd::test {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& Registry() {
  static std::vector<TestCase> registry;
  return registry;
}

inline int& FailureCount() {
  static int failures = 0;
  return failures;
}

inline const char*& CurrentTest() {
  static const char* name = "";
  return name;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { Registry().push_back({name, fn}); }
};

inline void ReportFailure(const char* file, int line, const std::string& message) {
  std::fprintf(stderr, "  FAIL %s\n    %s:%d\n    %s\n", CurrentTest(), file, line,
               message.c_str());
  ++FailureCount();
}

inline int RunAll(const char* suite_name) {
  std::printf("running %zu test(s) in %s\n", Registry().size(), suite_name);
  int failed_tests = 0;
  for (const auto& test : Registry()) {
    CurrentTest() = test.name;
    const int before = FailureCount();
    test.fn();
    const bool passed = FailureCount() == before;
    if (!passed) ++failed_tests;
    std::printf("  %s %s\n", passed ? "ok  " : "FAIL", test.name);
  }
  if (failed_tests == 0) {
    std::printf("all %zu test(s) passed\n", Registry().size());
    return 0;
  }
  std::printf("%d of %zu test(s) failed, %d assertion failure(s)\n", failed_tests,
              Registry().size(), FailureCount());
  return 1;
}

}  // namespace ipd::test

#define IPD_TEST(name)                                                     \
  static void name();                                                      \
  static ::ipd::test::Registrar registrar_##name(#name, &name);            \
  static void name()

#define IPD_EXPECT_TRUE(cond)                                                       \
  do {                                                                              \
    if (!(cond)) ::ipd::test::ReportFailure(__FILE__, __LINE__, "expected true: " #cond); \
  } while (0)

#define IPD_EXPECT_FALSE(cond)                                                        \
  do {                                                                                \
    if ((cond)) ::ipd::test::ReportFailure(__FILE__, __LINE__, "expected false: " #cond); \
  } while (0)

#define IPD_EXPECT_EQ(a, b)                                                          \
  do {                                                                               \
    const auto ipd_a = (a);                                                          \
    const auto ipd_b = (b);                                                          \
    if (!(ipd_a == ipd_b)) {                                                         \
      ::ipd::test::ReportFailure(__FILE__, __LINE__,                                 \
                                 std::string("expected " #a " == " #b ", got ") +    \
                                     std::to_string(ipd_a) + " vs " +                \
                                     std::to_string(ipd_b));                         \
    }                                                                                \
  } while (0)

#define IPD_EXPECT_NE(a, b)                                                       \
  do {                                                                            \
    if ((a) == (b))                                                               \
      ::ipd::test::ReportFailure(__FILE__, __LINE__, "expected " #a " != " #b);   \
  } while (0)

#define IPD_EXPECT_STREQ(a, b)                                                       \
  do {                                                                               \
    const std::string ipd_a = (a);                                                   \
    const std::string ipd_b = (b);                                                   \
    if (ipd_a != ipd_b) {                                                            \
      ::ipd::test::ReportFailure(__FILE__, __LINE__,                                 \
                                 "expected \"" + ipd_b + "\", got \"" + ipd_a + "\""); \
    }                                                                                \
  } while (0)

#define IPD_EXPECT_NEAR(a, b, tolerance)                                             \
  do {                                                                               \
    const double ipd_a = static_cast<double>(a);                                     \
    const double ipd_b = static_cast<double>(b);                                     \
    if (std::fabs(ipd_a - ipd_b) > static_cast<double>(tolerance)) {                  \
      ::ipd::test::ReportFailure(__FILE__, __LINE__,                                 \
                                 std::string("expected " #a " near " #b ", got ") +  \
                                     std::to_string(ipd_a) + " vs " +                \
                                     std::to_string(ipd_b));                         \
    }                                                                                \
  } while (0)

#define IPD_TEST_MAIN(suite_name) \
  int main() { return ::ipd::test::RunAll(suite_name); }
