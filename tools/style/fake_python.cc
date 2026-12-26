// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The python3 of style_check_main_test, which stands for the gate and the
// Bazel behind it. Each line of $ANSWERS is `WORDS|ANSWER`: it prints the
// answer of the first line whose words its arguments hold, one word a line,
// and fails when there is none.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"

namespace {

absl::Status Answer(std::string_view arguments) {
  absl::flat_hash_map<std::string, std::string> environment;
  ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());
  ASSIGN_OR_RETURN(std::string answers,
                   dcfs::ReadFileToString(environment["ANSWERS"]));
  for (std::string_view line :
       absl::StrSplit(answers, '\n', absl::SkipWhitespace())) {
    std::pair<std::string_view, std::string_view> answer =
        absl::StrSplit(line, absl::MaxSplits('|', 1));
    if (absl::StrContains(arguments, answer.first)) {
      absl::PrintF("%s\n", absl::StrReplaceAll(answer.second, {{" ", "\n"}}));
      return absl::OkStatus();
    }
  }
  return dcfs::NotFoundErrorBuilder() << "no answer for: " << arguments;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  absl::Status status = Answer(absl::StrJoin(args, " "));
  if (!status.ok()) {
    absl::FPrintF(stderr, "fake python: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
