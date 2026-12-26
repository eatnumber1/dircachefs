// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the lifetime table's walk (dcfs/testonly/lifetime_walk.h,
// WalkBothCaps) to the file its first argument names, as DCFS-LIFE lines
// for formal/LifetimeTrace.tla: every trace, or with `shard I K` the traces
// whose nodeid is I modulo K, or with `nodeid N` the one trace of nodeid N.
// formal/life_walk.bzl's life_walk_log runs it as a build action;
// //formal:life_walk_*_test validate what it writes.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/lifetime_walk.h"

namespace {

// Which traces to write: a nodeid's when Keeps says so.
struct Selection {
  int64_t modulus = 1;
  int64_t remainder = 0;
  bool Keeps(int64_t id) const { return id % modulus == remainder; }
};

// The arguments after LOG of `nodeid N` and of `shard I K`.
constexpr size_t kNodeidArgs = 2;
constexpr size_t kShardArgs = 3;
// A line's fields, `DCFS-LIFE <trace> <nodeid> {...}`, and its nodeid's.
constexpr size_t kLineFields = 4;
constexpr int kLineSplits = static_cast<int>(kLineFields) - 1;
constexpr size_t kNodeidField = 2;

absl::StatusOr<Selection> Select(const std::vector<std::string_view> &args) {
  int64_t a = 0;
  int64_t b = 0;
  if (args.empty()) return Selection{};
  if (args.size() == kNodeidArgs && args[0] == "nodeid" &&
      absl::SimpleAtoi(args[1], &a)) {
    // Every nodeid is below this, so it is its own remainder.
    constexpr int64_t kAbove = int64_t{1} << 62;
    return Selection{.modulus = kAbove, .remainder = a};
  }
  if (args.size() == kShardArgs && args[0] == "shard" &&
      absl::SimpleAtoi(args[1], &a) && absl::SimpleAtoi(args[2], &b) && b > 0 &&
      a >= 0 && a < b) {
    return Selection{.modulus = b, .remainder = a};
  }
  return absl::InvalidArgumentError("usage: LOG [nodeid N | shard I K]");
}

absl::Status Write(std::string_view path, const Selection &selection) {
  ASSIGN_OR_RETURN(std::vector<dcfs::LifetimeWalk> walks, dcfs::WalkBothCaps());
  std::string log;
  for (const dcfs::LifetimeWalk &walk : walks) {
    for (std::string_view line :
         absl::StrSplit(walk.log, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> fields =
          absl::StrSplit(line, absl::MaxSplits(' ', kLineSplits));
      int64_t id = 0;
      if (fields.size() < kLineFields ||
          !absl::SimpleAtoi(fields[kNodeidField], &id)) {
        return absl::InternalError(absl::StrCat("not a trace line: ", line));
      }
      if (selection.Keeps(id)) absl::StrAppend(&log, line, "\n");
    }
  }
  return dcfs::WriteStringToFile(path, log);
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (argv_span.size() < 2) {
    absl::FPrintF(stderr, "usage: %s LOG [nodeid N | shard I K]\n",
                  argv_span[0]);
    return 2;
  }
  std::span<char *> rest = argv_span.subspan(2);
  std::vector<std::string_view> args(rest.begin(), rest.end());
  absl::StatusOr<Selection> selection = Select(args);
  if (!selection.ok()) {
    absl::FPrintF(stderr, "lifetime_walk: %s\n", selection.status().ToString());
    return 2;
  }
  if (absl::Status written = Write(argv_span[1], *selection); !written.ok()) {
    absl::FPrintF(stderr, "lifetime_walk: %s\n", written.ToString());
    return 1;
  }
  return 0;
}
