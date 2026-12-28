// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a power cut may leave of the cache's database: which commits of its WAL
// the daemon made durable, and which commit a recovered database is the state
// after. A commit is counted from 1 since the WAL's last restart, and 0 is the
// state before the first.
#ifndef TEST_QEMU_DURABILITY_ORACLE_H_
#define TEST_QEMU_DURABILITY_ORACLE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "test/qemu/crash_epochs.h"
#include "test/qemu/judge_summary.h"

namespace dcfs {

// The totals after an operation, and the WAL's commits by then.
struct OperationRecord {
  std::string name;
  int64_t commits = 0;
  int64_t synced_transactions = 0;
  int64_t durable_points = 0;
};

// An fsync of the WAL.
struct WalSync {
  // The last commit whose frames were all written before it.
  int64_t commit = 0;
  // Whether that commit's last frame was the last write before it.
  bool exact = false;
};

// The fsyncs of the WAL since its last restart, in a strace of the daemon
// (`-f -y`, pwrite64, fsync and fdatasync). `commit_ends` has the offset at
// which each commit ends. Those that follow nothing but the WAL's header are
// left out: SQLite syncs that whatever the synchronous level when it starts a
// WAL. An error for a call that strace printed in two halves, which would hide
// an offset.
absl::StatusOr<std::vector<WalSync>> WalSyncsIn(
    std::string_view strace, std::string_view wal,
    std::span<const int64_t> commit_ends);

struct SyncedOperations {
  // The last commit that each operation made durable, 0 for none.
  std::vector<int64_t> commits;
  // Where the fsyncs are not the operations' synced transactions and durable
  // points, in order, each of a commit of its own.
  std::vector<std::string> mismatches;
};

// Gives each fsync to the operation that made it. The first of `operations` is
// the start: an fsync of its commits, or of those before it, is its own.
SyncedOperations MatchSyncs(std::span<const OperationRecord> operations,
                            std::span<const WalSync> syncs);

struct CommitBounds {
  int64_t lower = 0;
  int64_t acked = 0;
  int64_t upper = 0;
};

// The mark that the log has after operation `i`.
std::string MarkOf(size_t i);

// The commits that a state of the epoch [from, to) of the log may recover to.
// At least the last synced one of the operations that were marked before
// `from`; at most the last one of the first operation that was marked after
// `to`, because those after it wrote nothing of the epoch's. `acked` is the
// last commit of the operations marked before `from`.
CommitBounds BoundsOf(std::span<const LogEntry> log,
                      std::span<const OperationRecord> operations,
                      std::span<const int64_t> synced, uint64_t from,
                      uint64_t to);

// The database's state after each commit.
class ReferenceStates {
 public:
  // The states are added in order, the one before the first commit first.
  void Add(const std::string &database);

  struct Verdict {
    Outcome outcome = Outcome::kNoState;
    std::optional<int64_t> first;
    std::optional<int64_t> last;
  };
  // Several commits can leave the same database: the last of them counts.
  Verdict Judge(std::string_view database, int64_t lower) const;

  size_t Distinct() const { return states_.size(); }

 private:
  struct Commits {
    int64_t first = 0;
    int64_t last = 0;
  };
  absl::btree_map<std::string, Commits> states_;
  int64_t added_ = 0;
};

}  // namespace dcfs

#endif  // TEST_QEMU_DURABILITY_ORACLE_H_
