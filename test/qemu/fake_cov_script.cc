// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for the declared host tools' `sh` running scripts/cov-lcov.sh
// (cov_collect.h), for the tests of cov_collect and uml_runner: it is run as
// `sh SCRIPT llvm-profdata llvm-cov PROFILES LCOV OBJECT...` and writes the
// LCOV file as one line of the script, the profdata, the llvm-cov and the
// objects, one of the PATH it was run with, then the name of each profile on
// a line of its own. An llvm-profdata argument of "fail" makes it exit 3, as a
// script that could not export does.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

// The arguments after the program's name.
constexpr std::size_t kScript = 0;
constexpr std::size_t kProfdata = 1;
constexpr std::size_t kLlvmCov = 2;
constexpr std::size_t kProfiles = 3;
constexpr std::size_t kLcov = 4;
constexpr std::size_t kFirstObject = 5;
constexpr int kFailureStatus = 3;

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  std::vector<std::string> arguments(rest.begin(), rest.end());
  if (arguments.size() <= kFirstObject) return 2;
  if (arguments[kProfdata] == "fail") return kFailureStatus;
  absl::StatusOr<std::vector<std::string>> profiles =
      dcfs::ListDirectory(arguments[kProfiles]);
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!profiles.ok() || !environment.ok()) {
    absl::FPrintF(
        stderr, "fake_cov_script: %s\n",
        (profiles.ok() ? environment.status() : profiles.status()).ToString());
    return 1;
  }
  std::vector<std::string> words = {arguments[kScript], arguments[kProfdata],
                                    arguments[kLlvmCov]};
  words.insert(words.end(), arguments.begin() + kFirstObject, arguments.end());
  std::string text = absl::StrCat(
      absl::StrJoin(words, " "),
      "\nPATH=", environment->Get("PATH").value_or("(unset)"), "\n");
  for (const std::string &name : *profiles) absl::StrAppend(&text, name, "\n");
  return dcfs::WriteStringToFile(arguments[kLcov], text).ok() ? 0 : 1;
}
