// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks the rule files (tools/rule_check.h):
//
//   rule_check WORDS UNCONVERTED FILE...
//
// WORDS is the word list, UNCONVERTED a list of rule files not yet converted,
// one path to a line, spelled as among FILE. The exit code is 0 if nothing is
// refused, 3 if a rule is, and 2 if the check could not be made.
#include <fcntl.h>

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/flags/parse.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/refusal.h"
#include "tools/rule_check.h"
#include "tools/rule_language.h"

namespace {

// The exit codes: a rule is refused, and the check could not be made.
constexpr int kRefused = 3;
constexpr int kNoVerdict = 2;

absl::StatusOr<std::string> ReadFile(std::string_view path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::StatusOr<std::vector<dcfs::Refusal>> Check(
    std::span<const std::string> arguments) {
  if (arguments.size() < 2) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: rule_check WORDS UNCONVERTED FILE...";
  }
  ASSIGN_OR_RETURN(std::string word_list, ReadFile(arguments[0]));
  ASSIGN_OR_RETURN(dcfs::WordList words, dcfs::WordList::Parse(word_list));
  ASSIGN_OR_RETURN(std::string unconverted, ReadFile(arguments[1]));

  std::vector<dcfs::RuleSource> files;
  for (const std::string &path : arguments.subspan(2)) {
    ASSIGN_OR_RETURN(std::string contents, ReadFile(path));
    files.push_back({.path = path, .contents = std::move(contents)});
  }
  return dcfs::CheckRules(
      files, words, absl::StrSplit(unconverted, '\n', absl::SkipWhitespace()));
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string> arguments;
  for (std::string_view argument : absl::ParseCommandLine(argc, argv)) {
    arguments.emplace_back(argument);
  }
  absl::StatusOr<std::vector<dcfs::Refusal>> refusals =
      Check(std::span<const std::string>(arguments).subspan(1));
  if (!refusals.ok()) {
    absl::FPrintF(stderr, "rule_check: %s\n", refusals.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", dcfs::Report(*refusals));
  return refusals->empty() ? 0 : kRefused;
}
