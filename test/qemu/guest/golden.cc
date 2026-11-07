// SPDX-License-Identifier: MIT
#include "test/qemu/guest/golden.h"

#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/kernel_release.h"

namespace dcfs {
namespace {

struct Predicate {
  std::string_view name;
  bool (*holds)(std::string_view release);
};

constexpr Predicate kPredicates[] = {
    {.name = "SyncfsReportsStoppedExt4", .holds = &SyncfsReportsStoppedExt4},
};

constexpr std::string_view kUnless = "unless ";

}  // namespace

absl::StatusOr<std::string> ExpandGolden(std::string_view golden,
                                         std::string_view release) {
  std::string expanded;
  for (std::string_view line : absl::StrSplit(golden, '\n')) {
    if (line.empty() || line.starts_with('#')) continue;
    if (absl::ConsumePrefix(&line, kUnless)) {
      std::pair<std::string_view, std::string_view> split =
          absl::StrSplit(line, absl::MaxSplits(": ", 1));
      const auto *predicate = absl::c_find_if(
          kPredicates,
          [&](const Predicate &p) { return p.name == split.first; });
      if (split.second.empty() || predicate == std::end(kPredicates)) {
        return absl::InvalidArgumentError(
            absl::StrCat("golden line \"", kUnless, line,
                         "\" does not name a known predicate and a line"));
      }
      if (predicate->holds(release)) continue;
      line = split.second;
    }
    absl::StrAppend(&expanded, line, "\n");
  }
  return expanded;
}

}  // namespace dcfs
