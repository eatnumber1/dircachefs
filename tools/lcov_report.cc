// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/lcov_report.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr std::string_view kEnd = "end_of_record\n";

bool IsOurs(std::string_view record) {
  bool ours = false;
  for (std::string_view line : absl::StrSplit(record, '\n')) {
    if (line == "LF:0") return false;
    if (!absl::ConsumePrefix(&line, "SF:")) continue;
    ours = std::ranges::any_of(
        std::initializer_list<std::string_view>{"dcfs/", "fusewire/", "bench/",
                                                "examples/", "tools/"},
        [line](std::string_view directory) {
          return absl::StartsWith(line, directory);
        });
  }
  return ours;
}

}  // namespace

std::string CutToOurCode(std::string_view lcov) {
  std::string cut;
  for (std::string_view record : absl::StrSplit(lcov, kEnd)) {
    if (IsOurs(record)) absl::StrAppend(&cut, record, kEnd);
  }
  return cut;
}

absl::StatusOr<uint64_t> LinesRun(std::string_view lcov,
                                  std::string_view source) {
  std::string name = absl::StrCat("SF:", source);
  bool in_record = false;
  for (std::string_view line : absl::StrSplit(lcov, '\n')) {
    if (absl::StartsWith(line, "SF:")) in_record = line == name;
    uint64_t run = 0;
    if (!in_record || !absl::ConsumePrefix(&line, "LH:")) continue;
    if (absl::SimpleAtoi(line, &run) && run > 0) return run;
    return FailedPreconditionErrorBuilder()
           << "no line of " << source << " ran (LH:" << line << ")";
  }
  return NotFoundErrorBuilder() << "the report has no record of " << source
                                << " with a count of the lines that ran";
}

}  // namespace dcfs
