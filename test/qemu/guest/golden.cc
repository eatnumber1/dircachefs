// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/golden.h"

#include <linux/magic.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_filesystem.h"

namespace dcfs {
namespace {

// Whether the predicate `name` holds of `release`; nullopt for a name that is
// not a predicate.
std::optional<bool> Holds(std::string_view name, std::string_view release) {
  if (name == "SyncfsReportsStoppedExt4") {
    return BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
        .syncfs_fails_when_stopped;
  }
  return std::nullopt;
}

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
      std::optional<bool> holds = Holds(split.first, release);
      if (split.second.empty() || !holds.has_value()) {
        return absl::InvalidArgumentError(
            absl::StrCat("Golden line \"", kUnless, line,
                         "\" does not name a known predicate and a line"));
      }
      if (*holds) continue;
      line = split.second;
    }
    absl::StrAppend(&expanded, line, "\n");
  }
  return expanded;
}

std::string BudgetOpOfGolden(std::string_view expanded, std::string_view op) {
  constexpr std::string_view kRootFsync = "fsync(backing)";
  for (std::string_view line : absl::StrSplit(expanded, '\n')) {
    if (line == kRootFsync) return absl::StrCat(op, "-root-fsync");
  }
  return std::string(op);
}

}  // namespace dcfs
