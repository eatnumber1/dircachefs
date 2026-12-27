// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for llvm-profdata and llvm-cov, for the tests of cov_collect and
// uml_runner, by its first argument:
//
//   show PROFILE                 fails if the profile holds "cut"
//   merge ... -o MERGED FILE...  writes the names of the files, and fails if
//                                one holds "odd"
//   export ... -instr-profile=MERGED ... [-object=OBJECT]... OBJECT
//                                prints a report that names the merged files
//                                and the binaries, and fails if one is "fail"
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"

namespace {

constexpr int kFailureStatus = 3;

bool Holds(const std::string &path, std::string_view text) {
  absl::StatusOr<std::string> held = dcfs::ReadFileToString(path);
  return !held.ok() || absl::StrContains(*held, text);
}

int Merge(std::span<const std::string> arguments) {
  std::string merged;
  std::string names;
  for (std::size_t index = 0; index < arguments.size(); ++index) {
    std::string_view argument = arguments[index];
    if (argument == "-o") {
      merged = arguments[++index];
    } else if (absl::EndsWith(argument, ".profraw")) {
      if (Holds(arguments[index], "odd")) return kFailureStatus;
      absl::StrAppend(&names, argument.substr(argument.rfind('/') + 1), "\n");
    }
  }
  return dcfs::WriteStringToFile(merged, names).ok() ? 0 : 1;
}

int Export(std::span<const std::string> arguments) {
  std::string merged;
  std::string objects;
  for (std::string_view argument : arguments) {
    if (absl::ConsumePrefix(&argument, "-instr-profile=")) {
      merged = argument;
    } else if (!absl::StartsWith(argument, "-") ||
               absl::StartsWith(argument, "-object=")) {
      if (argument == "fail") return kFailureStatus;
      absl::StrAppend(&objects, " ", argument);
    }
  }
  absl::StatusOr<std::string> names = dcfs::ReadFileToString(merged);
  if (!names.ok()) {
    absl::FPrintF(stderr, "fake_llvm_tool: %s\n", names.status().ToString());
    return 1;
  }
  absl::PrintF("SF:/proc/self/cwd/a.cc\nobjects%s\n%s", objects, *names);
  return 0;
}

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  if (arguments.empty()) return 2;
  std::span<const std::string> rest = std::span(arguments).subspan(1);
  if (arguments[0] == "merge") return Merge(rest);
  if (arguments[0] == "export") return Export(rest);
  return Holds(rest.front(), "cut") ? kFailureStatus : 0;
}
