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
