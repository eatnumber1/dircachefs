// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How DirCacheFS lists a directory: what a READDIR or READDIRPLUS reads,
// probes, records and gives, in parts, interrupted and on a failing disk.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/interrupts.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/coarse_clock.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// --- formal/ finding readdirplus_unlocked --------------------------------
//
// A listing is served from the cache only while the directory is complete
// (IsDirComplete: complete, and no row unknown); ListDir itself
// skips every row that is not present. So the completeness check and the
// listing it vouches for must not have a suspension point between them: a
// name made unknown in between (a mutation's phase 1) would be left out
// although it may still exist.

// Readdirplus answers "." with EntryFor, which refreshes the directory's
// attributes from the backing filesystem when they are unknown: a
// suspension point (OpenNode; the root would be reached through its mount
// fd instead, so this uses a subdirectory). An unlink of "x" begins there
// and is still in flight (its unlinkat has not run) when the old code built
// the listing.
TEST_F(DirCacheFSTest, ReaddirplusListsWhatWasCompleteWhenChecked) {
  AssertMayWaitForDisk();
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, true);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  // "x" still exists on the backing filesystem.
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// Readdir of a directory whose own dentry is unknown resolves ".." from the
// backing filesystem (ParentOf): a suspension point too.
TEST_F(DirCacheFSTest, ReaddirListsWhatWasCompleteWhenChecked) {
  AssertMayWaitForDisk();
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"d"}),
              IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, false);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// A row that ParentOf inserts is born dirty (ParentOf; it
// cannot see the grandparent's mark). Here a's row goes (b's dentry with
// it; b's row stays, unnamed), so b's listing resolves ".." from the
// backing filesystem and inserts a's row again. Traced (after the
// invalidation): the recorder's begin line of a's new row is a "parent"
// one, which Trace.tla's OriginOK requires dirty.
TEST_F(DirCacheFSTest, ARowParentOfInsertsIsBornDirty) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a/b"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", a));
  ASSERT_THAT(InvalidateInode(ctx_, a), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  // Traced from here: the invalidation is no model step (the root's trace
  // would end at an "invalidated" cut), and the traces begin in the state
  // it left.
  StartTrace();

  ASSERT_THAT(List(b, /*plus=*/false), IsOkAndHolds(Contains("..")));
  ASSERT_OK_AND_ASSIGN(InodeId new_a, Id("a"));
  EXPECT_EQ(new_a, a);
  EXPECT_THAT(HasMutationMark(ctx_, new_a), IsOkAndHolds(true));
}

// The other side: while a mutation of the directory is in flight, what a
// resolve of its name finds cannot be recorded, so no listing gives it; after
// one resolve the request fails with EAGAIN (TODO(coroutines): wait instead).
TEST_F(DirCacheFSTest, ReaddirplusIsNotServedWhileAMutationIsInFlight) {
  AssertMayWaitForDisk();
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(Mutation unlink, BeginRemove(ctx_, kRootInode, "a", a));
  for (bool plus : {false, true}) {
    // What the backing lists before "a" is given first.
    std::vector<std::string> given;
    absl::StatusOr<ListingPart> part = ListPart(kRootInode, plus, 0);
    while (part.ok() && !part->names.empty()) {
      absl::c_copy(part->names, std::back_inserter(given));
      part = ListPart(kRootInode, plus, part->next);
    }
    EXPECT_EQ(ErrnoOf(part.status()), EAGAIN);
    EXPECT_THAT(given, Not(Contains("a")));
  }
  unlink.End();
  EXPECT_THAT(List(kRootInode, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
}

// --- Trace validation's own scenarios ------------------------------------
//
// Requests whose traces (StartTrace) reach model actions the scenarios above
// do not: the EAGAIN of a readdir whose listing cannot be recorded, through
// real requests (a mutation of the directory inside its population); and
// the common requests one after another.

// A readdir of an incomplete directory populates it once, and a mkdir in it
// runs during that population (after its fill snapshot), so the listing
// cannot be recorded: EAGAIN, without populating it again.
TEST_F(DirCacheFSTest, ReaddirGivesUpWhenItsListingCannotBeRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  int mkdirs = 0;
  MutateDuringFills(1, [&](int i) {
    EXPECT_EQ(Mkdir(d, absl::StrCat("m", i)).first.error, 0);
    ++mkdirs;
  });
  RetryCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(ErrnoOf(List(d, true).status()), EAGAIN);
  observers_->Remove(&counter);
  EXPECT_EQ(mkdirs, 1);
  EXPECT_EQ(counter.populations, 1);
  // Nothing in flight any more: now it is listed.
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "m1")));
}

// A listing with a record that does not fit what getdents64 answered fails
// (EIO) and records nothing: a listing taken for the whole directory without
// the names after that record would make them absent. A lookup reads no
// listing.
TEST_F(DirCacheFSTest, AListingWhoseWalkFailsIsEioAndNotRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  for (size_t bytes : kShortBy) {
    ShortGetdents() = bytes;
    for (bool plus : {false, true}) {
      EXPECT_EQ(ErrnoOf(List(d, plus).status()), EIO);
    }
    EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  }

  EXPECT_EQ(Lookup(d, "a").first.error, 0);

  ShortGetdents() = 0;
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
}

// With nothing else running, one population of an incomplete directory is
// recorded and serves the readdir: between the population's snapshot and
// its commit only another request could move the directory's guard or its
// epoch. A child's guard event in it does not count: recording the row of
// a file that is open touches the file's guard, not the directory's.
TEST_F(DirCacheFSTest, ReaddirOfAnIncompleteDirectoryPopulatesItOnce) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  auto [opened, fh] = Open(a, O_RDONLY);
  ASSERT_EQ(opened.error, 0);

  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    RetryCounter counter;
    observers_->Add(&counter);
    EXPECT_THAT(List(d, plus),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
    observers_->Remove(&counter);
    EXPECT_EQ(counter.populations, 1);
  }
  EXPECT_EQ(Release(a, fh).error, 0);
}

// A mkdir in d during a readdirplus's population of d (at its first probe,
// after its fill snapshot): the recorder holds d's lines meanwhile.
TEST_F(DirCacheFSTest, TraceScenarioMkdirDuringListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // The fault test names its trace by d's nodeid.
  ASSERT_EQ(d, kDerivedNodeidBase + 14);
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  NameToHandleHook() = [&] { Mkdir(d, "m"); };
  List(d, /*plus=*/true).IgnoreError();
}

// A listing that is never recorded for the mutations that overlap it fails
// as a listing that keeps being invalidated does, naming the directory.
TEST_F(DirCacheFSTest, AListingThatIsNeverRecordedNamesItsDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  MutateWhilePopulating mutate(/*every_time=*/true);
  observers_->Add(&mutate);
  AllLogCapture log;
  absl::StatusOr<std::vector<std::string>> listed = List(d, false);
  observers_->Remove(&mutate);
  EXPECT_EQ(ErrnoOf(listed.status()), EAGAIN);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError,
                absl::StrCat("Directory ", d, " changed while being listed")),
      1)
      << log.Dump();
}

// Today's numbers (steps per entry, and per listing), measured with
// RecordProperty below; lowering them after a reduction is welcome.
// (In tenths: steps * 10 <= per_entry * n + fixed.)
constexpr int64_t kReaddirStepsPerEntry = 13;  // measured 1.12 to 1.28

constexpr int64_t kReaddirplusStepsPerEntry = 13;  // measured 1.22 to 1.31

constexpr int64_t kReaddirStepsFixed = 100;

// --- readdir work counting (step N4) ----------------------------------------
//
// A listing of N cached entries costs SQLite steps linear in N: counting
// them replaces the wall-clock budget that failed under load. The bounds
// are today's numbers (steps <= a * N + b); a listing that re-checks
// completeness or re-reads attributes per entry, or one that rescans the
// directory from the start on every reply, exceeds them (and the 1000-entry
// case exceeds ten times the 100-entry one).

class ReaddirWorkTest : public DirCacheFSTest {
 protected:
  // Compare the baseline listing with one ten times as large to expose rescans.
  static constexpr int kBaselineEntries = 100;
  static constexpr int kLargeEntries = 1000;

  // Steps of one warm full listing of a directory of `n` entries.
  void WarmListingSteps(int n, bool plus, int64_t *steps) {
    EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("many"), 0755), IsOk());
    for (int i = 0; i < n; ++i) {
      WriteFile(Path(absl::StrFormat("many/file-%05d", i)));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId many, Id("many"));
    // Cold: the first listing populates the cache.
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    counter_.Reset();
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    *steps = counter_.counts().steps;
    absl::FPrintF(stderr, "READDIR-STEPS %s n=%d steps=%d\n",
                  plus ? "plus" : "plain", n, *steps);
  }
};

TEST_F(ReaddirWorkTest, WarmReaddirStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(kBaselineEntries, /*plus=*/false, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10,
            kReaddirStepsPerEntry * kBaselineEntries + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, WarmReaddirplusStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(kBaselineEntries, /*plus=*/true, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10,
            kReaddirplusStepsPerEntry * kBaselineEntries + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(kLargeEntries, /*plus=*/false, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10,
            kReaddirStepsPerEntry * kLargeEntries + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesPlusAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(kLargeEntries, /*plus=*/true, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10,
            kReaddirplusStepsPerEntry * kLargeEntries + kReaddirStepsFixed);
}

// A listing probes its children in the order of their inode numbers, not in
// that of the directory's hash.
TEST_F(DirCacheFSTest, AListingProbesInTheOrderOfTheInodes) {
  constexpr size_t kFiles = 100;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (size_t i = 0; i < kFiles; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       InDirectoryOrder(Path("d")));
  std::vector<ino_t> inos;
  inos.reserve(names.size());
  for (const std::string &name : names) {
    inos.push_back(InoOf(Path(absl::StrCat("d/", name))));
  }
  ASSERT_FALSE(std::ranges::is_sorted(inos)) << "the directory's own order";
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  CloseRecorder closed;
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  // Each probe closes what it opened of its child.
  std::vector<ino_t> probed = closed.Among(inos);
  EXPECT_GE(probed.size(), kFiles);
  EXPECT_TRUE(std::ranges::is_sorted(probed));
}

// The names of each getdents64 are listed in the order of their inodes'
// numbers, in which their rows are too: not in that of the directory's hash.
TEST_F(DirCacheFSTest, AListingIsInTheOrderOfTheInodes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // As AListingRequestReadsOnePartAndProbesFewNames: two parts.
  constexpr int kNames = 1200;
  constexpr size_t kPadding = 40;
  std::string prefix = absl::StrCat("d/", std::string(kPadding, 'n'));
  for (int i = 0; i < kNames; ++i) {
    WriteFile(Path(absl::StrCat(prefix, i)));
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> by_number,
                       InDirectoryOrder(Path("d")));
  ASSERT_EQ(by_number.size(), size_t{kNames});
  auto number = [this](const std::string &name) {
    return InoOf(Path(absl::StrCat("d/", name)));
  };
  ASSERT_FALSE(std::ranges::is_sorted(by_number, {}, number))
      << "the directory's own order";
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  std::vector<std::string> listed;
  ASSERT_THAT(ListDir(ctx_, d, 0,
                      [&listed](std::string_view name, InodeId,
                                int64_t) -> absl::StatusOr<bool> {
                        listed.emplace_back(name);
                        return true;
                      }),
              IsOk());
  EXPECT_THAT(listed, testing::UnorderedElementsAreArray(by_number));
  auto second_part = std::ranges::is_sorted_until(listed, {}, number);
  EXPECT_NE(second_part, listed.end());
  EXPECT_TRUE(std::ranges::is_sorted(second_part, listed.end(), {}, number));
}

// The boundaries of a listing are in the order of their inodes too.
TEST_F(DirCacheFSTest, AListingHasItsBoundariesInTheOrderOfTheInodes) {
  constexpr int kBoundaries = 30;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kBoundaries; ++i) {
    std::string rel = absl::StrCat("d/v", i);
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(rel), 0755), IsOk());
  }
  Start();
  for (int i = 0; i < kBoundaries; ++i) FakeSubvolume(absl::StrCat("d/v", i));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> by_number,
                       InDirectoryOrder(Path("d")));
  std::ranges::sort(by_number, {}, [this](const std::string &name) {
    return InoOf(Path(absl::StrCat("d/", name)));
  });
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_EQ(Cached(d, "v0").first, LookupResult::Kind::kRefused);
  std::vector<std::string> listed = by_number;
  listed.insert(listed.begin(), {".", ".."});
  EXPECT_THAT(List(d, false), IsOkAndHolds(testing::ContainerEq(listed)));
}

// A listing of a directory that changed meanwhile records no boundary, as it
// records no name; the next one does. A look at one whose refusal cannot be
// recorded fails.
TEST_F(DirCacheFSTest, ARefusalIsRecordedOnlyWithItsListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/v"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  FakeSubvolume("d/v");
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  ASSERT_THAT(
      db_.Exec("CREATE TEMP TRIGGER no_refusal BEFORE INSERT ON dentries "
               "WHEN NEW.state = 'refused' "
               "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
      IsOk());
  EXPECT_THAT(ListAndProbe(ctx_, d), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_refusal"), IsOk());

  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  AtBackingCall change("getdents64", [&](int /*read*/) {
    EXPECT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  });
  observers_->Add(&change);
  EXPECT_THAT(PopulateDirectory(ctx_, request_, d),
              IsOkAndHolds(testing::Field(&Populated::cached, false)));
  observers_->Remove(&change);
  EXPECT_EQ(Cached(d, "v").first, LookupResult::Kind::kUnknown);
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_EQ(Cached(d, "v").first, LookupResult::Kind::kRefused);
}

// A directory that goes while it is listed: the listing is an error, and what
// it had read is not recorded.
TEST_F(DirCacheFSTest, AListingOfADirectoryThatGoesFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // Before PopulateDirectory's statx of the directory it has opened.
  StatxHook() = [&] {
    StatxHook() = [&] {
      EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR),
                  IsOk());
    };
  };
  EXPECT_THAT(PopulateDirectory(ctx_, request_, d).status(), Not(IsOk()));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
}

// Such a name does not take the row number, its offset, of a name that the same
// listing found gone: a reader past that one would miss it. (Rule 3 of
// formal/listing.tla.)
TEST_F(DirCacheFSTest, AReaderMissesNoNameThatCouldNotBeRead) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("gone"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(ListingPart read, ListPart(kRootInode, false, 0));
  // Changed behind dcfs: "gone" goes and "mp", a subvolume, comes.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  // Lists the root, and cannot identify "mp".
  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
  ASSERT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  FsIoctl() = {};
  EXPECT_THAT(List(kRootInode, false, read.next),
              IsOkAndHolds(ElementsAre("mp")));
}

// A listing that met an unidentifiable subvolume and could not be recorded
// (a mutation of the directory overlapped it: here its completeness
// cleared during the probes) still names it: a lookup of it is the ioctl's
// error, never ENOENT for a name that exists.
TEST_F(DirCacheFSTest, AnUnidentifiedNameOfAListingNotRecordedIsNotAbsent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  StatxHook() = [this] {
    EXPECT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  };
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
}

// So too with a probe beside a change of its directory: each answer is what the
// probe read, and is not recorded.
TEST_F(DirCacheFSTest, AProbeNotRecordedAnswersForItsName) {
  AssertMayWaitForDisk();
  WriteFile(Path("f"));
  Start();
  absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "other");
  ASSERT_THAT(other, IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  for (std::string_view name : {"f", "g"}) {
    EXPECT_THAT(CachedLookup(ctx_, kRootInode, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  }
}

// The fill rule over a listing: a mkdir leaves d dirty, and a
// file put in d out of band is first recorded by d's listing, which
// inserts its row under a directory with a mutation's mark: born dirty.
// After a sync point (d clean) a row a listing inserts is clean: the rule
// costs a mark only while the directory may hold a create that is not yet
// durable.
TEST_F(DirCacheFSTest, AListedRowIsBornDirtyOnlyUnderAMarkedDirectory) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  WriteFile(Path("d/g"));
  // The mkdir recorded d's listing complete (and empty); g is out of band.
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("g")));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g", d));
  EXPECT_THAT(HasMutationMark(ctx_, g), IsOkAndHolds(true));

  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  WriteFile(Path("d/h"));
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("h")));
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h", d));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Not(Contains(h))));
}

// Counts the probes (name_to_handle_at) from now on.
std::shared_ptr<int> CountProbes() {
  auto count = std::make_shared<int>(0);
  auto arm = std::make_shared<absl::AnyInvocable<void()>>();
  *arm = [count, arm] {
    NameToHandleHook() = [count, arm] {
      ++*count;
      (*arm)();
    };
  };
  (*arm)();
  return count;
}

// --- A listing with unknown names (formal/listing.tla) --------------------

// --- Cancellation (Phase 22; docs/design.md, "Cancellation") -------------
//
// An interrupted request leaves out, at an interruption point
// (dcfs/interruption_point.h), the work that it can do without, and replies
// what a local disk would, never EINTR: a listing at least one name. It leaves
// the cache as the tri-state rule wants: nothing recorded it did not finish,
// every guard released, no transaction open (formal/dcfs.tla's Interrupt,
// GuardsBalanced).

// A listed directory d, some of whose names the cache has lost.
class ListingPartsTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kNames = 5;

  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (size_t i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat("d/f", i)));
    }
    StopTheClockLater();  // This listing stamps d, and none of a test's.
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(whole_, List(d_, false));
    ASSERT_THAT(whole_, ::testing::SizeIs(kDots + kNames));
    ctx_.interrupts = &interrupts_;
  }
  void TearDown() override {
    ctx_.interrupts = &NoInterrupts();
    DirCacheFSTest::TearDown();
  }

  // Name `i` of the listing, "." and ".." not counted.
  const std::string &Name(size_t i) const { return whole_[kDots + i]; }
  // The listing's first `n` names, "." and ".." counted, or those from `n` on.
  std::vector<std::string> First(size_t n) const {
    return {whole_.begin(), whole_.begin() + static_cast<ptrdiff_t>(n)};
  }
  std::vector<std::string> From(size_t n) const {
    return {whole_.begin() + static_cast<ptrdiff_t>(n), whole_.end()};
  }
  // The buffer that a READDIR needs for `names`.
  static uint32_t RoomFor(const std::vector<std::string> &names) {
    size_t room = 0;
    for (const std::string &name : names) {
      room += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + name.size());
    }
    return static_cast<uint32_t>(room);
  }
  void Lose(const std::vector<std::string> &names) {
    ASSERT_THAT(MarkUnknown(ctx_, d_, names), IsOk());
  }

  // As a directory that was never listed.
  void Unlist() {
    ASSERT_THAT(
        db_.Exec(absl::StrCat("DELETE FROM dentries WHERE parent = ", d_)),
        IsOk());
    ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  }
  // Lists d anew, with its rows in the reverse of the directory's own order.
  void ReverseRows() {
    Unlist();
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE dentries SET rowid = (SELECT 2 * MAX(rowid) FROM "
                    "dentries) - rowid WHERE parent = ",
                    d_)),
                IsOk());
    ASSERT_OK_AND_ASSIGN(whole_, List(d_, false));
  }
  // The part of a listing after `offset`, by an open of its own, from a disk
  // that fails the first probe and, after `read` names, "." and ".." counted,
  // the reading of them.
  absl::StatusOr<ListingPart> PartOfNames(bool plus, size_t read,
                                          off_t offset = 0) {
    // What getdents64 writes for a name of Build's.
    constexpr size_t kRecord = 3 * sizeof(uint64_t);
    NameToHandleFailure() = EIO;
    NamesUnreadable() = UnreadableNames::kAfterTheFirst;
    ShortGetdents() = kRecord * (kDots + kNames - read);
    absl::StatusOr<ListingPart> part = ListPart(d_, plus, offset);
    NameToHandleFailure() = 0;
    NamesUnreadable() = UnreadableNames::kNone;
    ShortGetdents() = 0;
    return part;
  }
  // The names of `part` and of every one after it, each by an open of its own.
  absl::StatusOr<std::vector<std::string>> WithTheRest(bool plus,
                                                       ListingPart part) {
    std::vector<std::string> given = part.names;
    while (!part.names.empty()) {
      ASSIGN_OR_RETURN(part, ListPart(d_, plus, part.next));
      absl::c_copy(part.names, std::back_inserter(given));
    }
    // (The dots are not in question: nfsd has its own.)
    std::erase_if(given, [](const std::string &name) {
      return name == "." || name == "..";
    });
    return given;
  }
  // The rows of d, by their cursors.
  absl::StatusOr<std::vector<std::pair<int64_t, std::string>>> Rows() {
    std::vector<std::pair<int64_t, std::string>> rows;
    RETURN_IF_ERROR(ListDir(ctx_, d_, 0,
                            [&](std::string_view name, InodeId /*child*/,
                                int64_t cursor) -> absl::StatusOr<bool> {
                              rows.emplace_back(cursor, name);
                              return true;
                            }));
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     ListUnknownRows(ctx_, d_, 0, kNames));
    for (const UnknownRow &row : unknown) {
      rows.emplace_back(row.cursor, row.name);
    }
    return rows;
  }
  // The cache cannot write the name's row.
  void Damage(std::string_view name) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER damaged_", name,
                    " BEFORE UPDATE ON dentries WHEN NEW.name = CAST('", name,
                    "' AS BLOB) BEGIN SELECT RAISE(FAIL, 'damaged'); END")),
                IsOk());
  }

  void RemoveDirectory() {
    for (const std::string &name : From(kDots)) {
      ASSERT_THAT(
          BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", name)), 0),
          IsOk());
    }
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  }

  // The cache cannot record that a name is gone, as on a full disk.
  void RefuseAbsences() {
    ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_absent BEFORE UPDATE ON "
                         "dentries WHEN NEW.state = 'absent' "
                         "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
                IsOk());
  }

  static constexpr size_t kDots = 2;  // "." and ".."
  static constexpr uint32_t kRoom = kRoomyListingBuffer;
  InodeId d_ = 0;
  std::vector<std::string> whole_;  // what d lists, in order
  FakeInterrupts interrupts_;
};

// An unknown name costs a listing one probe, not a new read of the directory,
// and keeps its place.
TEST_F(ListingPartsTest, AnUnknownNameIsProbedAlone) {
  Build();
  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  for (bool plus : {false, true}) {
    Lose({Name(1)});
    // (No step of the model loses a name, so the trace begins after the last.)
    if (plus) StartTrace();
    std::shared_ptr<int> probes = CountProbes();
    EXPECT_THAT(List(d_, plus), IsOkAndHolds(ElementsAreArray(whole_)));
    EXPECT_EQ(*probes, 1);
  }
  observers_->Remove(&reads);
  EXPECT_EQ(reads.count, 0);
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
}

// Interrupted, a listing ends before its first unknown name: it says nothing
// of that name and gives none behind it, to which the reader would not come
// back. (Rule 1 of formal/listing.tla.)
TEST_F(ListingPartsTest, AnInterruptedListingStopsAtTheFirstUnknownName) {
  Build();
  Lose({Name(1), Name(kNames - 2)});
  StartTrace();
  interrupts_.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_EQ(*probes, 0);
  observers_->Remove(&opens);
  EXPECT_EQ(opens.count, 0);
  // The next one brings the listing on: a name, and those known behind it.
  ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
  EXPECT_THAT(part.names, ElementsAre(Name(1), Name(2)));
  EXPECT_EQ(*probes, 1);
}

// A program with a signal at every request comes to the end of its listing,
// and is told of the end only when every name was given. (Rule 2.)
TEST_F(ListingPartsTest, AListingInterruptedAtEachRequestGivesEveryNameOnce) {
  Build();
  Lose(From(kDots));
  StartTrace();
  interrupts_.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  std::vector<std::string> given;
  ListingPart part = {.names = {}, .next = 0};
  size_t requests = 0;
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next));
    absl::c_copy(part.names, std::back_inserter(given));
    ++requests;
  } while (!part.names.empty());
  EXPECT_THAT(given, ElementsAreArray(whole_));
  EXPECT_EQ(*probes, static_cast<int>(kNames));
  // One for each name, the dots with the first, and one that finds the end.
  EXPECT_EQ(requests, kNames + 1);
}

// A reply with room for the names before the first unknown one is full there,
// and asks for no name it cannot give.
TEST_F(ListingPartsTest, AReplyFullAtTheUnknownNameProbesNothing) {
  Build();
  Lose({Name(1)});
  StartTrace();
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots + 1))));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_EQ(*probes, 0);
  EXPECT_THAT(List(d_, false, part.next),
              IsOkAndHolds(ElementsAreArray(From(kDots + 1))));
  EXPECT_EQ(*probes, 1);
}

// Unknown names that are gone (removals that were not recorded) are left out,
// also by a listing that has nothing else yet: no reply, not even an
// interrupted one's, is empty before the end.
TEST_F(ListingPartsTest, AnUnknownNameThatIsGoneIsNotListed) {
  Build();
  Lose({Name(0), Name(1), Name(kNames - 1)});
  for (size_t gone : {size_t{0}, size_t{1}, kNames - 1}) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(gone))), 0),
        IsOk());
  }
  ASSERT_OK_AND_ASSIGN(ListingPart dots,
                       ListPart(d_, false, 0, RoomFor(First(kDots))));
  ASSERT_THAT(dots.names, ElementsAre(".", ".."));
  interrupts_.at = 1;
  // The directory is found changed, so each name is probed again: two that are
  // gone, and up to the first that is there.
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, true, dots.next));
  EXPECT_THAT(part.names, ElementsAre(Name(2)));
  EXPECT_THAT(List(d_, true, part.next),
              IsOkAndHolds(ElementsAre(Name(kNames - 2))));
  EXPECT_EQ(Cached(d_, Name(0)).first, LookupResult::Kind::kNegative);
}

// Nor is one whose absence the cache cannot record (its disk is full): the
// probe said it, once, so the listing goes past it and comes to its end.
TEST_F(ListingPartsTest, AnUnrecordedAbsenceIsLeftOutToo) {
  Build();
  RefuseAbsences();
  // (Its removal is recorded no more than the probe.)
  ASSERT_EQ(Unlink(d_, Name(1)).error, 0);
  ASSERT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  std::vector<std::string> left = whole_;
  std::erase(left, Name(1));
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(left)));
  observers_->Remove(&asked);
  EXPECT_EQ(asked.count, 1);
  EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
  // A look for the unknown rows that fails is an error, the one behind it too.
  int looks = 0;
  for (bool failed = true; failed; ++looks) {
    FailsAStatement failure(db_, looks + 1, {kSqlUnknownRows});
    absl::Status listed = List(d_, false).status();
    failed = failure.failed();
    EXPECT_EQ(listed.ok(), !failed) << looks;
  }
  EXPECT_GT(looks, 2);
}

// But not if the directory changed since: the name may be there now.
TEST_F(ListingPartsTest, AnAbsenceBeforeAChangeIsEagain) {
  Build();
  RefuseAbsences();
  ASSERT_EQ(Unlink(d_, Name(0)).error, 0);
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  EXPECT_EQ(ErrnoOf(List(d_, false, kDots).status()), EAGAIN);
  observers_->Remove(&mutate);
}

// With the cache's disk full and the directory changed, the listing cannot be
// recorded anew: it gives the names before the unknown one, and then fails
// rather than end.
TEST_F(ListingPartsTest, AChangedDirectoryThatCannotBeRecordedHasNoEnd) {
  Build();
  Lose({Name(1)});
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  WriteFile(Path("d/new"));
  RefuseAbsences();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_new BEFORE INSERT ON "
                       "dentries BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_new"), IsOk());
  std::vector<std::string> now = From(kDots + 2);
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false, part.next),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
}

// A listing's parts are what the buffer holds: a round resolves no more unknown
// names than fit, and one that is full before it comes to any resolves none.
TEST_F(ListingPartsTest, AReplyResolvesOnlyWhatItHolds) {
  Build();
  Lose({Name(1), Name(2)});
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots))));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots)));
  EXPECT_EQ(*probes, 0);
  ASSERT_OK_AND_ASSIGN(
      part, ListPart(d_, false, part.next, RoomFor({Name(0), Name(1)})));
  EXPECT_THAT(part.names, ElementsAre(Name(0), Name(1)));
  EXPECT_EQ(*probes, 1);
}

// The names a reply resolves are recorded together: each transaction writes
// some ten pages to the log, whatever it records.
TEST_F(ListingPartsTest, TheNamesOfAReplyAreRecordedInOneTransaction) {
  Build();
  Lose(From(kDots));
  StartTrace();
  int commits = 0;
  sqlite3_commit_hook(
      HarnessDb(),
      [](void *absl_nonnull count) {
        ++*static_cast<int *>(count);
        return 0;
      },
      &commits);
  // (What follows the reply is not the listing's.)
  after_reply_ = [] { sqlite3_commit_hook(HarnessDb(), nullptr, nullptr); };
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, kDots));
  EXPECT_THAT(part.names, ElementsAreArray(From(kDots)));
  EXPECT_EQ(commits, 1);
}

// The second probe of a name fails after its statx.
class FailTheSecondProbe : public ProtocolEvents {
 public:
  void ResolveProbed(Context & /*ctx*/, Ino /*parent*/,
                     std::string_view /*name*/,
                     const NameProbe & /*probe*/) override {
    if (++probes_ == 2) NameToHandleFailure() = EIO;
  }

 private:
  int probes_ = 0;
};

// A name that cannot be read loses nothing of those probed before it: they are
// recorded, and only it is asked for again.
TEST_F(ListingPartsTest, WhatWasProbedBeforeABadNameIsRecorded) {
  Build();
  Lose({Name(1), Name(2), Name(kNames - 2)});
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  FailTheSecondProbe fail;
  observers_->Add(&fail);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  observers_->Remove(&fail);
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
  EXPECT_EQ(asked.count, 2);
  EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kFound);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
  observers_->Remove(&asked);
  EXPECT_EQ(asked.count, 2 + 2);
}

// If the names cannot be recorded, one that is gone is left out, and the
// listing ends before the first that is there.
TEST_F(ListingPartsTest, OfUnrecordedNamesTheGoneAreLeftOut) {
  Build();
  Lose({Name(1), Name(2)});
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  // (Of the names after it: the directory is found changed, so all are probed.)
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "CREATE TEMP TRIGGER refuse_present BEFORE UPDATE ON "
                  "dentries WHEN NEW.state = 'present' AND NEW.name <> CAST('",
                  Name(0),
                  "' AS BLOB) BEGIN SELECT RAISE(FAIL, 'refused'); "
                  "END")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, true, 0));
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, true, part.next), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_present"), IsOk());
  EXPECT_THAT(List(d_, true, part.next),
              IsOkAndHolds(ElementsAreArray(From(kDots + 2))));
}

// Makes the `at`-th statx from Arm on fail.
struct FailNthStatx {
  int at = 0;
  int seen = 0;
  void Arm() {
    StatxHook() = [this] {
      if (++seen == at) StatxFailure() = EIO;
      Arm();
    };
  }
};

// Every statement of a listing fails in turn (a read error of the cache's
// disk), and with it the request: never an end of the listing that is none. Of
// a directory with an unknown name, and of one not listed.
TEST_F(ListingPartsTest, AFailedStatementIsNoEnd) {
  Build();
  struct Fault {
    int at = 0;
    int seen = 0;
  };
  for (bool listed : {true, false}) {
    SCOPED_TRACE(listed);
    Fault fault;
    int failed = 0;
    do {
      SCOPED_TRACE(++fault.at);
      Lose({Name(1)});
      ASSERT_THAT(MarkDirComplete(ctx_, d_, listed), IsOk());
      fault.seen = 0;
      ASSERT_EQ(sqlite3_trace_v2(
                    db_.Get(), SQLITE_TRACE_STMT,
                    [](unsigned /*event*/, void *absl_nonnull armed,
                       void *absl_nullable /*statement*/,
                       void *absl_nullable /*sql*/) {
                      Fault &round = *static_cast<Fault *>(armed);
                      if (++round.seen == round.at) {
                        sqlite3_interrupt(HarnessDb());
                      }
                      return 0;
                    },
                    &fault),
                SQLITE_OK);
      // (What follows the reply is not the listing's.)
      after_reply_ = [] {
        EXPECT_EQ(sqlite3_trace_v2(HarnessDb(), 0, nullptr, nullptr),
                  SQLITE_OK);
      };
      absl::StatusOr<ListingPart> part = ListPart(d_, false, kDots);
      if (part.ok()) {
        EXPECT_THAT(part->names, Not(IsEmpty()));
      } else {
        ++failed;
      }
    } while (fault.seen >= fault.at);
    EXPECT_GT(failed, 0);
    EXPECT_THAT(List(d_, false),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
  }
}

// Nor is a statx that fails, whichever of a listing's: the directory's before
// the probes, or a name's.
TEST_F(ListingPartsTest, AFailedStatxIsNoEnd) {
  Build();
  FailNthStatx statx;
  do {
    SCOPED_TRACE(++statx.at);
    Lose({Name(0), Name(1)});
    statx.seen = 0;
    statx.Arm();
    absl::StatusOr<ListingPart> part = ListPart(d_, false, kDots);
    StatxHook() = {};
    ASSERT_THAT(part, IsOk());
    EXPECT_THAT(part->names, ElementsAreArray(From(kDots)));
  } while (statx.seen >= statx.at);
  EXPECT_GT(statx.at, 2);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// One name that cannot be recorded, for a reason of its own (a damaged row),
// keeps back none before it: they are listed, and known from then on. One that
// is gone is left out, and the listing goes on.
TEST_F(ListingPartsTest, ANameThatCannotBeRecordedKeepsNoneBeforeItBack) {
  Build();
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0),
      IsOk());
  ASSERT_THAT(RefreshAttrs(ctx_, request_, d_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, true), IsOk());
  Lose({Name(0), Name(1), Name(2), Name(kNames - 2), Name(kNames - 1)});
  Damage(Name(1));
  Damage(Name(kNames - 2));
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, kDots));
  EXPECT_THAT(part.names, ElementsAre(Name(0), Name(2)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  EXPECT_EQ(Cached(d_, Name(2)).first, LookupResult::Kind::kFound);
}

// What was undone of them together is no step: each is one of its own.
TEST_F(ListingPartsTest, NamesBeforeOneThatCannotBeRecordedAreTraced) {
  Build();
  auto [made, s] = Mkdir(d_, "s");
  ASSERT_EQ(made.error, 0);
  ASSERT_THAT(List(d_, false),
              IsOkAndHolds(::testing::SizeIs(kDots + kNames + 1)));
  Lose({Name(0), Name(1), "s"});
  ASSERT_THAT(MarkAttrsUnknown(ctx_, s), IsOk());
  Damage("s");
  StartTrace();
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
}

// A directory that is gone when its unknown name is to be probed has no rows
// left: that is no end of the listing. (ENOENT is what getdents64 says of a
// removed directory, fs/readdir.c:iterate_dir, Linux v7.3.)
TEST_F(ListingPartsTest, ADirectoryThatIsGoneIsNoEndOfItsListing) {
  Build();
  Lose({Name(1)});
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, false, 0, RoomFor(First(kDots + 1))));
  ASSERT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  RemoveDirectory();
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next).status()), ENOENT);
}

// Nor are the names given that the cache still knows, also if an interrupt
// comes while the directory is opened.
TEST_F(ListingPartsTest, ADirectoryThatIsGoneGivesNoCachedName) {
  Build();
  Lose({Name(1)});
  RemoveDirectory();
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0).status()), ENOENT);
}

TEST_F(ListingPartsTest, AnInterruptedOpenOfAGoneDirectoryGivesNoCachedName) {
  Build();
  Lose({Name(1)});
  RemoveDirectory();
  OpenByHandleHook() = [&] { interrupts_.at = interrupts_.checkpoints + 1; };
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0).status()), ENOENT);
}

// A directory whose times moved is found changed when its unknown name is to be
// probed: the listing is of what it holds now, not the end of what the cache
// had.
TEST_F(ListingPartsTest, ADirectoryFoundChangedIsReadAgain) {
  Build();
  Lose({Name(1)});
  WriteFile(Path("d/new"));
  std::vector<std::string> now = whole_;
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
}

// A name that cannot be read is listed all the same, as natively: the backing's
// getdents64 reads no inode. (F3126.)
TEST_F(ListingPartsTest, ANameThatCannotBeReadIsListed) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Lose({Name(1)});
    NameToHandleFailure() = EIO;
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0));
    EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
    EXPECT_THAT(part.names, ElementsAreArray(whole_));
    ASSERT_OK_AND_ASSIGN(
        struct stat native,
        BackingFstatat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(1))), 0));
    EXPECT_EQ(part.inos[kDots + 1], native.st_ino);
    EXPECT_EQ(Cached(d_, Name(1)).first, LookupResult::Kind::kUnknown);
  }
}

// So is one of a directory that was not listed before, and those after it. The
// others can be used: each is looked up alone.
TEST_F(ListingPartsTest, AFirstListingHasTheNamesThatCannotBeRead) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Unlist();
    NameToHandleFailure() = EIO;
    EXPECT_THAT(List(d_, plus),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
    // (A listing of the names alone probes none.)
    EXPECT_EQ(NameToHandleFailure(), plus ? 0 : EIO);
    NameToHandleFailure() = 0;
    for (std::string_view name : From(kDots)) {
      EXPECT_EQ(Lookup(d_, name).first.error, 0) << name;
    }
  }
}

// A lookup fails for its own name alone, and in a directory that no program has
// listed it reads that name and no listing.
TEST_F(ListingPartsTest, ALookupReadsItsOwnNameAlone) {
  Build();
  Unlist();
  CountBackingCalls reads("getdents64");
  CountBackingCalls probes("ProbeChild");
  observers_->Add(&reads);
  observers_->Add(&probes);
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Lookup(d_, Name(1)).first.error, -EIO);
  EXPECT_EQ(Lookup(d_, Name(kNames - 1)).first.error, 0);
  observers_->Remove(&probes);
  observers_->Remove(&reads);
  EXPECT_EQ(reads.count, 0);
  EXPECT_EQ(probes.count, 2);
}

// The names that the listings of a population give its observers.
class NamesListed : public ProtocolEvents {
 public:
  void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                    ListingFn listing) override {
    listing([this](std::string_view name, const NameProbe & /*probe*/) {
      names.emplace_back(name);
    });
  }
  std::vector<std::string> names;
};

// The names that lookups have read are not read again when the directory is
// first listed, but one that leads to another object by now is.
TEST_F(DirCacheFSTest, AFirstListingProbesTheNamesNotLookedUp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (std::string_view name : {"d/a", "d/b", "d/c", "d/e", "other"}) {
    WriteFile(Path(name));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("other"), DirFd::Cwd(),
                               Path("d/b"), 0),
              IsOk());
  // So that the change is not seen by the directory's times.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  std::shared_ptr<int> probes = CountProbes();
  NamesListed listed;
  observers_->Add(&listed);
  EXPECT_THAT(List(d, true), IsOkAndHolds(UnorderedElementsAre(".", "..", "a",
                                                               "b", "c", "e")));
  observers_->Remove(&listed);
  EXPECT_EQ(*probes, 3) << "b, c and e";
  EXPECT_THAT(listed.names, UnorderedElementsAre("a", "b", "c", "e"));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  EXPECT_THAT(Id("a", d), IsOkAndHolds(a));
  EXPECT_THAT(Id("b", d), IsOkAndHolds(Not(b)));
}

// Nor does it end the suspicion of a client's name that a lookup has read.
TEST_F(DirCacheFSTest, AListingThatKnowsTheClientsNameEndsNoSuspicion) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/.nfs01"));
  Start();
  HideRemovedFiles();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id(".nfs01", d), IsOk());
  hidden_->Suspect(AnswerMark(ctx_.answers, d), d, {});
  std::shared_ptr<int> probes = CountProbes();
  ASSERT_THAT(ListAndProbe(ctx_, d), IsOk());
  EXPECT_EQ(*probes, 0);
  EXPECT_TRUE(hidden_->IsSuspect(d));
}

// A disk that fails may take seconds for each failure: after the first one an
// open directory's listing asks for no other inode, from the start again
// neither, and another open's asks once more.
TEST_F(ListingPartsTest, AnOpenDirectoryMeetsOneFailure) {
  Build();
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  absl::Cleanup remove = [&] { observers_->Remove(&asked); };
  for (int opens : {1, 2}) {
    SCOPED_TRACE(opens);
    Lose(From(kDots));
    uint64_t fh = OpenDirectoryOf(d_);
    for (int from_the_start : {1, 2}) {
      SCOPED_TRACE(from_the_start);
      NameToHandleFailure() = from_the_start == 1 ? EIO : 0;
      std::vector<std::string> given;
      ListingPart part = {.names = {}, .next = 0};
      do {
        ASSERT_OK_AND_ASSIGN(
            part, ListPart(d_, false, part.next, RoomFor(First(kDots)), fh));
        absl::c_copy(part.names, std::back_inserter(given));
      } while (!part.names.empty());
      EXPECT_THAT(given, ElementsAreArray(whole_));
    }
    EXPECT_EQ(asked.count, opens);
  }
}

// Nor does the access time of its replies, whose rule needs the directory's own
// attributes: one failure of theirs, and none after another read's.
TEST_F(ListingPartsTest, TheAccessTimeOfAListingMeetsOneFailure) {
  Build();
  for (bool failed_before : {false, true}) {
    SCOPED_TRACE(failed_before);
    uint64_t fh = OpenDirectoryOf(d_);
    ListingPart part = {.names = {}, .next = 0};
    if (failed_before) {
      Lose({Name(0)});
      NameToHandleFailure() = EIO;
      ASSERT_OK_AND_ASSIGN(
          part, ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh));
      ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
      ASSERT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
    }
    ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
    std::vector<int> failures(2 * whole_.size(), EIO);
    OpenByHandleFailures() = {failures.begin(), failures.end()};
    std::vector<std::string> given = part.names;
    do {
      ASSERT_OK_AND_ASSIGN(
          part, ListPart(d_, false, part.next, RoomFor(First(kDots)), fh));
      absl::c_copy(part.names, std::back_inserter(given));
    } while (!part.names.empty());
    size_t asked = failures.size() - OpenByHandleFailures().size();
    OpenByHandleFailures().clear();
    EXPECT_THAT(given, ElementsAreArray(whole_));
    EXPECT_EQ(asked, failed_before ? 0u : 1u);
  }
}

// A name whose object is found gone is asked for again; if the disk fails then,
// the name is listed as the backing lists it.
TEST_F(ListingPartsTest, ANameWhoseObjectIsLostIsListedOnAFailingDisk) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult found, CachedLookup(ctx_, d_, Name(1)));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, found.id), IsOk());
  std::string path = Path(absl::StrCat("d/", Name(1)));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  WriteFile(path);
  ASSERT_OK_AND_ASSIGN(struct stat native,
                       BackingFstatat(DirFd::Cwd(), path, 0));
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_EQ(NameToHandleFailure(), 0) << "not asked for again";
  EXPECT_THAT(entries, SizeIs(kDots + kNames));
  EXPECT_EQ(entries[Name(1)].nodeid, 0u);
  EXPECT_EQ(entries[Name(1)].attr.ino, native.st_ino);
}

// The kernel gets nothing to link for a name that is not known, and asks for it
// when it is used.
TEST_F(ListingPartsTest, ANameThatCannotBeReadHasNoNodeid) {
  Build();
  Lose({Name(1)});
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_EQ(entries[Name(1)].nodeid, 0u);
  EXPECT_TRUE(S_ISREG(entries[Name(1)].attr.mode));
  EXPECT_NE(entries[Name(2)].nodeid, 0u);
}

// If a later part of the directory cannot be read, the listing gives the names
// before that and then the error, as natively; also of one not listed before.
TEST_F(ListingPartsTest, TheNamesBeforeAnErrorAreGivenAndThenTheError) {
  Build();
  for (bool plus : {false, true}) {
    for (bool listed : {false, true}) {
      SCOPED_TRACE(absl::StrCat("plus ", plus, ", listed ", listed));
      if (listed) {
        Lose({Name(1)});
        NameToHandleFailure() = EIO;
      } else {
        Unlist();
      }
      NamesUnreadable() = UnreadableNames::kAfterTheFirst;
      uint64_t fh = OpenDirectoryOf(d_);
      ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, plus, 0, kRoom, fh));
      EXPECT_THAT(part.names, ::testing::UnorderedElementsAreArray(whole_));
      EXPECT_EQ(ErrnoOf(ListPart(d_, plus, part.next, kRoom, fh).status()),
                EIO);
      NamesUnreadable() = UnreadableNames::kNone;
      NameToHandleFailure() = 0;
      EXPECT_THAT(List(d_, plus),
                  IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
    }
  }
}

// nfsd opens the directory again for each part of a client's listing. If a part
// was read from a disk that failed amid the names, and the disk works again
// before the next part, the client still gets every name, or an error.
TEST_F(ListingPartsTest, APartOnAFailingDiskHidesNoNameFromTheNextOpen) {
  Build();
  for (bool plus : {false, true}) {
    // How many names the disk still gave: each number of them.
    for (size_t read = 1; read < kDots + kNames; ++read) {
      for (bool known : {false, true}) {
        SCOPED_TRACE(
            absl::StrCat("plus ", plus, ", read ", read, ", known ", known));
        ReverseRows();
        Lose(known ? std::vector<std::string>{Name(0)} : From(kDots));
        ASSERT_OK_AND_ASSIGN(ListingPart part, PartOfNames(plus, read));
        ASSERT_OK_AND_ASSIGN(std::vector<std::string> given,
                             WithTheRest(plus, std::move(part)));
        EXPECT_THAT(given, ::testing::UnorderedElementsAreArray(From(kDots)));
      }
    }
  }
}

// Nor is a name given twice, if it is a later part that the disk fails.
TEST_F(ListingPartsTest, ALaterPartOnAFailingDiskGivesEachNameOnce) {
  Build();
  for (bool plus : {false, true}) {
    for (size_t read = 1; read < kDots + kNames; ++read) {
      SCOPED_TRACE(absl::StrCat("plus ", plus, ", read ", read));
      ReverseRows();
      Lose({Name(2)});
      interrupts_.at = 1;  // The first part ends before the lost name.
      ASSERT_OK_AND_ASSIGN(ListingPart first, ListPart(d_, plus, 0));
      interrupts_.at = 0;
      ASSERT_THAT(first.names, ElementsAreArray(First(kDots + 2)));
      absl::StatusOr<ListingPart> cut = PartOfNames(plus, read, first.next);
      // With no name of it after the offset, the client gets the error, and
      // asks again from there.
      if (cut.ok()) {
        absl::c_copy(cut->names, std::back_inserter(first.names));
        first.next = cut->next;
      } else {
        EXPECT_EQ(ErrnoOf(cut.status()), EIO);
      }
      ASSERT_OK_AND_ASSIGN(
          std::vector<std::string> rest,
          WithTheRest(plus, {.names = {"."}, .next = first.next}));
      absl::c_copy(rest, std::back_inserter(first.names));
      EXPECT_THAT(first.names, ::testing::UnorderedElementsAreArray(whole_));
    }
  }
}

// A row is written only if a name that was read is behind it: on a disk that
// goes on failing, each listing would else write the whole directory's.
TEST_F(ListingPartsTest, AFailingDiskMovesNoRowThatIsNotPassedOver) {
  Build();
  ReverseRows();
  Lose({Name(0)});
  ASSERT_OK_AND_ASSIGN(auto rows, Rows());
  NameToHandleFailure() = EIO;
  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EIO);
  NamesUnreadable() = UnreadableNames::kNone;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows)) << "no name was read";
  // One name at least, and all but two at most.
  constexpr size_t kRead = kDots + 1;
  ASSERT_THAT(PartOfNames(false, kRead), IsOk());
  ASSERT_OK_AND_ASSIGN(auto moved, Rows());
  EXPECT_NE(moved, rows);
  ASSERT_THAT(PartOfNames(false, kRead), IsOk());
  EXPECT_THAT(Rows(), IsOkAndHolds(moved)) << "the same names were read";
}

// If the cache cannot write that, the client is told: no name was given.
TEST_F(ListingPartsTest, APartWhoseRowsCannotMoveFails) {
  Build();
  ReverseRows();
  Lose({Name(0)});
  Damage(Name(1));
  EXPECT_THAT(PartOfNames(false, kDots + 1), Not(IsOk()));
  ASSERT_THAT(db_.Exec(absl::StrCat("DROP TRIGGER damaged_", Name(1))), IsOk());
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// Nor if it cannot read which rows those are.
TEST_F(ListingPartsTest, APartWhoseUnknownRowsCannotBeReadFails) {
  Build();
  ReverseRows();
  int runs = 0;
  for (bool failed = true; failed; ++runs) {
    Lose({Name(0)});
    FailsAStatement failure(db_, runs + 1, {kSqlUnknownRows});
    absl::Status part = PartOfNames(false, kDots + 1).status();
    failed = failure.failed();
    EXPECT_EQ(part.ok(), !failed) << runs;
  }
  EXPECT_GT(runs, 2);  // Before the reading, and after it.
}

// btrfs gives "." and ".." of a directory that it cannot read, and then the
// error.
TEST_F(ListingPartsTest, TheDotsComeBeforeTheError) {
  Build();
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("empty"), 0755), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId empty, Id("empty"));
  NamesUnreadable() = UnreadableNames::kAfterTheFirst;
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    uint64_t fh = OpenDirectoryOf(empty);
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(empty, plus, 0, kRoom, fh));
    EXPECT_THAT(part.names, ElementsAre(".", ".."));
    EXPECT_EQ(ErrnoOf(ListPart(empty, plus, part.next, kRoom, fh).status()),
              EIO);
  }
  // ext4 gives the error alone.
  NamesUnreadable() = UnreadableNames::kAll;
  EXPECT_EQ(ErrnoOf(List(empty, false).status()), EIO);
  EXPECT_EQ(ErrnoOf(List(empty, true).status()), EIO);
}

// A name that is gone is not in the backing's listing, so it is not given
// either: an unknown one, or one that the cache still knows, as after a power
// loss with a start that could not read the directory.
TEST_F(ListingPartsTest, AGoneNameIsNotListedAfterAFailure) {
  constexpr size_t kGone = 3;
  constexpr size_t kKnownGone = 4;
  Build();
  std::vector<std::string> left = whole_;
  for (size_t gone : {kGone, kKnownGone}) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", Name(gone))), 0),
        IsOk());
    std::erase(left, Name(gone));
  }
  Lose({Name(0), Name(1), Name(kGone)});
  // (dcfs knows the directory as it is now, but not that the names are gone.)
  ASSERT_THAT(RefreshAttrs(ctx_, request_, d_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, true), IsOk());
  ASSERT_EQ(Cached(d_, Name(kKnownGone)).first, LookupResult::Kind::kFound);
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(left)));
}

// Nor is the name that dcfs gave a removed file.
TEST_F(ListingPartsTest, AHiddenNameIsNotListedOnAFailingDisk) {
  Build();
  HideRemovedFiles();
  ASSERT_EQ(Lookup(d_, Name(1)).first.error, 0);
  ASSERT_EQ(Unlink(d_, Name(1)).error, 0);
  ASSERT_THAT(HiddenIn(Path("d")), IsOkAndHolds(SizeIs(1)));
  std::vector<std::string> left = whole_;
  std::erase(left, Name(1));
  Unlist();
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(testing::UnorderedElementsAreArray(left)));
}

// But if the directory itself cannot be opened any more, the listing gives
// nothing, as the backing's, and says so: it is not that name alone.
TEST_F(ListingPartsTest, ADirectoryThatCannotBeOpenedGivesNoNames) {
  Build();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    Unlist();
    OpenByHandleFailures() = {EIO, EIO};
    EXPECT_EQ(ErrnoOf(List(d_, plus).status()), EIO);
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    OpenByHandleFailures().clear();
    EXPECT_THAT(List(d_, plus),
                IsOkAndHolds(::testing::UnorderedElementsAreArray(whole_)));
  }
}

// Where the names are read alone, for one cannot be probed, a listing whose
// every request is interrupted comes to its end, with each name once.
TEST_F(ListingPartsTest, AnInterruptedReadingOfTheNamesGivesEachOnce) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  interrupts_.at = 1;
  std::vector<std::string> names;
  ListingPart part;
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next, kRoom, fh));
    absl::c_copy(part.names, std::back_inserter(names));
  } while (!part.names.empty());
  EXPECT_THAT(names, ElementsAreArray(whole_));
}

// An interrupt that the backing's own getdents64 reports ends the reading: the
// request says so.
TEST_F(ListingPartsTest, AnInterruptedGetdentsIsNoAnswer) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  NamesUnreadable() = UnreadableNames::kInterrupted;
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, 0, kRoom, fh).status()), EINTR);
  EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
  NamesUnreadable() = UnreadableNames::kNone;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
}

// Bytes that no kernel writes end the reading as an error does: the names
// before them are listed, and then it.
TEST_F(ListingPartsTest, AMalformedReadingEndsWithAnError) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  NameToHandleFailure() = EIO;
  ShortGetdents() = 1;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  ShortGetdents() = 0;
  EXPECT_THAT(part.names, ::testing::SizeIs(whole_.size() - 1));
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next, kRoom, fh).status()), EIO);
}

// The cache's own errors are no failure of the backing's: they end the listing
// that goes by its names too.
TEST_F(ListingPartsTest, ACacheThatCannotBeReadEndsAListingOfTheNames) {
  Build();
  for (std::string_view table : {"dentries", "inodes"}) {
    SCOPED_TRACE(table);
    Lose({Name(0)});
    uint64_t fh = OpenDirectoryOf(d_);
    NameToHandleFailure() = EIO;
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh));
    ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
    ASSERT_THAT(
        db_.Exec(absl::StrCat("ALTER TABLE ", table, " RENAME TO moved")),
        IsOk());
    EXPECT_THAT(ListPart(d_, false, part.next, kRoom, fh), Not(IsOk()));
    ASSERT_THAT(db_.Exec(absl::StrCat("ALTER TABLE moved RENAME TO ", table)),
                IsOk());
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, part.next, kRoom, fh));
    EXPECT_THAT(part.names, ElementsAreArray(From(kDots + 1)));
  }
}

// Nor is a damaged row, of an entry or of what "." and ".." are.
TEST_F(ListingPartsTest, ADamagedRowEndsAListingOfTheNames) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult found, CachedLookup(ctx_, d_, Name(2)));
  uint64_t fh = OpenDirectoryOf(d_);
  Lose({Name(0)});
  NameToHandleFailure() = EIO;
  ASSERT_THAT(ListPart(d_, false, 0, RoomFor(First(kDots + 1)), fh), IsOk());
  ASSERT_EQ(NameToHandleFailure(), 0) << "not probed";
  checker_->RecordViolations(true);  // The damaged row is its finding.
  for (InodeId id : {found.id, d_, kRootInode}) {
    SCOPED_TRACE(id);
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE inodes SET atime_ns = 2000000000 WHERE id = ", id)),
                IsOk());
    EXPECT_THAT(ListPart(d_, true, 0, kRoom, fh), Not(IsOk()));
    RepairRows();
    EXPECT_THAT(ListPart(d_, true, 0, kRoom, fh), IsOk());
  }
}

// A name whose record the cache cannot make (its disk is full) says nothing of
// the backing's directory, which is not read for it.
TEST_F(ListingPartsTest, ANameThatCannotBeRecordedReadsNoDirectory) {
  Build();
  Lose({Name(1)});
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_present BEFORE UPDATE ON "
                       "dentries WHEN NEW.state = 'present' "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0));
  observers_->Remove(&reads);
  EXPECT_THAT(part.names, ElementsAreArray(First(kDots + 1)));
  EXPECT_THAT(List(d_, false, part.next), Not(IsOk()));
  EXPECT_EQ(reads.count, 0);
}

// A name that cannot be read in a directory that is found changed is asked for
// again once that is read anew: the listing is of all that is there now.
TEST_F(ListingPartsTest, AChangedDirectoryIsReadAgainAfterAFailedProbe) {
  Build();
  Lose({Name(1)});
  WriteFile(Path("d/new"));
  NameToHandleFailure() = EIO;
  std::vector<std::string> now = whole_;
  now.emplace_back("new");
  EXPECT_THAT(List(d_, false),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(now)));
  EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
}

// If it cannot be read anew, its names are read alone, to the error.
TEST_F(ListingPartsTest, AChangedDirectoryThatCannotBeReadEndsWithTheError) {
  Build();
  Lose({Name(1)});
  uint64_t fh = OpenDirectoryOf(d_);
  // The change is found as the name is probed.
  NameToHandleHook() = [&] {
    NameToHandleHook() = {};
    EXPECT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
    NamesUnreadable() = UnreadableNames::kAfterTheFirst;
  };
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, false, 0, kRoom, fh));
  EXPECT_THAT(part.names, ElementsAreArray(whole_));
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, part.next, kRoom, fh).status()), EIO);
}

// A name that is there needs its row, whose number is its offset: one that a
// change of the directory kept from being recorded is EAGAIN, not asked again.
TEST_F(ListingPartsTest, AnUnrecordedNameIsEagain) {
  Build();
  Lose({Name(0)});
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  CountBackingCalls asked("ProbeChild");
  observers_->Add(&asked);
  EXPECT_EQ(ErrnoOf(List(d_, false).status()), EAGAIN);
  observers_->Remove(&asked);
  observers_->Remove(&mutate);
  EXPECT_EQ(asked.count, 1);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(ElementsAreArray(whole_)));
}

// So are those before one that cannot be recorded: each may be the old one.
TEST_F(ListingPartsTest, AChangeCountsForTheNamesBeforeABadOne) {
  Build();
  ASSERT_OK_AND_ASSIGN(LookupResult bad, CachedLookup(ctx_, d_, Name(1)));
  Lose({Name(0), Name(1)});
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "CREATE TEMP TRIGGER damaged BEFORE UPDATE ON inodes WHEN "
                  "NEW.id = ",
                  bad.id, " BEGIN SELECT RAISE(FAIL, 'damaged'); END")),
              IsOk());
  MutateAfterTheProbe mutate;
  observers_->Add(&mutate);
  EXPECT_EQ(ErrnoOf(ListPart(d_, false, kDots).status()), EAGAIN);
  observers_->Remove(&mutate);
}

// A lookup in a directory that is not listed is answered though it is
// interrupted from its arrival, with one probe: the other names stay unknown.
TEST_F(DirCacheFSTest, AnInterruptedLookupIsAnswered) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  WriteFile(Path("d/g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  EXPECT_EQ(Lookup(d, "f").first.error, 0);
  EXPECT_EQ(*probes, 1);
  EXPECT_EQ(Cached(d, "g").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_FALSE(ctx_.db.InTransaction());
  EXPECT_EQ(Lookup(d, "none").second.nodeid, 0U);
  ctx_.interrupts = &NoInterrupts();
}

// A directory of more names than one request probes.
class ProbesOfARequestTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kNames = 40;

  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (size_t i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat("d/f", i)));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    observers_->Add(&probes_);
  }
  void TearDown() override {
    observers_->Remove(&probes_);
    DirCacheFSTest::TearDown();
  }

  absl::StatusOr<std::vector<std::string>> Unknown() {
    ASSIGN_OR_RETURN(std::vector<UnknownRow> rows,
                     ListUnknownRows(ctx_, d_, 0, kNames));
    std::vector<std::string> names;
    names.reserve(rows.size());
    for (UnknownRow &row : rows) names.push_back(std::move(row.name));
    return names;
  }

  InodeId d_ = 0;
  CountBackingCalls probes_ = CountBackingCalls("ProbeChild");
};

// The names that the first request does not probe are all known to be there,
// but unknown, in the order of their inode numbers, and nothing is read or
// probed twice. No proof, and none tried: it is of the rows that SQLite keeps
// between two requests (formal/listing.tla has the rule).
TEST_F(ProbesOfARequestTest, KeepsWhatItProbed) {
  Build();
  constexpr size_t kDots = 2;
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, true, 0));
  EXPECT_THAT(part.names, SizeIs(kDots + kProbesOfOneRequest));
  EXPECT_EQ(probes_.count, static_cast<int>(kProbesOfOneRequest));
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> unknown, Unknown());
  EXPECT_THAT(unknown, SizeIs(kNames - kProbesOfOneRequest));
  std::vector<uint64_t> numbers;
  numbers.reserve(unknown.size());
  for (const std::string &name : unknown) {
    numbers.push_back(InoOf(Path(absl::StrCat("d/", name))));
  }
  EXPECT_TRUE(absl::c_is_sorted(numbers));
  // No name is absent for not being probed, and one that is not there costs no
  // read.
  EXPECT_EQ(Cached(d_, unknown.front()).first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Lookup(d_, unknown.front()).first.error, 0);
  EXPECT_EQ(probes_.count, static_cast<int>(kProbesOfOneRequest) + 1);
  EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kNegative);

  CountBackingCalls reads("getdents64");
  observers_->Add(&reads);
  size_t given = part.names.size();
  while (!part.names.empty()) {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
    given += part.names.size();
  }
  observers_->Remove(&reads);
  EXPECT_EQ(given, kDots + kNames);
  EXPECT_EQ(reads.count, 0);
  EXPECT_EQ(probes_.count, static_cast<int>(kNames));

  // If the directory was found changed, each is probed again: it may be another
  // object's by now, with the number of the one before.
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  EXPECT_THAT(List(d_, true),
              IsOkAndHolds(SizeIs(kDots + kProbesOfOneRequest)));
  EXPECT_EQ(probes_.count, static_cast<int>(kNames + kProbesOfOneRequest));
}

// A listing that a change of the directory overlapped records nothing of it:
// its names may be the old ones. No proof, and none tried: SQLite holds the
// directory's epoch, which decides it (formal/dcfs.tla has the rule).
TEST_F(ProbesOfARequestTest, IsDroppedIfTheDirectoryChanged) {
  Build();
  AtBackingCall change("getdents64", [&](int /*read*/) {
    ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  });
  observers_->Add(&change);
  EXPECT_EQ(ErrnoOf(List(d_, true).status()), EAGAIN);
  observers_->Remove(&change);
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(false));
  EXPECT_THAT(Unknown(), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Cached(d_, "f0").first, LookupResult::Kind::kUnknown);
}

// A listing that is interrupted once it has probed two of three names, traced:
// the third stays unknown, and the listing after it resolves it. No proof, and
// none tried: it makes a trace of the code for the model to judge.
TEST_F(DirCacheFSTest, AnInterruptedListingIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (const char *name : {"a", "b", "c"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  // The first is before the second name.
  constexpr int kBeforeTheThird = 2;
  interrupts.at = kBeforeTheThird;
  EXPECT_THAT(List(d, true), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::vector<UnknownRow> left,
                       ListUnknownRows(ctx_, d, 0, /*limit=*/3));
  EXPECT_THAT(left, SizeIs(1));
  interrupts.at = 0;
  EXPECT_THAT(List(d, true), IsOkAndHolds(::testing::SizeIs(5)));
  ctx_.interrupts = &NoInterrupts();
}

// One that has read a part of the names records those, and the next goes on
// with it though names changed, traced. No proof, and none tried: it makes a
// trace of the code for the model to judge.
TEST_F(DirCacheFSTest, APopulationOfAPartOfTheNamesIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (std::string_view name : {"a", "b", "c"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  StartTrace();
  // One name for each getdents64: two for the request, which asks once more.
  constexpr size_t kOneName = 3 * sizeof(uint64_t);
  MostGetdents() = kOneName;
  EXPECT_THAT(List(d, false), IsOkAndHolds(SizeIs(2 + 2)));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  MostGetdents() = 0;
  EXPECT_EQ(Mkdir(d, "e").first.error, 0);
  EXPECT_EQ(Unlink(d, "a").error, 0);
  ListingPart part;
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d, false, part.next));
  } while (!part.names.empty());
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "b", "c", "e")));
}

// The first request that lists a large directory reads the names of one
// getdents64, however much room its reply has, so that it holds up every other
// request no longer (russ, 2026-12-28: "No, read only what was asked"). A
// READDIR gives what the directory says of each name, and probes none; a
// READDIRPLUS probes no more than kProbesOfOneRequest. ListingPartTest proves
// the bounds of a part. No proof of the rest, and none tried: how the kernel's
// getdents64 divides a directory, and that a request of SQLite's rows asks
// through them.
TEST_F(DirCacheFSTest, AListingRequestReadsOnePartAndProbesFewNames) {
  constexpr int kNames = 1200;
  for (std::string_view dir : {"plain", "plus"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
    for (int i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat(dir, "/", LongName(i))));
    }
  }
  Start();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    ASSERT_OK_AND_ASSIGN(InodeId d, Id(plus ? "plus" : "plain"));
    CountBackingCalls reads("getdents64");
    CountBackingCalls probes("ProbeChild");
    observers_->Add(&reads);
    observers_->Add(&probes);
    constexpr uint32_t kRoom = 1 << 20;
    ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d, plus, 0, kRoom));
    observers_->Remove(&probes);
    observers_->Remove(&reads);
    EXPECT_GT(part.names.size(), kProbesOfOneRequest);
    EXPECT_EQ(reads.count, 1);
    EXPECT_EQ(probes.count, plus ? static_cast<int>(kProbesOfOneRequest) : 0);
  }
}

// Directories that only READDIR lists.
class PlainListingTest : public DirCacheFSTest {
 protected:
  // What a listing says of a name: the inode number, and the file type.
  using Said = std::pair<uint64_t, mode_t>;
  static constexpr int kNames = 5;

  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/dir"), 0755), IsOk());
    ASSERT_THAT(BackingSymlinkat("file", DirFd::Cwd(), Path("d/link")), IsOk());
    for (std::string_view name : {"d/file", "d/gone", "d/moved"}) {
      WriteFile(Path(name));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    observers_->Add(&probes_);
    observers_->Add(&reads_);
  }
  void TearDown() override {
    observers_->Remove(&reads_);
    observers_->Remove(&probes_);
    DirCacheFSTest::TearDown();
  }

  // d as one READDIR gives it.
  absl::btree_map<std::string, Said> Listed() {
    struct fuse_read_in in = {};
    in.size = kPageBytes;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_READDIR, static_cast<uint64_t>(d_), body);
    EXPECT_EQ(reply.error, 0);
    absl::btree_map<std::string, Said> listed;
    const std::string &p = reply.payload;
    for (size_t pos = 0; pos < p.size();) {
      struct fuse_dirent d{};
      ReadBytes(p, d, pos);
      listed[p.substr(pos + FUSE_NAME_OFFSET, d.namelen)] = {
          d.ino, ModeOfDirentType(static_cast<uint8_t>(d.type))};
      pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.namelen);
    }
    listed.erase(".");
    listed.erase("..");
    return listed;
  }
  // What lstat(2) says of `name` in d on the backing filesystem.
  std::pair<const std::string, Said> There(const std::string &name) {
    absl::StatusOr<struct stat> st = BackingFstatat(
        DirFd::Cwd(), Path(absl::StrCat("d/", name)), AT_SYMLINK_NOFOLLOW);
    CHECK_OK(st);
    return {name, {st->st_ino, st->st_mode & S_IFMT}};
  }

  InodeId d_ = 0;
  CountBackingCalls probes_ = CountBackingCalls("ProbeChild");
  CountBackingCalls reads_ = CountBackingCalls("getdents64");
};

// Each name is given as its directory says, now and from the cache, which a
// stop leaves as it is; who asks for an object has it looked at, and no other.
// ListingPartTest.ANameMetHasTheRowThatTheReadingShows proves which row a name
// gets. No proof of the rest, and none tried: what is compared is the kernel's
// answer, and what SQLite holds after a stop.
TEST_F(PlainListingTest, IsOfWhatTheDirectorySays) {
  Build();
  auto as_there =
      UnorderedElementsAre(There("dir"), There("file"), There("gone"),
                           There("link"), There("moved"));
  EXPECT_THAT(Listed(), as_there);
  int read = reads_.count;
  EXPECT_THAT(Listed(), as_there);
  ASSERT_THAT(EndRun(), IsOk());
  ASSERT_THAT(StartRun(ctx_, request_, "boot", kMountId), IsOk());
  EXPECT_THAT(Listed(), as_there);
  EXPECT_EQ(reads_.count, read);
  EXPECT_EQ(probes_.count, 0);
  EXPECT_EQ(Lookup(d_, "file").first.error, 0);
  EXPECT_EQ(probes_.count, 1);
  constexpr int kDots = 2;
  EXPECT_THAT(PlusEntries(d_), IsOkAndHolds(SizeIs(kDots + kNames)));
  EXPECT_EQ(probes_.count, kNames);
  EXPECT_THAT(Listed(), as_there);
}

// A name that was only listed is no more so once it changed through dcfs, or
// its directory was found changed. The proof of what a reading then makes of
// its row is ListingPartTest.ANameMetHasTheRowThatTheReadingShows. No proof of
// the rest, and none tried: another program changes the backing filesystem in
// it.
TEST_F(PlainListingTest, ForgetsWhatChanged) {
  Build();
  EXPECT_THAT(Listed(), SizeIs(kNames));
  EXPECT_EQ(Unlink(d_, "gone").error, 0);
  EXPECT_EQ(Rename(d_, "moved", d_, "file").error, 0);
  EXPECT_EQ(Mkdir(d_, "made").first.error, 0);
  EXPECT_THAT(Listed(), UnorderedElementsAre(There("dir"), There("file"),
                                             There("link"), There("made")));
  // Only the directory's times tell dcfs of what follows, and before Linux 6.13
  // they stay as they were in the tick of the last change (coarse_clock.h).
  ASSERT_THAT(WaitOutEveryStamp(), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/link"), 0), IsOk());
  WriteFile(Path("d/link"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/dir"), AT_REMOVEDIR),
              IsOk());
  // (Who asks for an object there finds that the directory changed.)
  EXPECT_EQ(Lookup(d_, "link").first.error, 0);
  EXPECT_THAT(Listed(), UnorderedElementsAre(There("file"), There("link"),
                                             There("made")));
}

// A SETATTR of a removed object reads the object's ids from its kept
// descriptor first (for the caller's namespaced CAP_FSETID): StatFd, before
// SetAttrFd, which has its own read. The one failed read is the SETATTR's
// error, and nothing is changed.
TEST_F(DirCacheFSTest,
       SetattrOfARemovedFileFailsWhenItsDescriptorCannotBeRead) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(held_fd));

  CountBackingCalls stat_fd("StatFd");
  CountBackingCalls set_attr_fd("SetAttrFd");
  observers_->Add(&stat_fd);
  observers_->Add(&set_attr_fd);
  StatxFailure() = EIO;
  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, -EIO);
  observers_->Remove(&set_attr_fd);
  observers_->Remove(&stat_fd);
  EXPECT_EQ(stat_fd.count, 1);
  EXPECT_EQ(set_attr_fd.count, 0) << "the failure came before SetAttrFd";
  ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstat(held_fd));
  EXPECT_EQ(after.st_mode, before.st_mode);
}

// Interrupted from its arrival, a readdir of an uncached empty directory gives
// what a whole one does: its reading has no second part to leave out.
TEST_F(DirCacheFSTest, AnInterruptedReaddirOfAnEmptyDirectoryIsWhole) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  EXPECT_THAT(List(d, false), IsOkAndHolds(ElementsAre(".", "..")));
  EXPECT_THAT(List(d, false, /*offset=*/2), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ctx_.interrupts = &NoInterrupts();
}

// Counts how often a name is given an unknown row, or found to have a row.
class CountRowsAskedFor {
 public:
  explicit CountRowsAskedFor(sqlite3::Connection &db) : db_(db) {
    EXPECT_EQ(
        sqlite3_trace_v2(
            db_.Get(), SQLITE_TRACE_STMT,
            [](unsigned /*event*/, void *absl_nonnull self,
               void *absl_nullable /*statement*/, void *absl_nullable sql) {
              if (static_cast<const char *>(sql) == kSqlPutDentry) {
                ++static_cast<CountRowsAskedFor *>(self)->count_;
              }
              return 0;
            },
            this),
        SQLITE_OK);
  }
  CountRowsAskedFor(const CountRowsAskedFor &) = delete;
  CountRowsAskedFor(CountRowsAskedFor &&) = delete;
  CountRowsAskedFor &operator=(const CountRowsAskedFor &) = delete;
  CountRowsAskedFor &operator=(CountRowsAskedFor &&) = delete;
  ~CountRowsAskedFor() {
    EXPECT_EQ(sqlite3_trace_v2(db_.Get(), 0, nullptr, nullptr), SQLITE_OK);
  }
  int64_t count() const { return count_; }

 private:
  sqlite3::Connection &db_;
  int64_t count_ = 0;
};

// A directory of more names than two getdents64 buffers, whose reading takes
// several requests (row F3120; formal/listing.tla, rule 4).
class ReadingInPartsTest : public DirCacheFSTest {
 protected:
  static constexpr int kNames = 2900;
  // The getdents64 calls of a whole reading: three with names, and the end.
  static constexpr int kReads = 4;
  // After so many requests names are left: the last one reads the end too.
  static constexpr int kWaits = 2;

  void Build() {
    MakeLargeDirectory("d");
    StartCounting();
  }
  void StartCounting() {
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    observers_->Add(&reads_);
    observers_->Add(&probes_);
  }
  void MakeLargeDirectory(std::string_view dir) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
    for (int i = 0; i < kNames; ++i) {
      WriteFile(Path(absl::StrCat(dir, "/", LongName(i))));
    }
  }
  void TearDown() override {
    observers_->Remove(&probes_);
    observers_->Remove(&reads_);
    ctx_.interrupts = &NoInterrupts();
    DirCacheFSTest::TearDown();
  }

  // Reads the next part of `dir`, as a request that needs it, and not the last.
  void ReadAPart(InodeId dir) {
    EXPECT_THAT(ListUntilComplete(ctx_, request_, dir), IsOkAndHolds(false));
  }
  // The same while d changes, so that nothing read is recorded.
  void ReadAPartAmidAChange() {
    ReadAPartAmidAChange([&] {
      AssertMayWaitForDisk();
      ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, d_, {}));
      mutation.End();
    });
  }
  void ReadAPartAmidAChange(absl::FunctionRef<void()> make_change) {
    AtBackingCall change("getdents64", [&](int /*read*/) { make_change(); });
    observers_->Add(&change);
    EXPECT_EQ(ErrnoOf(ListUntilComplete(ctx_, request_, d_).status()), EAGAIN);
    observers_->Remove(&change);
    EXPECT_TRUE(ctx_.interrupted_readings.EpochOf(d_).has_value());
  }
  // Lists d from its start to its end, and probes each name, if `plus`.
  absl::StatusOr<std::vector<std::string>> ListWhole(bool plus = true) {
    std::vector<std::string> names;
    ListingPart part;
    do {
      ASSIGN_OR_RETURN(part, ListPart(d_, plus, part.next));
      absl::c_copy(part.names, std::back_inserter(names));
    } while (!part.names.empty());
    return names;
  }
  // What d holds on the backing filesystem, as ListWhole gives it.
  std::vector<std::string> Held() {
    std::vector<std::string> names = {".", ".."};
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY | O_DIRECTORY);
    EXPECT_THAT(fd, IsOk());
    std::vector<char> buf(kRoomyListingBuffer);
    while (fd.ok()) {
      absl::StatusOr<ssize_t> got =
          BackingGetdents64(*fd, buf.data(), buf.size());
      EXPECT_THAT(got, IsOk());
      if (!got.ok() || *got == 0) break;
      EXPECT_THAT(ForEachDirentName(
                      std::span(buf).first(static_cast<size_t>(*got)),
                      [&](std::string_view name) { names.emplace_back(name); }),
                  IsOk());
    }
    return names;
  }

  // As a lookup of `name` alone, before, left it.
  void KnowAbsent(std::string_view name) {
    ASSERT_THAT(SetNegative(ctx_, d_, name), IsOk());
  }

  // One request that lists d: the names of it that it probed, and gave.
  std::vector<std::string> ListOnce() {
    EXPECT_THAT(List(d_, true), IsOk());
    std::vector<std::string> known = Known();
    EXPECT_THAT(known, SizeIs(kProbesOfOneRequest));
    EXPECT_EQ(reads_.count, 1);
    return known;
  }
  // The names of d that the cache knows to be there.
  std::vector<std::string> Known() {
    std::vector<std::string> known;
    for (int i = 0; i < kNames; ++i) {
      if (Cached(d_, LongName(i)).first == LookupResult::Kind::kFound) {
        known.push_back(LongName(i));
      }
    }
    return known;
  }

  InodeId d_ = 0;
  CountBackingCalls reads_ = CountBackingCalls("getdents64");
  CountBackingCalls probes_ = CountBackingCalls("ProbeChild");
};

// A reading that takes two requests shows as well as one that the NFS client
// has no name of its own there. No proof, and none tried: it takes the kernel's
// listing in two parts.
TEST_F(ReadingInPartsTest, AReadingOfTwoRequestsEndsTheSuspicion) {
  ASSERT_NO_FATAL_FAILURE(Build());
  HideRemovedFiles();
  hidden_->Suspect(AnswerMark(ctx_.answers, d_), d_, {});
  ReadAPart(d_);
  EXPECT_THAT(ListAndProbe(ctx_, d_), IsOk());
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_FALSE(hidden_->IsSuspect(d_));
}

// Each request reads on from where the last one ended, so the directory is read
// once. And a request gives rows to the names that it read, not to those of
// every part before: a listing would take time that grows with the square of
// the directory's size. No proof, and none tried: the place is the kernel's, in
// an open directory.
TEST_F(ReadingInPartsTest, EachRequestGoesOnWithIt) {
  Build();
  CountRowsAskedFor rows(db_);
  for (int read = 1; read <= kWaits; ++read) {
    ReadAPart(d_);
    EXPECT_EQ(reads_.count, read);
  }
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  EXPECT_EQ(rows.count(), kNames);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kNames);
}

// What was probed is recorded as each request leaves, so nothing is probed
// twice; no name is absent before the last part is read, and none is read while
// there is one to give. No proof, and none tried: it counts the kernel's calls
// over several requests, with SQLite's rows between them.
TEST_F(ReadingInPartsTest, EachRequestRecordsWhatItProbed) {
  Build();
  ListingPart part;
  constexpr int kRequests = 3;
  for (int request = 1; request <= kRequests; ++request) {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
    size_t probed = kProbesOfOneRequest * static_cast<size_t>(request);
    EXPECT_EQ(probes_.count, static_cast<int>(probed));
    EXPECT_EQ(reads_.count, 1);
    EXPECT_THAT(Known(), SizeIs(probed));
    EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kUnknown);
  }
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kNames);
  EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kNegative);
}

// A lookup leaves it as it is, and answers for its own name, there or not. The
// next listing goes on with it, and has each name once. No proof, and none
// tried: the place is the kernel's, in an open directory.
TEST_F(ReadingInPartsTest, ALookupLeavesIt) {
  Build();
  ReadAPart(d_);
  ASSERT_EQ(reads_.count, 1);
  auto [none, no_entry] = Lookup(d_, "none");
  EXPECT_EQ(none.error, 0);
  EXPECT_EQ(no_entry.nodeid, 0U);
  std::vector<std::string> held = Held();
  auto [last, entry] = Lookup(d_, held.back());
  EXPECT_EQ(last.error, 0);
  EXPECT_NE(entry.nodeid, 0U);
  EXPECT_EQ(reads_.count, 1);
  EXPECT_THAT(ChildrenComplete(ctx_, d_), IsOkAndHolds(false));
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(held)));
  EXPECT_EQ(reads_.count, kReads);
}

// So a program that has a signal pending at each of its requests comes to the
// end of the listing, with each name once, as on a local disk: a request gives
// a name or more, and reads one part to do so, the last with the end. No proof,
// and none tried: formal/listing.tla has the rule (ReadingEnds), and this that
// the code with the kernel and SQLite follows it.
TEST_F(ReadingInPartsTest, AListingInterruptedAtEachRequestComesToItsEnd) {
  // Longer names than Build's, so that as many parts take fewer requests.
  constexpr int kLongNames = 600;
  constexpr size_t kLength = 240;  // of each, before its number
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kLongNames; ++i) {
    WriteFile(Path(absl::StrCat("d/", std::string(kLength, 'n'), i)));
  }
  StartCounting();
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  std::vector<std::string> names;
  ListingPart part;
  do {
    int before = reads_.count;
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
    EXPECT_LE(reads_.count, before + 2);
    absl::c_copy(part.names, std::back_inserter(names));
  } while (!part.names.empty());
  EXPECT_THAT(names, ::testing::UnorderedElementsAreArray(Held()));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(probes_.count, kLongNames);
}

// Once another program changed the directory nobody knows its names. A listing
// of the names alone reads them again, one part in a request, and still looks
// at no object. What a request does next is proved:
// ListingPartTest.ARequestDoesNoMoreThanItsReplyNeeds. No proof of the rest,
// and none tried: another program changes the backing filesystem in it, and the
// place is the kernel's.
TEST_F(ReadingInPartsTest, ANamesListingAfterAChangeBehindLooksAtNone) {
  Build();
  EXPECT_THAT(ListWhole(false), IsOk());
  ASSERT_EQ(reads_.count, kReads);
  WriteFile(Path("d/made"));
  // (Who asks for an object there finds that the directory changed.)
  EXPECT_EQ(Lookup(d_, LongName(0)).first.error, 0);
  int probed = probes_.count;
  EXPECT_THAT(ListWhole(false),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(probes_.count, probed);
  EXPECT_EQ(reads_.count, 2 * kReads);
}

// Where the next part cannot be read, the request that needs it says so, as the
// backing's own would, after every name of the part before; the one after goes
// on from there. No proof, and none tried: it is the kernel that fails.
TEST_F(ReadingInPartsTest, APartThatCannotBeReadIsAnError) {
  Build();
  ReadAPart(d_);
  NamesUnreadable() = UnreadableNames::kAll;
  std::vector<std::string> names;
  off_t next = 0;
  absl::StatusOr<ListingPart> part = ListPart(d_, false, next);
  while (part.ok() && !part->names.empty()) {
    absl::c_copy(part->names, std::back_inserter(names));
    next = part->next;
    part = ListPart(d_, false, next);
  }
  NamesUnreadable() = UnreadableNames::kNone;
  EXPECT_EQ(ErrnoOf(part.status()), EIO);
  EXPECT_THAT(names, Not(IsEmpty()));
  do {
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, false, next));
    absl::c_copy(part->names, std::back_inserter(names));
    next = part->next;
  } while (!part->names.empty());
  EXPECT_THAT(names, ::testing::UnorderedElementsAreArray(Held()));
}

// Where every name that was read is gone by the time it is looked at, an empty
// reply would be the end: the request reads the next part for a name. No proof,
// and none tried: formal/listing.tla has the rule (GivenByTheEnd), and this
// that the code with the kernel and SQLite follows it.
TEST_F(ReadingInPartsTest, APartWhoseNamesAreGoneIsNotTheEnd) {
  Build();
  ReadAPart(d_);
  ASSERT_OK_AND_ASSIGN(std::vector<UnknownRow> rows,
                       ListUnknownRows(ctx_, d_, 0, kNames));
  std::vector<std::string> gone;
  gone.reserve(kNames);
  for (const UnknownRow &row : rows) gone.push_back(row.name);
  for (int i = 0; i < kNames; ++i) {
    if (Cached(d_, LongName(i)).first == LookupResult::Kind::kFound) {
      gone.push_back(LongName(i));
    }
  }
  ASSERT_LT(gone.size(), static_cast<size_t>(kNames));
  for (const std::string &name : gone) {
    EXPECT_EQ(Unlink(d_, name).error, 0);
  }
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  EXPECT_THAT(List(d_, true, /*offset=*/2), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// Nor where they go behind dcfs's back, between the read and the look. No
// proof, and none tried: another program changes the backing filesystem in it.
TEST_F(ReadingInPartsTest, APartWhoseNamesGoOutOfBandIsNotTheEnd) {
  Build();
  std::vector<std::string> names = Held();
  std::string last = names.back();
  names.pop_back();
  AtBackingCall first_probe("ProbeChild", [&](int count) {
    if (count != 1) return;
    EXPECT_EQ(reads_.count, 1);
    for (const std::string &name : names) {
      if (name == "." || name == "..") continue;
      EXPECT_THAT(
          BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", name)), 0),
          IsOk());
    }
  });
  observers_->Add(&first_probe);
  EXPECT_THAT(List(d_, true, /*offset=*/2), IsOkAndHolds(ElementsAre(last)));
  observers_->Remove(&first_probe);
}

// Nor where each name that was read came before in the listing: the request
// reads on, here to the one that is new.
TEST_F(ReadingInPartsTest, APartOfNamesGivenBeforeIsNotTheEnd) {
  Build();
  std::string last = Held().back();
  std::string path = Path(absl::StrCat("d/", last));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  ListingPart part;
  off_t end = 0;
  do {
    end = part.next;
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
  } while (!part.names.empty());
  WriteFile(path);
  ASSERT_EQ(Held().back(), last);
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  EXPECT_THAT(List(d_, true, end), IsOkAndHolds(ElementsAre(last)));
}

// A reply with no room for its first name is empty, as after a whole reading:
// it reads no further for one. No proof, and none tried: it counts the kernel's
// calls for a request on SQLite's rows.
TEST_F(ReadingInPartsTest, ATinyBufferReadsNoFurther) {
  Build();
  // The first name is known, so only the room keeps it from the reply.
  ASSERT_THAT(ListOnce(), Not(IsEmpty()));
  FakeInterrupts interrupts;
  interrupts.at = 1;
  ctx_.interrupts = &interrupts;
  constexpr uint32_t kTiny = 16;
  ASSERT_OK_AND_ASSIGN(ListingPart part,
                       ListPart(d_, true, /*offset=*/2, kTiny));
  EXPECT_THAT(part.names, IsEmpty());
  EXPECT_EQ(reads_.count, 1);
}

// Another request's change in flight keeps what was read from being recorded; a
// lookup is answered all the same. No proof, and none tried: it takes a
// mutation in flight, with SQLite's rows of both.
TEST_F(ReadingInPartsTest, ALookupThatCannotRecordItIsAnswered) {
  AssertMayWaitForDisk();
  Build();
  std::string name = LongName(0);
  ASSERT_OK_AND_ASSIGN(Mutation other, BeginCreate(ctx_, d_, "other"));
  auto [reply, entry] = Lookup(d_, name);
  EXPECT_EQ(reply.error, 0);
  EXPECT_NE(entry.nodeid, 0U);
  other.End();
}

// The cache's disk may be full when the names read so far are recorded: the
// error is told, and the listing whole once there is room. No proof, and none
// tried: the error is SQLite's.
TEST_F(ReadingInPartsTest, AFullCacheDiskIsTold) {
  Build();
  ASSERT_THAT(db_.Exec("CREATE TABLE filler (b BLOB)"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 1"), IsOk());
  absl::Status filled = absl::OkStatus();
  while (filled.ok()) {
    filled = db_.Exec("INSERT INTO filler VALUES (zeroblob(3000))");
  }
  ASSERT_EQ(StatusToErrno(filled), ENOSPC) << filled;
  EXPECT_EQ(ErrnoOf(List(d_, true).status()), ENOSPC);
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 100000"), IsOk());
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// Only a directory that is not whole is read. No proof, and none tried: it
// counts the kernel's calls for a request on SQLite's rows.
TEST_F(ReadingInPartsTest, AWholeListingIsNotReadAgain) {
  Build();
  for (int read = 1; read <= kWaits; ++read) ReadAPart(d_);
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  EXPECT_EQ(reads_.count, kReads);
}

// What the observers (the trace's recorder) are told that a request has read is
// every name that the reading has come to. No proof, and none tried: the parts
// are as the kernel divides the directory.
TEST_F(ReadingInPartsTest, EachReadTellsOfTheNamesBeforeToo) {
  class NamesTold final : public ProtocolEvents {
   public:
    void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                      ListingFn listing) override {
      names.clear();
      listing([&](std::string_view name, const NameProbe & /*probe*/) {
        names.insert(std::string(name));
      });
    }
    absl::btree_set<std::string> names;
  };
  Build();
  NamesTold told;
  observers_->Add(&told);
  absl::btree_set<std::string> before;
  for (int read = 1; read <= kWaits; ++read) {
    ReadAPart(d_);
    EXPECT_GT(told.names.size(), before.size());
    EXPECT_TRUE(absl::c_includes(told.names, before));
    before = told.names;
  }
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  EXPECT_THAT(told.names, ::testing::SizeIs(kNames));
  observers_->Remove(&told);
}

// A part that could not be recorded (a change of the directory overlapped it)
// has its rows with the next one that is. No proof, and none tried: it is of
// SQLite's rows after two requests.
TEST_F(ReadingInPartsTest, APartNotRecordedIsRecordedLater) {
  Build();
  CountRowsAskedFor rows(db_);
  ReadAPartAmidAChange();
  EXPECT_EQ(rows.count(), 0);
  ReadAPart(d_);
  EXPECT_EQ(reads_.count, 2);
  int64_t of_two_parts = rows.count();
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  EXPECT_LT(of_two_parts, kNames);
  EXPECT_EQ(rows.count(), kNames);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// Names made, removed and renamed through dcfs between its requests leave it
// where it is, and the listing gives what is there then. No proof, and none
// tried: what an open directory gives after a change is the kernel's to say.
TEST_F(ReadingInPartsTest, AChangeOfNamesLeavesIt) {
  Build();
  ASSERT_THAT(ListWhole(), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  for (int read = 1; read <= kWaits; ++read) {
    KnowAbsent(absl::StrCat("made", read));
    KnowAbsent(absl::StrCat("renamed", read));
  }
  KnowAbsent("brief");
  reads_.count = 0;
  for (int read = 1; read <= kWaits; ++read) {
    ReadAPart(d_);
    EXPECT_EQ(reads_.count, read);
    EXPECT_EQ(Mkdir(d_, absl::StrCat("made", read)).first.error, 0);
    EXPECT_EQ(Unlink(d_, LongName(read)).error, 0);
    EXPECT_EQ(
        Rename(d_, LongName(kNames - read), d_, absl::StrCat("renamed", read))
            .error,
        0);
    // Made and removed again, and removed and made again.
    EXPECT_EQ(Mkdir(d_, "brief").first.error, 0);
    EXPECT_EQ(Rmdir(d_, "brief").error, 0);
    EXPECT_EQ(Unlink(d_, LongName(kNames / 2)).error, 0);
    EXPECT_EQ(Mkdir(d_, LongName(kNames / 2)).first.error, 0);
    EXPECT_EQ(Rmdir(d_, LongName(kNames / 2)).error, 0);
    EXPECT_EQ(
        Create(d_, LongName(kNames / 2), O_RDWR | O_CREAT | O_EXCL).reply.error,
        0);
  }
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(Cached(d_, "brief").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d_, LongName(1)).first, LookupResult::Kind::kNegative);
}

// A name made while a request goes on with the reading, at a place that this
// has passed, is there once the listing is whole (row F4161). No proof, and
// none tried: what an open directory gives after a change is the kernel's to
// say.
TEST_F(ReadingInPartsTest, ANameMadeWhileARequestReadsIsThere) {
  Build();
  std::string first = Held()[2];  // the one after "." and ".."
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", first)), 0),
              IsOk());
  ReadAPart(d_);
  ReadAPartAmidAChange([&] {
    EXPECT_EQ(Create(d_, first, O_RDWR | O_CREAT | O_EXCL).reply.error, 0);
  });
  EXPECT_THAT(ListWhole(), IsOk());
  // (That one may have had the name before the reading came to its end.)
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// Another request's whole listing ends the reading of one that is amid the
// names, whose own says so too. No proof, and none tried: the parts are as the
// kernel divides the directory.
TEST_F(ReadingInPartsTest, AWholeListingEndsTheReadingOfAnother) {
  Build();
  AtBackingCall listing("getdents64", [&](int read) {
    if (read == 1) {
      EXPECT_THAT(ListAndProbe(ctx_, d_), IsOk());
    }
  });
  observers_->Add(&listing);
  EXPECT_THAT(ListUntilComplete(ctx_, request_, d_), IsOkAndHolds(true));
  observers_->Remove(&listing);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// While a listing probes names of a directory that was found changed, another
// begins to read it, which makes the names unknown that the first has probed:
// the first gives them all the same (formal/listing_two.tla). The listing code
// is proved for such a reading (tools/parser_proof,
// list_two_read_anew_meanwhile). No proof, and none tried, that a reading does
// this: it takes SQLite's rows after two requests.
TEST_F(ReadingInPartsTest, AReadingBegunMeanwhileHidesNoNameFromAListing) {
  Build();
  ASSERT_OK_AND_ASSIGN(ListingPart before, ListPart(d_, true, 0));
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(ListingPart first, ListPart(d_, true, 0));
  ASSERT_OK_AND_ASSIGN(ListingPart second, ListPart(d_, true, first.next));
  // The first program lists from the start again; the second goes on.
  AtBackingCall probing("ProbeChild", [&](int probe) {
    if (probe != 1) return;
    ctx_.interrupted_readings.Drop(d_);  // as past the bound of their memory
    EXPECT_THAT(ListPart(d_, true, second.next), IsOk());
  });
  std::vector<std::string> names;
  ListingPart part;
  observers_->Add(&probing);
  ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, 0));
  observers_->Remove(&probing);
  ASSERT_GT(probing.count(), 0);
  while (!part.names.empty()) {
    absl::c_copy(part.names, std::back_inserter(names));
    ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
  }
  EXPECT_THAT(names, ::testing::UnorderedElementsAreArray(Held()));
}

// LOOKUPs and listings at once only add to what the cache knows: none spoils
// what another that it overlaps records. Two LOOKUPs of one name, of two names
// of one object and of an absent name, LOOKUPs while a listing reads the names,
// and a whole listing while a LOOKUP probes. No proof, and none tried: it takes
// SQLite's rows after two requests.
TEST_F(ReadingInPartsTest, LookupsAndListingsAtOnceSpoilNothing) {
  WriteFile(Path("a"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("a"), DirFd::Cwd(), Path("b"), 0),
      IsOk());
  Build();
  auto ask = [&](const std::string &name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    return std::tuple(reply.error, entry.nodeid, entry.generation,
                      entry.attr.nlink);
  };
  for (const auto &[outer, inner] :
       std::vector<std::pair<std::string, std::string>>{
           {"a", "a"}, {"a", "b"}, {"no", "no"}}) {
    SCOPED_TRACE(absl::StrCat(outer, " ", inner));
    auto alone = ask(outer);
    auto cached = Cached(kRootInode, outer);
    ASSERT_THAT(ForgetPositiveDentries(ctx_, kRootInode), IsOk());
    ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
    AtBackingCall probing("ProbeChild", [&](int probe) {
      if (probe == 1) EXPECT_EQ(ask(inner), alone);
    });
    observers_->Add(&probing);
    EXPECT_EQ(ask(outer), alone);
    observers_->Remove(&probing);
    EXPECT_EQ(probing.count(), 2);
    EXPECT_EQ(Cached(kRootInode, outer), cached);
    EXPECT_EQ(Cached(kRootInode, inner), cached);
  }

  std::vector<std::string> held = Held();
  AtBackingCall reading("getdents64", [&](int read) {
    if (read != 1) return;
    EXPECT_NE(Lookup(d_, held.back()).second.nodeid, 0U);
    EXPECT_EQ(Lookup(d_, "none").second.nodeid, 0U);
  });
  observers_->Add(&reading);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(held)));
  observers_->Remove(&reading);
  EXPECT_EQ(Cached(d_, "none").first, LookupResult::Kind::kNegative);

  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  ASSERT_THAT(ForgetPositiveDentries(ctx_, d_), IsOk());
  AtBackingCall probing("ProbeChild", [&](int probe) {
    if (probe == 1) {
      EXPECT_THAT(ListWhole(),
                  IsOkAndHolds(::testing::UnorderedElementsAreArray(held)));
    }
  });
  observers_->Add(&probing);
  EXPECT_NE(Lookup(d_, held.back()).second.nodeid, 0U);
  observers_->Remove(&probing);
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
}

// One changed behind dcfs is read again from its start. No proof, and none
// tried: another program changes the backing filesystem in it.
TEST_F(ReadingInPartsTest, AChangeBehindDcfsEndsIt) {
  Build();
  ReadAPart(d_);
  ReadAPart(d_);
  WriteFile(Path("d/new"));
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", LongName(0))), 0),
      IsOk());
  reads_.count = 0;
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
}

// A listing amid the names does not go on with one from before its directory
// was found changed. No proof, and none tried: the place is the kernel's, in an
// open directory.
TEST_F(ReadingInPartsTest, AListingAmidTheNamesBeginsAChangedDirectoryAgain) {
  Build();
  ASSERT_OK_AND_ASSIGN(ListingPart part, ListPart(d_, true, 0));
  EXPECT_EQ(reads_.count, 1);
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(part, ListPart(d_, true, part.next));
  EXPECT_EQ(reads_.count, 2);
  EXPECT_THAT(part.names, Not(IsEmpty()));
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, 1 + kReads);
}

// nfsd opens and closes the directory for each READDIR: the names are read once
// all the same, and not from the start for each. No proof, and none tried: it
// counts the kernel's calls over several requests.
TEST_F(ReadingInPartsTest, ACloseAfterEachRequestLeavesIt) {
  Build();
  std::vector<std::string> names;
  ListingPart part;
  do {
    uint64_t fh = OpenDirectoryOf(d_);
    ASSERT_OK_AND_ASSIGN(
        part, ListPart(d_, true, part.next, kRoomyListingBuffer, fh));
    ASSERT_EQ(Releasedir(d_, fh).error, 0);
    absl::c_copy(part.names, std::back_inserter(names));
  } while (!part.names.empty());
  EXPECT_THAT(names, ::testing::UnorderedElementsAreArray(Held()));
  EXPECT_EQ(reads_.count, kReads);
}

// The names of a directory that was found changed are all in doubt, those of
// the parts not yet read too: one listing of it gives none that is gone, probes
// each once, and leaves none unknown. No proof, and none tried: it counts the
// kernel's calls over several requests, with SQLite's rows between them.
TEST_F(ReadingInPartsTest, AChangedDirectoryIsProbedOnceThroughout) {
  Build();
  ASSERT_THAT(ListWhole(), IsOk());
  // chosen: some in each part, whatever order the parts have.
  constexpr int kEachOf = 100;
  for (int i = 0; i < kNames; i += kEachOf) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", LongName(i))), 0),
        IsOk());
  }
  probes_.count = 0;
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(probes_.count, kNames);
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
}

// It goes with the kernel's last lookup and with the directory. No proof, and
// none tried: it is of descriptors that the kernel has open.
TEST_F(ReadingInPartsTest, EndsWithItsDirectory) {
  Build();
  ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
  ReadAPart(d_);
  EXPECT_FALSE(ctx_.interrupted_readings.empty());
  Forget(d_, 1);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());

  auto [made, small] = Mkdir(kRootInode, "small");
  ASSERT_EQ(made.error, 0);
  EXPECT_EQ(Mkdir(small, "below").first.error, 0);
  ASSERT_THAT(MarkDirComplete(ctx_, small, false), IsOk());
  // As a reading of more names than `small` can hold and be removed below.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor small_fd,
      BackingOpenat(DirFd::Cwd(), Path("small"), O_RDONLY | O_DIRECTORY));
  ctx_.interrupted_readings.Leave(
      small, ctx_.interrupted_readings.Begin(
                 small, DirectoryNames(std::move(small_fd), 0)));
  EXPECT_EQ(Rmdir(small, "below").error, 0);
  EXPECT_EQ(Rmdir(kRootInode, "small").error, 0);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());
}

// A name of an early part that cannot be probed does not end the reading. No
// proof, and none tried: it is of SQLite's rows after several requests.
TEST_F(ReadingInPartsTest, AFailedProbeLeavesTheRestRead) {
  Build();
  NameToHandleFailure() = EIO;
  EXPECT_THAT(List(d_, true), IsOk());
  EXPECT_EQ(NameToHandleFailure(), 0);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
}

// A name that was recorded with an early part and is removed or renamed through
// dcfs before the end does not come back with it. No proof, and none tried:
// what an open directory gives after a change is the kernel's to say.
TEST_F(ReadingInPartsTest, ARecordedNameThatGoesStaysGone) {
  Build();
  std::vector<std::string> known = ListOnce();
  KnowAbsent("renamed");
  EXPECT_EQ(Unlink(d_, known[0]).error, 0);
  EXPECT_EQ(Rename(d_, known[1], d_, "renamed").error, 0);
  EXPECT_EQ(reads_.count, 1);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, kReads);
  EXPECT_EQ(Cached(d_, known[0]).first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d_, known[1]).first, LookupResult::Kind::kNegative);
}

// A removal for which the NFS client keeps the file by a name of its own ends
// the reading, as that name may be where it has been: the next request reads
// from the start and finds it. No proof, and none tried: it takes the kernel's
// listing of the name.
TEST_F(ReadingInPartsTest, ARemovalThatLeavesTheClientsNameEndsIt) {
  Build();
  ASSERT_NO_FATAL_FAILURE(HideRemovedFiles());
  std::vector<std::string> known = ListOnce();
  // As the client's rename and its removal of the file.
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(absl::StrCat("d/", known[0])),
                            DirFd::Cwd(), Path("d/.nfs01"), 0),
              IsOk());
  ClientMade(1);
  ASSERT_EQ(Unlink(d_, known[0]).error, 0);
  EXPECT_TRUE(ctx_.interrupted_readings.empty());
  ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
  // The listing gave the removed file its row back, outside a request here:
  // end it as a request's end does.
  ASSERT_TRUE(fs_->SettleReinstated(request_));
  EXPECT_EQ(reads_.count, 1 + kReads);
  EXPECT_EQ(Cached(d_, ".nfs01").first, LookupResult::Kind::kFound);
  EXPECT_TRUE(hidden_->IsSuspect(d_));
}

// Nor does one that is removed behind dcfs, or whose reading was dropped: the
// directory is read again, and what that does not find is absent. No proof, and
// none tried: another program changes the backing filesystem in it.
TEST_F(ReadingInPartsTest, ARecordedNameThatGoesBehindDcfsIsFoundGone) {
  Build();
  std::vector<std::string> known = ListOnce();
  ASSERT_THAT(
      BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("d/", known[0])), 0),
      IsOk());
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, 1 + kReads);
  EXPECT_EQ(Cached(d_, known[0]).first, LookupResult::Kind::kNegative);
}

// A stop loses the place and keeps the rows: the listing after it is whole. No
// proof, and none tried: it is of what SQLite holds after a stop.
TEST_F(ReadingInPartsTest, ALostPlaceLeavesNamesThatAreTrue) {
  Build();
  ListOnce();
  ctx_.interrupted_readings.Drop(d_);
  EXPECT_THAT(ListWhole(),
              IsOkAndHolds(::testing::UnorderedElementsAreArray(Held())));
  EXPECT_EQ(reads_.count, 1 + kReads);
}

// A READDIRPLUS refreshes its first entry whatever comes (the kernel's
// getdents checks for a signal only once it has an entry:
// fs/readdir.c:filldir64 (Linux v6.18)), and has an interruption point before
// each later entry's refresh: interrupted there, it replies the entries
// before, a short listing.
TEST_F(DirCacheFSTest, ReaddirplusRefreshesItsFirstEntryAndStopsAtALaterOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StartTrace();
  EXPECT_THAT(List(d, true), IsOkAndHolds(::testing::ElementsAre(".", "..")));
  ASSERT_OK_AND_ASSIGN(CachedAttr d_attr, GetAttr(ctx_, d));
  EXPECT_TRUE(d_attr.valid);
  ASSERT_OK_AND_ASSIGN(CachedAttr f_attr, GetAttr(ctx_, f));
  EXPECT_FALSE(f_attr.valid);
  interrupts.at = 0;
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(::testing::ElementsAre(".", "..", "f")));
  ctx_.interrupts = &NoInterrupts();
}

// A READDIRPLUS that reads the attributes of a name whose row goes with that
// read, its object being gone from the backing: the listing says what the name
// leads to now. Nothing fails, and no other name is missed or given twice,
// whether the name comes amid a reply or first in it.
class ListingOfAGoneRowTest : public DirCacheFSTest {
 protected:
  // The size of a READDIRPLUS reply that holds one name and no more.
  static constexpr uint32_t kOneName =
      FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + 2);

  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    for (std::string_view name : {"d/a", "d/b", "d/c"}) WriteFile(Path(name));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(b_, Id("b", d_));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, b_), IsOk());
  }

  // Every name of d, by as many READDIRPLUS of `size` bytes as it takes.
  absl::StatusOr<std::vector<std::string>> ListWhole(uint32_t size) {
    std::vector<std::string> names;
    off_t next = 0;
    while (true) {
      ASSIGN_OR_RETURN(ListingPart part, ListPart(d_, true, next, size));
      if (part.names.empty()) return names;
      absl::c_move(part.names, std::back_inserter(names));
      next = part.next;
    }
  }

  InodeId d_ = 0;
  InodeId b_ = 0;
};

// Its handle leads to another object than the row's, whose generation is made
// another.
TEST_F(ListingOfAGoneRowTest, TheNewObjectOfTheNameIsListed) {
  for (uint32_t size : {kRoomyListingBuffer, kOneName}) {
    SCOPED_TRACE(size);
    ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d_));
    ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, b));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, b), IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET backing_gen = "
                                      "backing_gen + 1 WHERE id = ",
                                      b)),
                IsOk());
    EXPECT_THAT(ListWhole(size),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b", "c")));
    ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, b));
    EXPECT_EQ(after.backing_gen, before.backing_gen) << "a new row";
    EXPECT_THAT(Id("b", d_), IsOkAndHolds(b));
  }
}

// The parameter is the size of the reply.
class ListingOfAGoneNameTest
    : public ListingOfAGoneRowTest,
      public testing::WithParamInterface<bedrock::NamedInput<uint32_t>> {
 public:
  using ListingOfAGoneRowTest::kOneName;
  using ListingOfAGoneRowTest::kRoomyListingBuffer;
};

// No proof, and none tried: no harness of tools/parser_proof runs the code of
// a listing. The one of the dispatch has a stub in its place.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ListingOfAGoneNameTest, IsWithoutTheName) {
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/b"), 0), IsOk());
  EXPECT_THAT(ListWhole(GetParam().input),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "c")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, ListingOfAGoneNameTest,
    testing::Values(
        bedrock::NamedInput<uint32_t>{
            "AmidAReply", ListingOfAGoneNameTest::kRoomyListingBuffer},
        bedrock::NamedInput<uint32_t>{"FirstInAReply",
                                      ListingOfAGoneNameTest::kOneName}),
    bedrock::CaseName());

// No name leads to a directory's own entry, so there the error stays.
TEST_F(ListingOfAGoneRowTest, ADirectoryThatIsGoneIsNoListing) {
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  ASSERT_THAT(syscalls::rename(Path("d"), Path("elsewhere")), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET backing_gen = "
                                    "backing_gen + 1 WHERE id = ",
                                    d_)),
              IsOk());
  EXPECT_EQ(ErrnoOf(ListWhole(kRoomyListingBuffer).status()), ESTALE);
}

// The handle answers ESTALE, as that of a gone object, and the disk fails the
// read of the name that would say so: the row stays, and the name is listed
// from it.
TEST_F(ListingOfAGoneRowTest, ANameThatCannotBeAskedAboutIsListed) {
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(d_));
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(entries,
              ElementsAre(Key("."), Key(".."), Key("a"), Key("b"), Key("c")));
  EXPECT_EQ(entries["b"].nodeid, 0u);
  ASSERT_OK_AND_ASSIGN(struct stat stat,
                       BackingFstatat(DirFd::Cwd(), Path("d/b"), 0));
  EXPECT_EQ(entries["b"].attr.ino, stat.st_ino);
}

// A readdirplus of an uncached directory interrupted at its first interruption
// point, before its second name, traced (as AnInterruptedListingIsTraced,
// without its expectations: a fault test runs it with a caller that ignores
// what the interruption point says,
// //dcfs:trace_fault_interruption_point_ignored_test).
TEST_F(DirCacheFSTest, TraceScenarioInterruptedListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  List(d, /*plus=*/true).status().IgnoreError();
  ctx_.interrupts = &NoInterrupts();
}

// End to end: the kernel's FUSE_INTERRUPT for the request being served,
// read from the device by SessionLoop at an interruption point (as the
// daemon's loop does), stops a population.
TEST_F(DirCacheFSTest, ForgedFuseInterruptStopsAPopulation) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  constexpr int kNames = 200;
  for (int i = 0; i < kNames; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  SessionLoop &loop = LoopFor(se_);
  ctx_.interrupts = &loop;
  // (Not traced: the trace spec's initial states range over every subset of
  // the names, 2^200 here.)
  // The readdirplus about to be sent is next_unique_; its caller is
  // interrupted during the first probe.
  const uint64_t readdir = NextUnique();
  NameToHandleHook() = [&] { QueueInterrupt(readdir); };
  EXPECT_THAT(List(d, true), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(true));
  EXPECT_THAT(ListUnknownRows(ctx_, d, 0, kNames),
              IsOkAndHolds(SizeIs(kNames - 1)));
  EXPECT_TRUE(KernelReadsEmpty());
  // Not interrupted: served.
  EXPECT_THAT(List(d, true), IsOk());
  ctx_.interrupts = &NoInterrupts();
}

}  // namespace
}  // namespace dcfs
