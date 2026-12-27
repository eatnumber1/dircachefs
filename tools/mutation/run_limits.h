// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What ends a run of mutants early.
#ifndef DCFS_TOOLS_MUTATION_RUN_LIMITS_H_
#define DCFS_TOOLS_MUTATION_RUN_LIMITS_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "tools/mutation/report.h"

namespace dcfs {

// By default no mutant starts with less than this free. Each leaves its
// objects, the programs and guest images linked from them and their results in
// the disk cache, which Bazel trims only while a server idles. A test that
// meets a full disk fails, and fails again when it is confirmed: a false kill.
// chosen: more than a cold build of the tree takes (9.1 GiB), far below what a
// runner starts with (111 GB, run 51371972206).
inline constexpr int kDiskFloorGib = 16;
inline constexpr int64_t kGibBytes = int64_t{1} << 30;
inline constexpr int64_t kDiskFloorBytes = kDiskFloorGib * kGibBytes;

// What of the machine a run looks at.
struct RunSurroundings {
  absl::FunctionRef<absl::StatusOr<absl::Time>()> clock;
  // The bytes that are free where the copy of the tree is.
  absl::FunctionRef<absl::StatusOr<int64_t>()> free_disk;
  // No mutant starts with less than this free.
  int disk_floor_gib = kDiskFloorGib;
  // Is told what happens, a line at a time.
  absl::FunctionRef<void(std::string_view)> log;
  // Prints what a command answers.
  absl::FunctionRef<void(std::string_view)> print;
};

class RunLimits {
 public:
  RunLimits(const RunSurroundings &surroundings,
            std::optional<absl::Time> deadline)
      : surroundings_(surroundings), deadline_(deadline) {}

  // Whether the run ends before the mutants with these ids, which are then
  // counted as not run, each once.
  absl::StatusOr<bool> EndsBefore(std::span<const int> ids);

  NotRun not_run() const;

 private:
  RunSurroundings surroundings_;
  std::optional<absl::Time> deadline_;
  absl::btree_set<int> over_time_;
  absl::btree_set<int> short_of_disk_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_RUN_LIMITS_H_
