// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program of a tla_java_tool (third_party/tlaplus/tlc.bzl): becomes the
// pinned JDK running one class (tools/java_tool.h), with the arguments it was
// given. The options file is beside the program, under its name and
// `.options`. It runs from a test's runfiles: RUNFILES_DIR and TEST_WORKSPACE
// must be set. TMPDIR, when set, is the Java temporary directory: SANY unpacks
// the standard modules there, so runs at the same time need directories of
// their own. The exit code is Java's, or 2 when Java could not be run.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "tools/java_tool.h"
#include "tools/script_test.h"

namespace {

constexpr int kNotRun = 2;

// Returns only on failure.
absl::Status Run(std::string_view self, std::span<const std::string> args) {
  std::string runfiles = dcfs::ScriptEnv("RUNFILES_DIR");
  std::string workspace = dcfs::ScriptEnv("TEST_WORKSPACE");
  if (runfiles.empty() || workspace.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "RUNFILES_DIR and TEST_WORKSPACE must be set";
  }
  std::string tmp = dcfs::ScriptEnv("TMPDIR");
  ASSIGN_OR_RETURN(std::string options,
                   dcfs::ReadFileToString(absl::StrCat(self, ".options")));
  ASSIGN_OR_RETURN(
      std::vector<std::string> argv,
      dcfs::JavaToolArgv(options, absl::StrCat(runfiles, "/", workspace),
                         tmp.empty() ? "/tmp" : tmp, args));
  return dcfs::syscalls::execv(argv.front(), argv);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(words.begin() + 1, words.end());
  absl::Status failed = Run(words.front(), args);
  absl::FPrintF(stderr, "%s: %s\n", words.front(), failed.ToString());
  return kNotRun;
}
