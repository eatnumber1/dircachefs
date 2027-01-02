// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the requests of DirCacheFS cost: how the work of each operation grows
// with its directory, and the transactions that each request begins.

#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/list_and_probe.h"
#include "fusewire/fuse_wire.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// While it lives this process may have `files` files open (RLIMIT_NOFILE).
class OpenFileLimit {
 public:
  explicit OpenFileLimit(rlim_t files) {
    absl::StatusOr<struct rlimit> got = syscalls::getrlimit(RLIMIT_NOFILE);
    EXPECT_THAT(got, IsOk());
    saved_ = got.ok() ? *got : saved_;
    struct rlimit changed = {.rlim_cur = files,
                             .rlim_max = std::max(files, saved_.rlim_max)};
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, changed), IsOk());
  }
  OpenFileLimit(const OpenFileLimit &) = delete;
  OpenFileLimit &operator=(const OpenFileLimit &) = delete;
  OpenFileLimit(OpenFileLimit &&) = delete;
  OpenFileLimit &operator=(OpenFileLimit &&) = delete;
  ~OpenFileLimit() {
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved_), IsOk());
  }

 private:
  struct rlimit saved_{};
};

// --- Slopes ------------------------------------------------------------------
//
// Every operation class, N times in one directory at N = 100 and 1000: the
// SQLite steps, transactions, durable transactions (each a WAL fsync:
// Durability::kSync) and backing syscalls (the wrapped libc calls) of the N
// operations are bounded by a * N + b, a and b today's numbers; a cost that
// grows with the directory, or per operation, exceeds them at N = 1000.

struct Slope {
  int64_t steps = 0;
  int64_t transactions = 0;
  int64_t durable = 0;  // WAL fsyncs
  int64_t backing = 0;  // backing syscalls
};

class SlopeRun : public DirCacheFSTest {
 public:
  void TestBody() override {}

  // The kernel looks the new name of a rename up first; a listing of `parent`
  // answers that.
  void ListForRename(std::string_view op, InodeId parent) {
    if (op != "rename") return;
    EXPECT_THAT(ListAndProbe(ctx_, parent), IsOk());
  }

  // `extra`, if given, runs after each operation (the self-check's added
  // cost). `op` with the suffix "-sub" is that operation in a subdirectory
  // of the root rather than in the root itself: the root is reached
  // through its mount descriptor, every other directory by its handle.
  Slope Measure(std::string_view op, int n,
                absl::AnyInvocable<void(SlopeRun &)> extra = {}) {
    SetUp();
    constexpr std::string_view kSub = "-sub";
    bool in_sub = op.ends_with(kSub);
    if (in_sub) op.remove_suffix(kSub.size());
    std::string prefix = in_sub ? "sub/" : "";
    if (in_sub) {
      EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("sub"), 0755), IsOk());
    }
    const bool existing = op != "create" && op != "mkdir" && op != "release" &&
                          op != "tmpfile" && op != "close-tmpfile";
    if (existing) {
      for (int i = 0; i < n; ++i) {
        WriteFile(Path(absl::StrCat(prefix, "f", i)));
      }
    }
    Start();
    absl::StatusOr<InodeId> sub =
        in_sub ? Id("sub") : absl::StatusOr<InodeId>(kRootInode);
    EXPECT_THAT(sub, IsOk());
    InodeId parent = sub.value_or(kRootInode);
    std::vector<InodeId> ids;
    std::vector<uint64_t> handles;
    // A release's files are all open first, each with a shared and a write
    // descriptor (no passthrough here); the daemon raises its limit too
    // (dcfs/main.cc:RaiseFileLimit).
    constexpr rlim_t kFiles = 4096;
    OpenFileLimit limit(kFiles);
    ListForRename(op, parent);
    if (existing && op != "cold-lookup") {
      for (int i = 0; i < n; ++i) {
        auto [lookup, entry] = Lookup(parent, absl::StrCat("f", i));
        ids.push_back(static_cast<InodeId>(entry.nodeid));
      }
    }
    if (op == "release" || op == "close-tmpfile") {
      for (int i = 0; i < n; ++i) {
        Created c = op == "release"
                        ? Create(parent, absl::StrCat("f", i), O_WRONLY)
                        : Tmpfile(parent, O_RDWR);
        EXPECT_EQ(c.reply.error, 0) << i;
        ids.push_back(c.id);
        handles.push_back(c.fh);
      }
    }
    counter_.Reset();
    WrappedCalls() = 0;
    for (int i = 0; i < n; ++i) {
      const std::string name = absl::StrCat("f", i);
      auto at = static_cast<size_t>(i);  // in `ids` and `handles`
      if (op == "create") {
        Created c = Create(parent, name, O_WRONLY);
        EXPECT_EQ(c.reply.error, 0) << name;
        Release(c.id, c.fh);
      } else if (op == "mkdir") {
        EXPECT_EQ(Mkdir(parent, name).first.error, 0) << name;
      } else if (op == "unlink") {
        EXPECT_EQ(Unlink(parent, name).error, 0) << name;
      } else if (op == "rename") {
        EXPECT_EQ(Rename(parent, name, parent, absl::StrCat("r", i)).error, 0)
            << name;
      } else if (op == "cold-lookup" || op == "warm-lookup") {
        EXPECT_EQ(Lookup(parent, name).first.error, 0) << name;
      } else if (op == "getattr") {
        EXPECT_EQ(Getattr(ids[at]).first.error, 0) << name;
      } else if (op == "release") {
        EXPECT_EQ(Release(ids[at], handles[at]).error, 0) << name;
      } else if (op == "tmpfile") {
        EXPECT_EQ(Tmpfile(parent, O_RDWR).reply.error, 0) << name;
      } else if (op == "close-tmpfile") {
        // The last release of an unlinked file, then the kernel's FORGET of
        // it: the end of what t_open_tmpfiles holds (generic/530, 531).
        EXPECT_EQ(Release(ids[at], handles[at]).error, 0) << name;
        Forget(ids[at], 1);
      } else if (op == "setattr") {
        auto [lookup, entry] = Lookup(parent, name);
        EXPECT_EQ(Chmod(static_cast<InodeId>(entry.nodeid), 0600).error, 0)
            << name;
      }
      if (extra) extra(*this);
    }
    const CostCounter::Counts &c = counter_.counts();
    const Slope slope{.steps = c.steps,
                      .transactions = c.transactions,
                      .durable = c.durable_transactions,
                      .backing = WrappedCalls()};
    TearDown();
    absl::PrintF(
        "SLOPE %s%s n=%d steps=%d transactions=%d durable=%d backing=%d\n", op,
        in_sub ? "-sub" : "", n, slope.steps, slope.transactions, slope.durable,
        slope.backing);
    return slope;
  }

  // Two more statement steps: a row and the end (the self-check's
  // regression).
  void ExtraStep() { ASSERT_THAT(db_.Exec("SELECT 1"), IsOk()); }
};

// The sizes a class runs at: up to kSlopeSizes, the unused ones 0.
constexpr size_t kSlopeSizes = 3;

constexpr int kSlopeSmall = 100;

constexpr int kSlopeLarge = 1000;

constexpr std::array<int, kSlopeSizes> kTmpfileSizes = {
    kSlopeSmall, 2 * kSlopeSmall, 2 * 2 * kSlopeSmall};

// The bounds: a per operation and b per run, for steps, transactions, WAL
// fsyncs and backing syscalls; today's numbers exactly (the counts are
// deterministic). Raising one is a deliberate edit whose commit says why.
// The transactions per operation are not given here but read from
// dcfs/transaction_counts.txt (transaction_cases), which TransactionCountTest
// pins per request: one number, in one place.
//
// The fsyncs: an unlink, a rename and a setattr each cost one WAL fsync,
// every time, in one directory: the phase 1 of an inode that is not yet
// durably dirty is durable, and each of those names a new one (an unlink or
// a rename, the object it removes or moves; a setattr, its inode). Only the
// directory's own dirty row is durable once per sync interval (mkdir: one
// fsync for N). A create (O_WRONLY, as creat(2) and every
// shell redirection open) is one too: its new row is born dirty (its
// phase 3 inserts the row and its mark in one transaction), so its
// writable open's phase 1 (BeginWriting) needs no fsync; before, each
// create cost one (100 creates: 101 WAL fsyncs, now 1). That phase 1 also
// skips its insert into the dirty table and the synced commit's two
// PRAGMA synchronous statements: 3 steps fewer per create (82 before).
// And the create's reply entry, a read of a file open for writing, records
// nothing (formal/dcfs_atime.tla, "Writable opens"): one transaction and
// 10 steps fewer per create (74 and 4 before).
//
// The "-sub" rows are the same operations in a subdirectory of the root,
// whose row is reached by its handle (the root through its mount
// descriptor): most of a real tree's operations. "release", "warm-lookup"
// and "getattr" pin the requests the cache answers, or settles, with the
// fewest statements: one statement for a getattr, two for a cached lookup.
// A request reads a row once and passes it on: its attributes and handle in
// one statement (GetAttrAndHandle). No row or handle says which filesystem
// it is of (one per database), so nothing reads that back.
//
// The steps of a cold lookup's listing: one more per listing since step
// 23.11 (b 16 to 17), the read of the directory's mutation mark that
// decides whether the rows it inserts are born dirty (once per transaction,
// at its first insert); under a clean directory (as here) nothing else.
// And one fewer again (b 16) since the root's source device is read once
// at startup, not by each open of the root.
//
// Row F1513, a mutation's phase 3 in one transaction: its records one
// transaction's statements, their BEGIN and COMMIT once, and each record a
// savepoint of its own only where its cache function already was one:
// create 76 to 74, mkdir 46 to 44, rename 55 to 51, setattr 32 to 30 (and
// the same in a subdirectory); unlink stays 35.
//
// Row F1630 (unknown on read): a writable open's phase 1 (BeginWrites)
// forgets the copy a read-only hold keeps in the file's held_inodes row,
// one UPDATE more (formal/dcfs_atime.tla, FOpenW): create 57 to 58, and
// 58 to 59 in a subdirectory. The last writer's release ends its hold
// (FileHolds::Reconcile), reading whether it has a held_inodes row:
// one SELECT more per release, so release 7 to 8, create 58 to 59 and 59
// to 60.
//
// Row F3014 (a written file's written hold): nothing records a written
// file's security.capability while a mapping may punch a hole in it
// (MayBePunched), so the last writer's release no longer reads it back
// (a getxattr) and records it (a transaction of six steps): release 8 to
// 2 steps and 2 to 1 backing syscall, create 59 to 53 and 14 to 13, and
// 60 to 54 and 16 to 15 in a subdirectory. Then (russ, 2026-12-22: "we
// should be optimizing on minimizing spinups") the last release of a
// written file reads its whole xattr set (one listxattr for the harness's
// file, which has none) and records it (FillXattrs: BEGIN, SAVEPOINT,
// RequireInode's SELECT, the DELETE of its xattrs, the UPDATE that marks
// the set complete, RELEASE, COMMIT: seven steps), so that no xattr
// request after it reads the backing: release 2 to 9 steps and 1 to 2
// backing syscalls, create 53 to 60 and 13 to 14, and 54 to 61 and 15 to
// 16 in a subdirectory (main's six-step record of the capability alone
// was 8 and 2, 59 and 14, 60 and 16). The read is made once (review F1):
// each last release first asks whether the set is recorded whole
// (XattrsRecordedWhole, one SELECT); the harness's writer's is not (its
// writable open forgot the capability), so it reads: release 9 to 10,
// create 60 to 61 and 61 to 62.
//
// Row F1628 (a row does not say which filesystem it is of): an insert no
// longer asks whether its filesystem is known, nor a listing which one its
// directory is on, one SELECT each: create 61 to 60, mkdir 44 to 43, a
// listing 20 n + 16 to 19 n + 15 (and the same in a subdirectory).
//
// Row F3082 (a rename's phase 1 marks what its plan changes, each once): a
// rename in one directory marks that directory once, a savepoint, an UPDATE and
// its release fewer: rename 50 to 47, and 53 to 50 in a subdirectory.
//
// Row F3078 (a phase 1 marks its objects with no savepoint of each one's own,
// two steps): create 60 to 58, mkdir 43 to 41, unlink 35 to 31, rename 47 to
// 43 (and the same in a subdirectory).
//
// Row F3120 (a lookup reads its one name, and lists nothing): the first
// look-ups of n names are n probes with a transaction each, not one listing: 19
// n + 15 steps to 22 n, one transaction to n, 5 n + 2 backing syscalls to 7 n.
struct SlopeBound {
  const char *op;
  int64_t steps_a, steps_b;
  // The transactions per operation are the counts file's, summed over these
  // cases ('+' between them; none: 0): what one operation of this class
  // sends (TransactionCountTest pins each).
  std::string_view transaction_cases;
  int64_t transactions_b;
  int64_t durable_a, durable_b;
  int64_t backing_a, backing_b;
  // The N the class runs at (kSlopeSizes of them, the unused ones 0).
  std::array<int, kSlopeSizes> sizes = {kSlopeSmall, kSlopeLarge, 0};
};

constexpr SlopeBound kSlopeBounds[] = {
    {.op = "create",
     .steps_a = 58,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 15,
     .backing_b = 64},
    {.op = "mkdir",
     .steps_a = 41,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "unlink",
     .steps_a = 31,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "rename",
     .steps_a = 43,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 9,
     .backing_b = 0},
    {.op = "cold-lookup",
     .steps_a = 22,
     .steps_b = 0,
     .transaction_cases = "lookup-cold",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 7,
     .backing_b = 0},
    {.op = "setattr",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "create-sub",
     .steps_a = 59,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 18,
     .backing_b = 64},
    {.op = "mkdir-sub",
     .steps_a = 42,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 11,
     .backing_b = 0},
    {.op = "unlink-sub",
     .steps_a = 33,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "rename-sub",
     .steps_a = 46,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 17,
     .backing_b = 0},
    {.op = "setattr-sub",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "release",
     .steps_a = 10,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    {.op = "release-sub",
     .steps_a = 10,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    // Row F3070: what generic/530 and 531 hold, 100, 200 and 400 unlinked
    // files: a cost per file that grows with the files held would show.
    {.op = "tmpfile",
     .steps_a = 35,
     .steps_b = 0,
     .transaction_cases = "tmpfile",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 8,
     .backing_b = 0,
     .sizes = kTmpfileSizes},
    {.op = "close-tmpfile",
     .steps_a = 7,
     .steps_b = 0,
     .transaction_cases = "release-of-an-unlinked-file+forget",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 1,
     .backing_b = 0,
     .sizes = kTmpfileSizes},
    {.op = "warm-lookup",
     .steps_a = 2,
     .steps_b = 0,
     .transaction_cases = "lookup-warm",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
    {.op = "getattr",
     .steps_a = 1,
     .steps_b = 0,
     .transaction_cases = "getattr",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
};

absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts();

// The transactions one operation of `bound`'s class begins: the counts
// file's, summed over bound.transaction_cases (an unknown case is a
// failure).
int64_t TransactionsPerOperation(const SlopeBound &bound) {
  absl::StatusOr<
      absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
      counts = ReadTransactionCounts();
  if (!counts.ok()) {
    ADD_FAILURE() << "transaction_counts.txt: " << counts.status();
    return 0;
  }
  int64_t sum = 0;
  for (std::string_view name :
       absl::StrSplit(bound.transaction_cases, '+', absl::SkipEmpty())) {
    auto it = counts->find(name);
    if (it == counts->end()) {
      ADD_FAILURE() << bound.op << ": no case " << name
                    << " in transaction_counts.txt";
      continue;
    }
    sum += it->second.first;
  }
  return sum;
}

// Whether `s`, `bound.op` at N = `n`, is within its bounds (each count
// failing is reported).
bool WithinBounds(const SlopeBound &bound, int64_t n, const Slope &s) {
  bool within = true;
  auto check = [&](const char *what, int64_t count, int64_t a, int64_t b) {
    if (count <= a * n + b) return;
    within = false;
    ADD_FAILURE() << bound.op << " n=" << n << ": " << what << " " << count
                  << " > " << a << " * n + " << b;
  };
  check("steps", s.steps, bound.steps_a, bound.steps_b);
  check("transactions", s.transactions, TransactionsPerOperation(bound),
        bound.transactions_b);
  check("WAL fsyncs", s.durable, bound.durable_a, bound.durable_b);
  check("backing syscalls", s.backing, bound.backing_a, bound.backing_b);
  return within;
}

// One case per operation class, so that the target's shards run the
// classes side by side: each class costs tens of seconds in an emulated
// guest, and all fifteen in one case took ten minutes.
class SlopeClassTest : public testing::TestWithParam<SlopeBound> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SlopeClassTest, IsBoundedByANPlusB) {
  const SlopeBound &bound = GetParam();
  for (int n : bound.sizes) {
    if (n == 0) continue;
    SlopeRun run;
    WithinBounds(bound, n, run.Measure(bound.op, n));
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Classes, SlopeClassTest,
                         testing::ValuesIn(kSlopeBounds),
                         [](const testing::TestParamInfo<SlopeBound> &bound) {
                           std::string name(bound.param.op);
                           absl::c_replace(name, '-', '_');
                           return name;
                         });

// The bounds' self-check: two more statement steps per create (a
// regression's cost) is caught.
TEST(SlopeTest, AnExtraCostPerOperationIsCaught) {
  SlopeRun run;
  const Slope s =
      run.Measure("create", 100, [](SlopeRun &r) { r.ExtraStep(); });
  bool within = true;
  EXPECT_NONFATAL_FAILURE(within = WithinBounds(kSlopeBounds[0], 100, s),
                          "create n=100: steps 6003 > 58 * n + 3");
  EXPECT_FALSE(within);
}

// --- Transactions per request -------------------------------------------
//
// The ratchet russ asked for (2026-12-13: "make sure there's a ratchet that
// prevents more transactions being added"): every request dcfs serves (a
// type of fuse_wire's RequestBody), in each case that takes a path of its
// own, begins exactly the transactions and makes exactly the
// commits dcfs/transaction_counts.txt gives the case. Its transactions are
// the outermost sqlite3::Connection::Transaction calls (CostCounter's
// count), each a BEGIN IMMEDIATE and a COMMIT or ROLLBACK. Its commits are
// those of every write transaction, counted through sqlite3_commit_hook,
// which SQLite calls at each (sqlite3.c:vdbeCommit, SQLite 3.53.4): a BEGIN
// IMMEDIATE's, and a write statement's run outside any transaction, which
// commits on its own and which the first count does not see. The numbers
// live in that file, not here, so that the weakens check can take a
// commit that raises one or drops a case for a weakened test
// (tools/weakens_lists.cc:CountFindings); lowering one is free. Each case runs
// in a fresh fixture, and only its last request is counted.

// What one case measured.
struct MeasuredCount {
  int64_t transactions = 0;
  int64_t commits = 0;
  int measured = 0;  // how many times the case called Measured: once
};

class TransactionRun;

// A case: its line in dcfs/transaction_counts.txt, the request it measures
// (its type's index in RequestBody), and what it does.
struct TransactionCase {
  std::string_view name;
  size_t request;
  void (*run)(TransactionRun &r);
};

class TransactionRun : public DirCacheFSTest {
 public:
  // `c` in a fresh fixture: its setup, then its measured request.
  MeasuredCount Count(const TransactionCase &c) {
    SetUp();
    StopTheClockLater();
    count_ = {};
    c.run(*this);
    TearDown();
    return count_;
  }

  // Every case, in the order of the groups below.
  static std::span<const TransactionCase> Cases();

 private:
  static std::span<const TransactionCase> AttributeAndLifetimeCases();
  static std::span<const TransactionCase> NameCases();
  static std::span<const TransactionCase> OpenFileCases();
  static std::span<const TransactionCase> XattrIoctlAndCreateCases();

  void TestBody() override {}

  // Runs `request` with the counters zeroed, keeps what it cost, and
  // returns what it returns.
  template <typename Request>
  auto Measured(Request request) {
    counter_.Reset();
    commits_ = 0;
    sqlite3_commit_hook(
        HarnessDb(),
        [](void *commits) {
          ++*static_cast<int64_t *>(commits);
          return 0;  // the commit goes ahead
        },
        &commits_);
    absl::Cleanup measured = [this] {
      sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
      count_.transactions = counter_.counts().transactions;
      count_.commits = commits_;
      ++count_.measured;
    };
    return request();
  }

  // The nodeid a LOOKUP of `name` in `parent` gives, as the kernel takes it
  // before any request on the object.
  InodeId Looked(InodeId parent, std::string_view name) {
    auto [reply, entry] = Lookup(parent, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }

  // The same of a name that is not there, as before a rename to it.
  void LookedForInVain(InodeId parent, std::string_view name) {
    EXPECT_EQ(Lookup(parent, name).second.nodeid, 0u) << name;
  }

  // `f` written through a writable open and released, then changed behind
  // dcfs's back (the stores of a shared mapping after the close): its last
  // FORGET reconciles it (DirCacheFS::ReconcileWritten); a DESTROY keeps
  // its written hold and reads nothing (DirCacheFS::Destroy).
  void WrittenThenStored(InodeId f, const std::string &rel) {
    auto [open, fh] = Open(f, O_RDWR);
    EXPECT_EQ(open.error, 0);
    EXPECT_EQ(Release(f, fh).error, 0);
    AppendToFile(Path(rel), "stored");
  }

  // A SETATTR of `f`'s size to 0, as truncate(2) sends it.
  Reply Truncate(InodeId f) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  }

  // A SETXATTR of `name` with XATTR_CREATE, which the backing refuses for a
  // name `f` has: phase 1 has made the name unknown, and it stays so.
  void FailedCreateOfXattr(InodeId f, std::string_view name) {
    struct fuse_setxattr_in in = {};
    in.size = 1;
    in.flags = XATTR_CREATE;
    std::string body(reinterpret_cast<const char *>(&in),
                     FUSE_COMPAT_SETXATTR_IN_SIZE);
    body.append(name);
    body.push_back('\0');
    body.append("1");
    EXPECT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), body).error,
              -EEXIST);
  }

  // A READ of the open `fh` of `f`.
  Reply ReadOf(InodeId f, uint64_t fh) {
    // chosen: more than any case's file holds.
    constexpr uint32_t kReadSize = 4096;
    struct fuse_read_in in = {};
    in.fh = fh;
    in.size = kReadSize;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_READ, static_cast<uint64_t>(f), body);
  }

  // Gives the backing file at `rel` the xattr user.a, behind dcfs's back.
  void XattrOnBacking(const std::string &rel) {
    uint8_t value[] = {'1'};
    ASSERT_THAT(BackingSetxattr(Path(rel), "user.a", value, 0), IsOk());
  }

  // A RELEASEDIR of a handle OPENDIR gave (dcfs keeps none: 0).
  Reply Releasedir(InodeId d) {
    struct fuse_release_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(d), body);
  }

  // The ioctl `get`'s answer about `f`, as the bytes `set` takes back.
  std::string Got(InodeId f, unsigned int get, size_t size) {
    Reply reply = Ioctl(f, get, "", static_cast<uint32_t>(size));
    EXPECT_EQ(reply.error, 0);
    return reply.payload.size() < sizeof(struct fuse_ioctl_out)
               ? std::string(size, '\0')
               : reply.payload.substr(sizeof(struct fuse_ioctl_out));
  }

  MeasuredCount count_;
  int64_t commits_ = 0;  // what the commit hook counts
};

// The requests that change no name: the start and end of a session, lookups,
// forgets, getattr, setattr and readlink.
std::span<const TransactionCase> TransactionRun::AttributeAndLifetimeCases() {
  static const TransactionCase kCases[] = {
      {.name = "init",
       .request = RequestIndex<InitRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             // A second session's, served by a DirCacheFS of its own over the
             // same cache: Start's INIT comes with the start's transactions.
             MountFds mounts;
             Context ctx{.db = r.db_, .mounts = mounts, .rng = r.bitgen_};
             DirCacheFS other(ctx, r.options_, absl::InfinitePast());
             TestSession *se = r.NewSession(&other);
             ASSERT_NE(se, nullptr);
             struct fuse_init_in in = {};
             in.major = FUSE_KERNEL_VERSION;
             in.minor = FUSE_KERNEL_MINOR_VERSION;
             // What DirCacheFS::Init requires.
             in.flags =
                 FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;
             std::string body;
             AppendBytes(body, in);
             r.Measured(
                 [&] { EXPECT_EQ(r.SendOn(se, FUSE_INIT, 0, body).error, 0); });
             EndSession(se);
           }},
      {.name = "destroy",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "destroy-reconciles-written",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.WrittenThenStored(r.Looked(kRootInode, "f"), "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "lookup-cold",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "lookup-warm",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "forget",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "forget-reconciles-written",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "batch-forget",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "batch-forget-reconciles-written",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "getattr",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
           }},
      {.name = "getattr-open-for-writing",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "setattr-mode",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
           }},
      {.name = "setattr-size",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
           }},
      {.name = "setattr-atime",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
           }},
      {.name = "readlink-cold",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
      {.name = "readlink-cached",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             EXPECT_EQ(
                 r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
  };
  return kCases;
}

// The requests that change a name.
std::span<const TransactionCase> TransactionRun::NameCases() {
  static const TransactionCase kCases[] = {
      {.name = "mknod",
       .request = RequestIndex<MknodRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_MKNOD, kRootInode, MknodBody("p")).error,
                         0);
             });
           }},
      {.name = "mkdir",
       .request = RequestIndex<MkdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0); });
           }},
      {.name = "unlink",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "unlink-open",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "unlink-with-another-link",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingLinkat(DirFd::Cwd(), r.Path("f"), DirFd::Cwd(),
                                       r.Path("g"), 0),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "rmdir",
       .request = RequestIndex<RmdirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_RMDIR, kRootInode, NameBody("d")).error,
                         0);
             });
           }},
      {.name = "symlink",
       .request = RequestIndex<SymlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_SYMLINK, kRootInode,
                                NameBody("s") + NameBody("target"))
                             .error,
                         0);
             });
           }},
      {.name = "rename",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.LookedForInVain(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-over-a-file",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-into-another-directory",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", d, "f").error, 0);
             });
           }},
      {.name = "rename-exchange",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_EXCHANGE)
                       .error,
                   0);
             });
           }},
      {.name = "rename-whiteout",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.LookedForInVain(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_WHITEOUT)
                       .error,
                   0);
             });
           }},
      {.name = "link",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(f, kRootInode, "g").error, 0); });
           }},
      {.name = "link-of-an-unnamed-tmpfile",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp = r.Tmpfile(kRootInode, O_RDWR);
             EXPECT_EQ(tmp.reply.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(tmp.id, kRootInode, "g").error, 0); });
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

// The requests on open files and directories.
std::span<const TransactionCase> TransactionRun::OpenFileCases() {
  static const TransactionCase kCases[] = {
      {.name = "open-for-reading",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_RDONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "open-for-writing",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_WRONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "read",
       .request = RequestIndex<ReadRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.ReadOf(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "write",
       .request = RequestIndex<WriteRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-reading",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-writing",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "release-after-reading",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-after-writing",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-of-an-unlinked-file",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "fsync",
       .request = RequestIndex<FsyncRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsync(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "opendir",
       .request = RequestIndex<OpendirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_EQ(r.Opendir(d).error, 0); });
           }},
      {.name = "readdir-cold",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdir-warm",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/false), IsOk());
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdirplus-cold",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "readdirplus-warm",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/true), IsOk());
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "releasedir",
       .request = RequestIndex<ReleasedirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_EQ(r.Opendir(d).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Releasedir(d).error, 0); });
           }},
      {.name = "fsyncdir",
       .request = RequestIndex<FsyncdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsyncdir(kRootInode).error, 0); });
           }},
      {.name = "statfs",
       .request = RequestIndex<StatfsRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_STATFS, kRootInode, "").error, 0);
             });
           }},
  };
  return kCases;
}

// Xattrs, ioctls, access, and the creates that open.
std::span<const TransactionCase> TransactionRun::XattrIoctlAndCreateCases() {
  static const TransactionCase kCases[] = {
      {.name = "setxattr",
       .request = RequestIndex<SetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Setxattr(f, "user.a", "1").error, 0); });
           }},
      {.name = "getxattr",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "getxattr-unknown",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "listxattr",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "listxattr-unknown",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "removexattr",
       .request = RequestIndex<RemovexattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Removexattr(f, "user.a").error, 0); });
           }},
      {.name = "access",
       .request = RequestIndex<AccessRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             struct fuse_access_in in = {};
             in.mask = R_OK;
             std::string body;
             AppendBytes(body, in);
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_ACCESS, kRootInode, body).error, -EACCES);
             });
           }},
      {.name = "create",
       .request = RequestIndex<CreateRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created c = r.Measured(
                 [&] { return r.Create(kRootInode, "f", O_WRONLY); });
             EXPECT_EQ(c.reply.error, 0);
             EXPECT_EQ(r.Release(c.id, c.fh).error, 0);
           }},
      {.name = "fallocate",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      // A file open for writing whose security.capability the kernel read
      // (its GETXATTR before a write), which records nothing while the
      // file is written (MayBePunched, row F3014), so the same path as the
      // case above: a change that can only remove it does not read it back,
      // and
      // the attributes phase 3 would store stay unknown while the file is
      // open for writing, so phase 3 records nothing (DirCacheFS::
      // AttrChangePhase3; formal/dcfs_atime.tla, "The capability xattr").
      {.name = "fallocate-capability-absent",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range-capability-absent",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             EXPECT_EQ(r.Getxattr(g, "security.capability").error, -ENODATA);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      {.name = "setattr-size-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A change of times alone has no side-effect xattr.
      {.name = "setattr-atime-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A chmod rewrites the access ACL (a change of any value, not only a
      // removal), which phase 3 reads back and records.
      {.name = "setattr-mode-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "lseek",
       .request = RequestIndex<LseekRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Lseek(f, fh, 0, SEEK_DATA), 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "ioctl-reading-the-object",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Got(f, FS_IOC_GETFLAGS, sizeof(int)); });
           }},
      {.name = "ioctl-setflags",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string flags = r.Got(f, FS_IOC_GETFLAGS, sizeof(int));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_SETFLAGS, flags, 0).error, 0);
             });
           }},
      {.name = "ioctl-fssetxattr",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string fsx =
                 r.Got(f, FS_IOC_FSGETXATTR, sizeof(struct fsxattr));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_FSSETXATTR, fsx, 0).error, 0);
             });
           }},
      {.name = "ioctl-addressing-the-filesystem",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { r.Got(kRootInode, FS_IOC_GETFSLABEL, FSLABEL_MAX); });
           }},
      {.name = "tmpfile",
       .request = RequestIndex<TmpfileRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp =
                 r.Measured([&] { return r.Tmpfile(kRootInode, O_RDWR); });
             EXPECT_EQ(tmp.reply.error, 0);
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

std::span<const TransactionCase> TransactionRun::Cases() {
  static absl::NoDestructor<std::vector<TransactionCase>> all([] {
    std::vector<TransactionCase> cases;
    for (auto group : {AttributeAndLifetimeCases(), NameCases(),
                       OpenFileCases(), XattrIoctlAndCreateCases()}) {
      cases.insert(cases.end(), group.begin(), group.end());
    }
    return cases;
  }());
  return *all;
}

// dcfs/transaction_counts.txt (a data file of the test, in the guest's
// /test/data/), as case -> {transactions, commits}; '#' starts a comment
// line. An error names the line that is not `case transactions commits`
// or names a case twice (the weakens check reads the same form:
// tools/weakens_lists.cc:TransactionEntry).
absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts() {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/test/data/transaction_counts.txt"));
  constexpr size_t kWords = 3;  // the case and its two counts
  absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>> counts;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    std::vector<std::string_view> words = absl::StrSplit(line, ' ');
    std::pair<int64_t, int64_t> count;
    if (words.size() != kWords || !absl::SimpleAtoi(words[1], &count.first) ||
        !absl::SimpleAtoi(words[2], &count.second) ||
        !counts.emplace(words[0], count).second) {
      return InvalidArgumentErrorBuilder()
             << "transaction_counts.txt: `" << line
             << "` is not `case transactions commits`, or a case named twice";
    }
  }
  return counts;
}

TEST(TransactionCountTest, EachRequestBeginsTheTransactionsItsCaseCounts) {
  ASSERT_OK_AND_ASSIGN(auto counts, ReadTransactionCounts());
  absl::btree_set<std::string_view> names;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    EXPECT_TRUE(names.insert(c.name).second) << c.name << " twice";
    TransactionRun run;
    MeasuredCount count = run.Count(c);
    EXPECT_EQ(count.measured, 1) << c.name;
    auto pinned = counts.find(c.name);
    if (pinned == counts.end()) {
      ADD_FAILURE() << c.name << " " << count.transactions << " "
                    << count.commits
                    << ": a case without counts in transaction_counts.txt";
      continue;
    }
    EXPECT_EQ(count.transactions, pinned->second.first)
        << c.name << " transactions";
    EXPECT_EQ(count.commits, pinned->second.second) << c.name << " commits";
  }
  for (const auto &[name, count] : counts) {
    EXPECT_TRUE(names.contains(name))
        << name << ": counted in transaction_counts.txt, but no case";
  }
}

// Every request dcfs serves has a case, so that a request type added to
// fuse_wire's RequestBody without a count fails here: every type but
// INTERRUPT, which reaches no operation (SessionLoop's interruption points
// read it), and the opcodes dcfs answers ENOSYS (UnsupportedRequest, and those
// that fuse_wire decodes though dcfs does not serve them).
TEST(TransactionCountTest, EveryRequestDcfsServesHasACase) {
  absl::btree_set<size_t> cased;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    cased.insert(c.request);
  }
  absl::btree_set<size_t> not_served = {
      RequestIndex<InterruptRequest>(), RequestIndex<UnsupportedRequest>(),
      RequestIndex<StatxRequest>(),     RequestIndex<SyncfsRequest>(),
      RequestIndex<GetlkRequest>(),     RequestIndex<SetlkRequest>(),
      RequestIndex<PollRequest>()};
  for (size_t index = 0; index < std::variant_size_v<RequestBody>; ++index) {
    if (not_served.contains(index)) {
      EXPECT_FALSE(cased.contains(index)) << "request type " << index;
      continue;
    }
    EXPECT_TRUE(cased.contains(index))
        << "request type " << index << " of RequestBody has no case in "
        << "TransactionRun::Cases";
  }
}

}  // namespace
}  // namespace dcfs
