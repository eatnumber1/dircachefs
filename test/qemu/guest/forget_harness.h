// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TEST_QEMU_GUEST_FORGET_HARNESS_H_
#define DCFS_TEST_QEMU_GUEST_FORGET_HARNESS_H_

// The harness of row F3116: dcfs may forget any cache row at any moment, and
// programs still get right answers. A fixed scenario of requests runs through
// the real daemon (dcfs/testonly/in_process_mount.h) over a source directory,
// and natively in a plain directory beside it. At a point between two steps one
// row, or a table's rows, or every row is forgotten by the function of its
// entry in dcfs/testonly/forget_list.h, unless an entry of the Kept list holds
// the row back; every answer after it is compared with the native one (errno,
// data, listing, xattrs, the type, mode, link count, owner and size), and the
// whole statx with the source directory's, taken at the same moment.
//
// The kernel does not answer from its caches: after each step the harness
// drops them (drop_caches), and waits for the daemon to have seen the kernel
// forget what it can. The objects it holds are a directory, an open file, a
// file that is later unlinked, one that is later renamed and an O_PATH
// directory, which the harness keeps open and observes through, so that rows
// are forgotten while the kernel refers to them too.
//
// Room for what comes later: a run is Prefix (steps to the point), Forget, and
// Suffix (the steps after it, each observed); the power-loss end of a run
// follows the Suffix.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/forget_list.h"

namespace dcfs {

// The steps of the scenario: points 0 (before any step) to kScenarioSteps.
inline constexpr int kScenarioSteps = 24;

// One answer that differs.
struct Mismatch {
  int step = 0;  // the point or step after which it was taken
  std::string label;
  std::string against;  // "native" or "source"
  std::string expected;
  std::string got;
};

// A row of a Forgettable entry's table at a point.
struct PlannedRow {
  size_t entry = 0;  // index in the Forgettable list
  std::string table;
  RowKey key;
  // The index of the Kept entry that holds it back (itself or by a cascade).
  std::optional<size_t> kept;
  // For a row of inodes, its mode (the type is in the S_IFMT bits), else -1.
  int64_t mode = -1;
};

// The rows at a point, in a fixed order: by entry, then by key.
struct Plan {
  std::vector<PlannedRow> rows;
};

struct Selection {
  enum class Kind { kNothing, kRow, kRows, kTable, kAll };
  Kind kind = Kind::kNothing;
  size_t row = 0;  // kRow: the index in Plan::rows
  std::vector<size_t> rows =
      std::vector<size_t>();          // kRows: indexes in Plan::rows
  std::string table = std::string();  // kTable
  // The state of the point: as the steps left it (dirty rows and all), or
  // after a clean moment (a periodic sync point made due, and the change that
  // proves its commit), when only what a dirty row kept is let go.
  bool clean = false;
};

struct RunReport {
  std::vector<Mismatch> mismatches;
  // Forget functions that failed, with what they said.
  std::vector<std::string> forget_errors;
  // What the run forgot, for a failure's message.
  std::string forgot;
  int functions_run = 0;
  // The dirty rows, at the point before the forget, of the objects the
  // scenario leaves nothing holding (d/u, d/v, d/w); empty once a clean moment
  // has come.
  std::string unclean;
  // The state the run was in: after a clean moment, or as the steps left it.
  bool clean = false;
  // Whether the forget changed anything in the database (the digest of the
  // tables before and after differ): a run that changes nothing does not
  // count.
  bool changed = false;
  // Answers that differ from the source only in an excused field (the named
  // exception in forget_harness.cc, btime), counted by field.
  absl::btree_map<std::string, int> excused;
};

// How the real daemon is stopped for a restart.
enum class StopHow {
  // SIGTERM, and its exit.
  kInOrder,
  // SIGKILL.
  kKilled,
};

struct HarnessOptions {
  bool drop_caches = true;
  std::span<const Forgettable> forgettable;
  std::span<const Kept> kept;
};

class ForgetHarness {
 public:
  // `work` is a directory on the file system the source is on, which the
  // harness fills with one directory per run.
  ForgetHarness(std::string work, HarnessOptions options);

  // Runs the scenario natively and keeps its answers. Before any run.
  absl::Status RecordNative();

  // The rows at `point`, from a mount that has run the scenario to it.
  absl::StatusOr<Plan> PlanAt(int point, bool clean = false);

  // A run: the scenario to `point`, the forget of `selection` over `plan`'s
  // rows that no Kept entry holds back, and every later answer compared.
  absl::StatusOr<RunReport> RunAt(int point, const Plan &plan,
                                  const Selection &selection);

  // A run on a real daemon (not in this process, so no forget) that stops the
  // daemon at `point` (`how`), deletes the cache (the database with its -wal
  // and -shm) if `wipe`, starts it again on what is left, and compares every
  // later answer with native's and the source's. Without `wipe` it is the
  // control of the same restart: what it differs in is the restart's, and a
  // finding all the same. The descriptors the scenario holds die with the
  // restart, on every side, and are not looked at after it. After a wipe a
  // directory or symlink may show only the access time the source has at the
  // wipe, and relatime's rule from there: native is given those times.
  absl::StatusOr<RunReport> RunWipeAt(int point, StopHow how, bool wipe);

  // The message for a failed run: the point, what was forgotten, and each
  // mismatch's step, label and both answers.
  static std::string Describe(int point, const RunReport &report);

 private:
  std::string work_;
  HarnessOptions options_;
  int runs_ = 0;
  absl::Status RecordNativeAt(int point, bool clean);
  // By point: the native answers of a run that warms and forgets there.
  absl::btree_map<
      int, absl::btree_map<int, absl::btree_map<std::string, std::string>>>
      native_;
};

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_FORGET_HARNESS_H_
