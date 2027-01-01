// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The step of CI's history job that judges a pull request (the library,
// tools/judge_pull_request.h, says how). The environment names the range:
//
//   BASE=COMMIT TIP=COMMIT RUNNER_TEMP=DIRECTORY
//   tools/bazel run //tools:judge_pull_request
#include <string>
#include <string_view>

#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/judge_pull_request.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  return dcfs::RunCiProgram(
      [](const dcfs::CiVariables &variables, dcfs::CiHost &host) {
        auto value = [&variables](std::string_view name) -> std::string {
          auto found = variables.find(name);
          return found == variables.end() ? "" : found->second;
        };
        dcfs::PullRequestRange range = {.base = value("BASE"),
                                        .tip = value("TIP"),
                                        .temporary = value("RUNNER_TEMP")};
        return dcfs::JudgePullRequest(range, host);
      });
}
