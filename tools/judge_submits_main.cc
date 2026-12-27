// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The step of CI's history job that judges what was pushed (the library,
// tools/judge_submits.h, says how). The environment names the range:
//
//   BEFORE=COMMIT TIP=COMMIT SUBMITS="COMMIT..." PULL_REQUEST=true|false
//   RUNNER_TEMP=DIRECTORY
//   tools/bazel run //tools:judge_submits
#include <string>
#include <string_view>

#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/judge_submits.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  return dcfs::RunCiProgram([](const dcfs::CiVariables &variables,
                               dcfs::CiHost &host) {
    auto value = [&variables](std::string_view name) -> std::string {
      auto found = variables.find(name);
      return found == variables.end() ? "" : found->second;
    };
    dcfs::PushedRange range = {.start = value("BEFORE"),
                               .tip = value("TIP"),
                               .submits = value("SUBMITS"),
                               .pull_request = value("PULL_REQUEST") == "true",
                               .temporary = value("RUNNER_TEMP")};
    return dcfs::JudgeSubmits(range, host);
  });
}
