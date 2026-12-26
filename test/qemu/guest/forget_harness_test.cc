// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Row F3116 in a guest: dcfs may forget any cache row at any moment, and
// programs still get right answers. The harness (forget_harness.h) runs a
// scenario through the daemon and natively, forgets rows between its steps, and
// compares every later answer. In this order: the run that forgets nothing
// equals native and the source; two planted forget functions that give wrong
// answers are caught; the kernel's caches hide what does not reach dcfs, and
// the harness drops them; then every row of the product's list at every point.
#include "test/qemu/guest/forget_harness.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/forget_list.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;
using ::testing::Not;

// The first step that syncs: from it on, nothing is dirty of what nothing
// holds once a clean moment has come.
constexpr int kFirstSyncStep = 7;
// The rows of a function that the guard tries, in order, to find one whose
// run changes something.
constexpr size_t kTriesPerState = 6;
// The first point at which the scenario has left rows dirty.
constexpr int kFirstDirtyStep = 3;
// The directory and the symlink: what the stamped entry guards.
constexpr size_t kStampedKinds = 2;

// Planted: a dentry deleted with its directory still complete, which reads as
// the name being absent.
absl::Status DeleteDentryKeepComplete(Context &ctx, const RowKey &key) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st,
                   ctx.db.Prepared("DELETE FROM dentries WHERE parent = ?1 "
                                   "AND name = ?2"));
  RETURN_IF_ERROR(st->Bind(1, key.inode));
  std::vector<uint8_t> name(key.name.begin(), key.name.end());
  RETURN_IF_ERROR(st->Bind(2, std::span<const uint8_t>(name)));
  return st->ExecuteOnce();
}

// The name whose forgetting DeleteDentryLeavingOne gets wrong.
constexpr std::string_view kLeftWrong = "l";

// Planted: every dentry is deleted with its directory marked incomplete, which
// is right, but one, whose directory it leaves complete. Forgotten with the
// others, that one is mended by them; alone, it reads as absent.
absl::Status DeleteDentryLeavingOne(Context &ctx, const RowKey &key) {
  RETURN_IF_ERROR(DeleteDentryKeepComplete(ctx, key));
  if (key.name == kLeftWrong) return absl::OkStatus();
  return ForgetListing(ctx, key);
}

// Planted: an attribute dropped with attrs_valid left set.
absl::Status DropSizeKeepValid(Context &ctx, const RowKey &key) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * st,
      ctx.db.Prepared("UPDATE inodes SET size = NULL WHERE id = ?1"));
  RETURN_IF_ERROR(st->Bind(1, key.inode));
  return st->ExecuteOnce();
}

// Whether a mismatch of `label` is reported at a step before `last_step`.
bool HasLabelBefore(const RunReport &report, const std::string &label,
                    int last_step) {
  return absl::c_any_of(report.mismatches, [&](const Mismatch &m) {
    return m.label == label && m.step < last_step;
  });
}

class ForgetHarnessTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        testing::UnitTest::GetInstance()->current_test_info()->name();
    absl::c_replace(name, '/', '_');
    work_ = absl::StrCat(TestTmp(), "/forget_", name);
    ASSERT_THAT(MakeDirectory(work_), IsOk());
    product_ = MakeForgetList();
  }

  ForgetHarness Harness(bool drop_caches,
                        std::span<const Forgettable> entries) {
    return Harness(drop_caches, entries, product_.kept);
  }

  ForgetHarness Harness(bool drop_caches, std::span<const Forgettable> entries,
                        std::span<const Kept> kept) {
    std::string dir = absl::StrCat(work_, "/", ++harnesses_);
    EXPECT_THAT(MakeDirectory(dir), IsOk());
    return ForgetHarness(dir, HarnessOptions{.drop_caches = drop_caches,
                                             .forgettable = entries,
                                             .kept = kept});
  }

  // A list of one entry: the planted function for `table`.
  static std::vector<Forgettable> Planted(std::string_view table,
                                          ForgetFn forget) {
    std::vector<Forgettable> one;
    one.push_back(Forgettable{
        .table = table, .columns = {"x"}, .forget = std::move(forget)});
    return one;
  }

  // The run of a planted function forgetting all its rows at `point`.
  absl::StatusOr<RunReport> RunPlanted(bool drop_caches,
                                       std::vector<Forgettable> planted,
                                       int point) {
    ForgetHarness harness = Harness(drop_caches, planted);
    RETURN_IF_ERROR(harness.RecordNative());
    ASSIGN_OR_RETURN(Plan plan, harness.PlanAt(point));
    if (plan.rows.empty()) {
      return InternalErrorBuilder() << "no row to forget at point " << point;
    }
    return harness.RunAt(point, plan, Selection{.kind = Selection::Kind::kAll});
  }

  std::string work_;
  ForgetList product_;
  int harnesses_ = 0;
};

// With nothing forgotten, the daemon answers as native does, and its whole
// statx is the source's (but for the fields that are named in the harness).
TEST_F(ForgetHarnessTest, ARunThatForgetsNothingEqualsNativeAndTheSource) {
  ForgetHarness harness = Harness(true, product_.forgettable);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  Plan none;
  ASSERT_OK_AND_ASSIGN(RunReport report, harness.RunAt(0, none, Selection{}));
  EXPECT_THAT(report.mismatches, IsEmpty())
      << ForgetHarness::Describe(0, report);
}

constexpr int kPlantedPoint = 10;
// A point at which inodes have xattrs rows.
constexpr int kCascadePoint = 20;

// A dentry deleted under a complete directory reads as absent: the harness
// sees it, at the name's stat, when the kernel is made to ask.
TEST_F(ForgetHarnessTest, ADentryDeletedUnderACompleteDirectoryIsCaught) {
  ASSERT_OK_AND_ASSIGN(
      RunReport report,
      RunPlanted(true, Planted("dentries", DeleteDentryKeepComplete),
                 kPlantedPoint));
  EXPECT_TRUE(HasLabelBefore(report, "stat:d/l", kScenarioSteps + 1))
      << ForgetHarness::Describe(kPlantedPoint, report);
}

// Two rows' harms that cancel: the run that forgets all the rows of the
// function at once, as the default sweep's does, gives right answers, and the
// run of the one row alone, as the night's row-by-row sweep's, does not. That
// is what the row-by-row sweep is for.
TEST_F(ForgetHarnessTest, ABreakThatTheOtherRowsMendIsCaughtByTheRowAlone) {
  std::vector<Forgettable> planted =
      Planted("dentries", DeleteDentryLeavingOne);
  ForgetHarness harness = Harness(true, planted);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(kPlantedPoint));
  std::vector<size_t> all;
  std::vector<size_t> wrong;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    all.push_back(i);
    if (plan.rows[i].key.name == kLeftWrong) wrong.push_back(i);
  }
  ASSERT_EQ(wrong.size(), 1u);
  ASSERT_OK_AND_ASSIGN(
      RunReport together,
      harness.RunAt(kPlantedPoint, plan,
                    Selection{.kind = Selection::Kind::kRows, .rows = all}));
  EXPECT_THAT(together.mismatches, IsEmpty())
      << ForgetHarness::Describe(kPlantedPoint, together);
  ASSERT_OK_AND_ASSIGN(RunReport alone,
                       harness.RunAt(kPlantedPoint, plan,
                                     Selection{.kind = Selection::Kind::kRow,
                                               .row = wrong.front()}));
  EXPECT_TRUE(HasLabelBefore(alone, "stat:d/l", kScenarioSteps + 1))
      << ForgetHarness::Describe(kPlantedPoint, alone);
}

// The kernel's caches hide it: with them kept, the same forget is not seen at
// the name a program stats, which is a stat the kernel answers itself. That
// is why the harness drops them.
TEST_F(ForgetHarnessTest, TheKernelsCachesHideWhatDoesNotReachDcfs) {
  ASSERT_OK_AND_ASSIGN(
      RunReport report,
      RunPlanted(false, Planted("dentries", DeleteDentryKeepComplete),
                 kPlantedPoint));
  // Only the steps before 24 are asked about: step 24 unlinks d/l, which the
  // kernel cannot do without asking dcfs, so the break shows there however
  // the caches stand.
  EXPECT_FALSE(HasLabelBefore(report, "stat:d/l", kScenarioSteps))
      << ForgetHarness::Describe(kPlantedPoint, report);
}

// An attribute dropped with attrs_valid left set.
TEST_F(ForgetHarnessTest, AnAttributeDroppedWithAttrsValidSetIsCaught) {
  ASSERT_OK_AND_ASSIGN(
      RunReport report,
      RunPlanted(true, Planted("inodes", DropSizeKeepValid), kPlantedPoint));
  EXPECT_THAT(report.mismatches, Not(IsEmpty()))
      << ForgetHarness::Describe(kPlantedPoint, report);
}

// The function that deletes an inode row is held back by a Kept entry of a
// table whose rows hang from it, and when that entry has a `held` function the
// harness asks it, with the key of the hanging row: an entry whose function
// says no holds nothing, one that says yes holds the row.
Forgettable NoOpInodeRowFunction() {
  return Forgettable{
      .table = "inodes",
      .columns = {"id"},
      .forget = [](Context &, const RowKey &) { return absl::OkStatus(); }};
}

Kept HeldXattrsAnswering(bool says) {
  return Kept{
      .table = "xattrs",
      .columns = {"x"},
      .predicate = "1",
      .held = [says](Context &, const Bookkeeping &,
                     const RowKey &) -> absl::StatusOr<bool> { return says; },
      .reason = "planted: answers as the test says",
      .harm = "none"};
}

TEST_F(ForgetHarnessTest, ACascadeEntryWithAHeldFunctionIsAskedItsRows) {
  std::vector<Forgettable> inode_row;
  inode_row.push_back(NoOpInodeRowFunction());
  absl::btree_map<bool, size_t> held_rows;
  for (bool says : {false, true}) {
    std::vector<Kept> kept;
    kept.push_back(HeldXattrsAnswering(says));
    ForgetHarness harness = Harness(true, inode_row, kept);
    ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(kCascadePoint));
    held_rows[says] = static_cast<size_t>(absl::c_count_if(
        plan.rows, [](const PlannedRow &row) { return row.kept.has_value(); }));
  }
  EXPECT_EQ(held_rows[false], 0u);
  EXPECT_GT(held_rows[true], 0u);
}

// The control, before any forgetting: a run that warms up at the point and
// forgets nothing, at each point, equals native, which warms up there too.
class ControlAtEveryPoint
    : public ForgetHarnessTest,
      public testing::WithParamInterface<std::tuple<int, bool>> {};

// From the first sync step on, nothing is dirty of what nothing holds: the
// rows go at the clean moment (a periodic point made due, then a change that
// proves its commit), whatever the scenario does after. Before it they wait.
void ExpectDirtyRowsOfTheUnheld(const RunReport &report, int point,
                                bool clean) {
  if (clean && point >= kFirstSyncStep) {
    EXPECT_EQ(report.unclean, "") << "at point " << point;
  } else if (!clean && point >= kFirstDirtyStep && point < kFirstSyncStep) {
    EXPECT_NE(report.unclean, "") << "at point " << point;
  }
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ControlAtEveryPoint, AWarmedUpRunThatForgetsNothingEqualsNative) {
  auto [point, clean] = GetParam();
  ForgetHarness harness = Harness(true, product_.forgettable);
  Plan none;
  ASSERT_OK_AND_ASSIGN(RunReport report,
                       harness.RunAt(point, none, Selection{.clean = clean}));
  EXPECT_THAT(report.mismatches, IsEmpty())
      << ForgetHarness::Describe(point, report);
  ExpectDirtyRowsOfTheUnheld(report, point, clean);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Points, ControlAtEveryPoint,
                         testing::Combine(testing::Range(0, kScenarioSteps + 1),
                                          testing::Bool()));

// ForgetInodeRow alone, case A: the entry for the promised handles is off
// (and, in the second variant, the one for the stamped directories and
// symlinks too), so that every row that the kernel does not hold and no other
// entry keeps is forgotten: the answers are native's, or each difference is a
// finding with its point and step.
class InodeRowAtEveryPoint
    : public ForgetHarnessTest,
      public testing::WithParamInterface<std::tuple<int, bool>> {};

// The Kept entries of the product less the promised handles' and, when
// `stamped_off`, the stamped directories' and symlinks'.
std::vector<Kept> KeptForCaseA(ForgetList &own, bool stamped_off) {
  std::vector<Kept> kept;
  for (Kept &entry : own.kept) {
    bool promised = entry.table == "inodes" && entry.predicate == "1" &&
                    entry.held == nullptr;
    bool stamped = entry.table == "inodes" &&
                   absl::StrContains(entry.reason, "stamps the access time");
    if (promised || (stamped_off && stamped)) continue;
    kept.push_back(std::move(entry));
  }
  return kept;
}

// The function that forgets a whole inode row.
std::vector<Forgettable> InodeRowFunction(ForgetList &own) {
  std::vector<Forgettable> inode_row;
  for (Forgettable &entry : own.forgettable) {
    if (entry.table == "inodes" && absl::c_linear_search(entry.columns, "id")) {
      inode_row.push_back(std::move(entry));
    }
  }
  return inode_row;
}

// The kind of object a row of an inode has, by its mode.
std::string_view KindOf(int64_t mode) {
  auto bits = static_cast<mode_t>(mode);
  if (S_ISREG(bits)) return "file";
  if (S_ISDIR(bits)) return "directory";
  if (S_ISLNK(bits)) return "symlink";
  return "other";
}

struct CaseACounts {
  size_t ran = 0;
  size_t skipped = 0;
  size_t differ = 0;
  absl::btree_map<std::string_view, int> runs_by_type;
};

// One run of each row that no Kept entry holds, counted by the type of the
// object.
absl::StatusOr<CaseACounts> RunCaseA(ForgetHarness &harness, int point,
                                     const Plan &plan, bool stamped_off) {
  CaseACounts counts;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    const PlannedRow &row = plan.rows[i];
    if (row.kept.has_value()) {
      ++counts.skipped;
      LOG(INFO) << "CASEA kept at point " << point << ": inode "
                << row.key.inode << " mode " << row.mode << " by kept#"
                << row.kept.value();
      continue;
    }
    ASSIGN_OR_RETURN(
        RunReport report,
        harness.RunAt(
            point, plan,
            Selection{.kind = Selection::Kind::kRow, .row = i, .clean = true}));
    ++counts.ran;
    ++counts.runs_by_type[KindOf(row.mode)];
    if (report.mismatches.empty() && report.forget_errors.empty()) continue;
    ++counts.differ;
    LOG(ERROR) << "FINDING case A (stamped entry "
               << (stamped_off ? "off" : "on") << ") "
               << ForgetHarness::Describe(point, report);
  }
  return counts;
}

// With the entry of the stamped directories and symlinks on, every run agrees
// with native. With it off, the directory's and the symlink's row lose the
// stamp of their access time and differ: that is what the entry guards, shown
// by the harness itself. The sweep must have something to forget: once the
// first sync has cleaned what nothing holds, a file's row runs, and, with the
// stamped entry off, a directory's and a symlink's too. A change of the
// scenario or a new Kept entry cannot empty it unseen.
void ExpectCaseACounts(CaseACounts &counts, int point, bool stamped_off) {
  if (!stamped_off) {
    EXPECT_EQ(counts.differ, 0u) << "logged as FINDING";
  } else if (point >= kFirstDirtyStep) {
    EXPECT_EQ(counts.differ, kStampedKinds)
        << "the directory and the symlink at point " << point;
  }
  if (point < kFirstSyncStep) return;
  EXPECT_GE(counts.runs_by_type["file"], 1) << "a file at point " << point;
  if (!stamped_off) return;
  EXPECT_GE(counts.runs_by_type["directory"], 1)
      << "a directory at point " << point;
  EXPECT_GE(counts.runs_by_type["symlink"], 1)
      << "a symlink at point " << point;
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(InodeRowAtEveryPoint, AnUnheldRowForgottenGivesNativeAnswers) {
  auto [point, stamped_off] = GetParam();
  ForgetList own = MakeForgetList();
  std::vector<Forgettable> inode_row = InodeRowFunction(own);
  ASSERT_EQ(inode_row.size(), 1u);
  std::vector<Kept> kept = KeptForCaseA(own, stamped_off);
  ForgetHarness harness = Harness(true, inode_row, kept);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(point, /*clean=*/true));
  ASSERT_OK_AND_ASSIGN(CaseACounts counts,
                       RunCaseA(harness, point, plan, stamped_off));
  LOG(INFO) << "CASEA point " << point << " stamped_off " << stamped_off
            << ": rows " << plan.rows.size() << ", runs " << counts.ran
            << ", kept " << counts.skipped << ", differ " << counts.differ;
  ExpectCaseACounts(counts, point, stamped_off);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Points, InodeRowAtEveryPoint,
                         testing::Combine(testing::Range(0, kScenarioSteps + 1),
                                          testing::Bool()));

// The guard against an empty sweep, over all the points and both states: each
// entry has a row that some state lets it run on, and a run of it that changes
// the database, unless it is named here with its reason. (A run that forgets
// what is already unknown or empty changes nothing and does not count.)
struct NoRunExpected {
  std::string_view function;
  std::string_view reason;
};
const NoRunExpected kNoRunExpected[] = {
    {.function = "inodes(id,backing_ino,backing_gen,fuse_gen,handle_type,"
                 "handle,attrs_valid,mode,nlink,uid,gid,rdev,size,blocks,"
                 "blksize,atime_s,atime_ns,mtime_s,mtime_ns,ctime_s,ctime_ns,"
                 "btime_s,btime_ns,xattrs_complete,removing_only_link)",
     .reason = "the entry for the promised handles keeps every row whole "
               "(russ, 2026-12-25: a firm requirement); case A runs it with "
               "that entry off, and forget_cases_test shows what the entries "
               "for held inodes and for handles guard"},
    {.function = "cache_state(clean_shutdown)",
     .reason = "BY CONSTRUCTION: StartRun sets it 0 and only FinishRun sets "
               "1, so in a running daemon the forget changes nothing; its "
               "harm is at the next start: wipe_test forgets it at every "
               "point between a stop in order and the start"},
    {.function = "cache_state(closed_mountpoints)",
     .reason = "it is written at the first start whose dcfs.mountpoints names "
               "a mountpoint not yet closed, and the scenario passes none: "
               "forget_cases_test does, and restarts"},
    {.function = "cache_state(last_placeholder_id)",
     .reason = "NULL until a subvolume placeholder is made, which needs a "
               "btrfs snapshot with a nested subvolume: forget_cases_test "
               "has one"},
    {.function = "held_inodes(copied,mode,nlink,uid,gid,rdev,size,blocks,"
                 "blksize,atime_s,atime_ns,mtime_s,mtime_ns,ctime_s,ctime_ns,"
                 "btime_s,btime_ns)",
     .reason = "copied stays 0 because the scenario holds only files it has "
               "just written, whose hold has no copy: forget_cases_test opens "
               "one that dcfs knows and never wrote"},
};

std::string FunctionOf(const Forgettable &entry) {
  return absl::StrCat(entry.table, "(", absl::StrJoin(entry.columns, ","), ")");
}

bool IsNamedNoRun(const std::string &function) {
  return absl::c_any_of(kNoRunExpected, [&](const NoRunExpected &named) {
    return named.function == function;
  });
}

// What walking the points in one state found for one entry.
struct StateWalk {
  bool any_row = false;
  size_t tries = 0;
  bool changed = false;
};

// Walks the points in order, planning one only when the candidates need it: a
// run of each of the first kTriesPerState rows that no Kept entry holds, in
// order, until one changes the database. An entry whose runs change nothing, or
// that has no row, is the only one to see every point.
absl::StatusOr<StateWalk> WalkState(ForgetHarness &harness, size_t entry,
                                    bool clean) {
  StateWalk walk;
  for (int point = 0; point <= kScenarioSteps; ++point) {
    ASSIGN_OR_RETURN(Plan plan, harness.PlanAt(point, clean));
    for (size_t i = 0; i < plan.rows.size(); ++i) {
      if (plan.rows[i].entry != entry || plan.rows[i].kept.has_value()) {
        continue;
      }
      walk.any_row = true;
      if (walk.tries >= kTriesPerState) return walk;
      ++walk.tries;
      ASSIGN_OR_RETURN(RunReport report,
                       harness.RunAt(point, plan,
                                     Selection{.kind = Selection::Kind::kRow,
                                               .row = i,
                                               .clean = clean}));
      if (!report.changed) continue;
      walk.changed = true;
      return walk;
    }
  }
  return walk;
}

// The entries of the product's list, as many cases as it has: the list is read
// when the cases are made, so a new entry gets its case without an edit.
size_t ProductEntryCount() { return MakeForgetList().forgettable.size(); }

// One case for each forget entry of the product's list, so that the shards
// share them: in each state that has a row to run on, a run of it that changes
// the database, unless it is named in kNoRunExpected with its reason (a run
// that forgets what is already unknown or empty changes nothing and does not
// count); an entry with no row in either state is a problem unless it is
// named, and a named one that changes something is a problem too.
class EntryChangesSomething : public ForgetHarnessTest,
                              public testing::WithParamInterface<size_t> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(EntryChangesSomething, InEveryStateItCanRun) {
  const Forgettable &entry = product_.forgettable.at(GetParam());
  std::string function = FunctionOf(entry);
  bool named = IsNamedNoRun(function);
  ForgetHarness harness = Harness(true, product_.forgettable);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  std::vector<std::string> problems;
  bool any_row = false;
  for (bool clean : {false, true}) {
    ASSERT_OK_AND_ASSIGN(StateWalk walk, WalkState(harness, GetParam(), clean));
    std::string state = clean ? "clean" : "dirty";
    LOG(INFO) << "ENTRY " << function << " " << state << ": "
              << (walk.any_row ? "rows" : "no row") << ", changed something "
              << "on try " << (walk.changed ? walk.tries : 0);
    any_row = any_row || walk.any_row;
    if (!walk.any_row) continue;
    if (walk.changed && named) {
      problems.push_back(absl::StrCat(function, " ", state,
                                      " changes something but is named in "
                                      "kNoRunExpected: take it off the list"));
    }
    if (!walk.changed && !named) {
      problems.push_back(
          absl::StrCat(function, " ", state, " never changes anything"));
    }
  }
  if (!any_row && !named) {
    problems.push_back(absl::StrCat(function, " has no run at all"));
  }
  EXPECT_THAT(problems, IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Entries, EntryChangesSomething,
                         testing::Range<size_t>(0, ProductEntryCount()));

// What a sweep of one point counts: the runs, the rows they cover, the rows
// the Kept entries held back, and, by entry and state, the runs and the ones
// that changed something.
struct Counts {
  size_t ran = 0;
  size_t failed = 0;
  size_t covered = 0;
  size_t enumerated = 0;
  size_t skipped = 0;
  absl::btree_map<std::pair<size_t, bool>, int> by_entry;
  absl::btree_map<std::pair<size_t, bool>, int> effective_by_entry;
  absl::btree_map<std::pair<size_t, bool>, int> skipped_by_kept;
};

// One run of `selection`; `entry` is the function of a run of one function.
absl::Status RunCounted(ForgetHarness &harness, int point, const Plan &plan,
                        const Selection &selection, std::optional<size_t> entry,
                        Counts &counts) {
  ASSIGN_OR_RETURN(RunReport report, harness.RunAt(point, plan, selection));
  ++counts.ran;
  if (entry.has_value() && report.changed) {
    ++counts.effective_by_entry[{*entry, selection.clean}];
  }
  if (report.mismatches.empty() && report.forget_errors.empty()) {
    return absl::OkStatus();
  }
  ++counts.failed;
  LOG(ERROR) << "FINDING " << ForgetHarness::Describe(point, report);
  return absl::OkStatus();
}

using RowId = std::tuple<size_t, std::string, int64_t, std::string>;

RowId IdOf(const PlannedRow &row) {
  return {row.entry, row.table, row.key.inode, row.key.name};
}

using RowsByEntry = absl::btree_map<size_t, std::vector<size_t>>;

// The dirty state, as the steps left it: the rows no Kept entry holds, by
// function; the rows held back are counted by the entry that holds them.
RowsByEntry GroupDirty(const Plan &plan, Counts &counts,
                       absl::btree_set<RowId> &ran_dirty) {
  RowsByEntry by_entry;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    ++counts.enumerated;
    const PlannedRow &row = plan.rows[i];
    if (row.kept.has_value()) {
      ++counts.skipped;
      ++counts.skipped_by_kept[{row.kept.value(), false}];
      continue;
    }
    by_entry[row.entry].push_back(i);
    ran_dirty.insert(IdOf(row));
  }
  return by_entry;
}

// The clean state, for what a dirty row kept in the dirty one: the rows the
// clean plan runs and the dirty one did not.
RowsByEntry GroupClean(const Plan &plan, Counts &counts,
                       const absl::btree_set<RowId> &ran_dirty) {
  RowsByEntry by_entry;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    const PlannedRow &row = plan.rows[i];
    if (row.kept.has_value()) {
      ++counts.skipped_by_kept[{row.kept.value(), true}];
      continue;
    }
    if (ran_dirty.contains(IdOf(row))) continue;
    ++counts.enumerated;
    by_entry[row.entry].push_back(i);
  }
  return by_entry;
}

// One run for each forget function: all the rows that no Kept entry holds for
// it, forgotten at once. Only a run that differs is taken apart, a row at a
// time, to name the culprit. The price: two rows' harms may cancel in a run
// that forgets both and the sweep stays green; the row-by-row sweep (every row
// alone, every table, all), which runs at night, is the thorough one.
absl::Status SweepByEntry(ForgetHarness &harness, int point, const Plan &plan,
                          bool clean, const RowsByEntry &by, Counts &counts) {
  for (const auto &[entry, rows] : by) {
    counts.covered += rows.size();
    ++counts.by_entry[{entry, clean}];
    size_t before = counts.failed;
    RETURN_IF_ERROR(RunCounted(
        harness, point, plan,
        Selection{.kind = Selection::Kind::kRows, .rows = rows, .clean = clean},
        entry, counts));
    if (counts.failed == before || rows.size() == 1) continue;
    for (size_t row : rows) {
      RETURN_IF_ERROR(RunCounted(
          harness, point, plan,
          Selection{.kind = Selection::Kind::kRow, .row = row, .clean = clean},
          std::nullopt, counts));
    }
  }
  return absl::OkStatus();
}

int FindOr(const absl::btree_map<std::pair<size_t, bool>, int> &map,
           const std::pair<size_t, bool> &key) {
  auto at = map.find(key);
  return at == map.end() ? 0 : at->second;
}

void LogCounts(int point, const Plan &plan, const Counts &counts) {
  std::string text;
  for (const auto &[key, count] : counts.skipped_by_kept) {
    absl::StrAppend(&text, " kept#", key.first,
                    key.second ? "(clean)=" : "(dirty)=", count);
  }
  for (const auto &[key, count] : counts.by_entry) {
    absl::StrAppend(&text, " | entry#", key.first,
                    key.second ? "(clean)" : "(dirty)", " runs=", count,
                    " changed=", FindOr(counts.effective_by_entry, key));
  }
  LOG(INFO) << "FORGET point " << point << ": rows " << plan.rows.size()
            << ", runs " << counts.ran << ", skipped " << counts.skipped
            << " by" << text;
}

// The product's list, at each point (a case for each, so that the shards share
// them): one run for each forget function, forgetting all its rows that no
// Kept entry holds back; the rows covered are the rows enumerated.
class EveryRowAtEveryPoint : public ForgetHarnessTest,
                             public testing::WithParamInterface<int> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(EveryRowAtEveryPoint, ForgottenRowsGiveNativeAnswers) {
  int point = GetParam();
  ForgetHarness harness = Harness(true, product_.forgettable);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  ASSERT_OK_AND_ASSIGN(Plan dirty, harness.PlanAt(point, /*clean=*/false));
  ASSERT_OK_AND_ASSIGN(Plan clean, harness.PlanAt(point, /*clean=*/true));
  Counts counts;
  absl::btree_set<RowId> ran_dirty;
  RowsByEntry dirty_rows = GroupDirty(dirty, counts, ran_dirty);
  ASSERT_THAT(SweepByEntry(harness, point, dirty, false, dirty_rows, counts),
              IsOk());
  RowsByEntry clean_rows = GroupClean(clean, counts, ran_dirty);
  ASSERT_THAT(SweepByEntry(harness, point, clean, true, clean_rows, counts),
              IsOk());
  LogCounts(point, dirty, counts);
  EXPECT_EQ(counts.covered + counts.skipped, counts.enumerated);
  EXPECT_EQ(counts.failed, 0u) << "runs with a difference, logged as FINDING";
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Points, EveryRowAtEveryPoint,
                         testing::Range(0, kScenarioSteps + 1));

// The thorough sweep, which runs at night (the second target of this test,
// forget_harness_row_by_row_test): every row alone, then each table's rows,
// then all, in both states. It exists because the default sweep forgets all
// the rows of a function at once, and two rows' harms may cancel when they go
// together: only a run of each row alone cannot be fooled that way.
class RowByRowAtEveryPoint
    : public ForgetHarnessTest,
      public testing::WithParamInterface<std::tuple<int, bool>> {};

// Each row of `plan` alone, then each table's rows, then all.
absl::Status RunAllAlone(ForgetHarness &harness, int point, const Plan &plan,
                         bool clean, Counts &counts) {
  absl::btree_set<std::string> tables;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    if (plan.rows[i].kept.has_value()) continue;
    tables.insert(plan.rows[i].table);
    RETURN_IF_ERROR(RunCounted(
        harness, point, plan,
        Selection{.kind = Selection::Kind::kRow, .row = i, .clean = clean},
        std::nullopt, counts));
  }
  for (const std::string &table : tables) {
    RETURN_IF_ERROR(RunCounted(
        harness, point, plan,
        Selection{
            .kind = Selection::Kind::kTable, .table = table, .clean = clean},
        std::nullopt, counts));
  }
  if (tables.empty()) return absl::OkStatus();
  return RunCounted(harness, point, plan,
                    Selection{.kind = Selection::Kind::kAll, .clean = clean},
                    std::nullopt, counts);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RowByRowAtEveryPoint, EachRowAloneThenEachTableThenAll) {
  auto [point, clean] = GetParam();
  ForgetHarness harness = Harness(true, product_.forgettable);
  ASSERT_THAT(harness.RecordNative(), IsOk());
  Counts counts;
  ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(point, clean));
  ASSERT_THAT(RunAllAlone(harness, point, plan, clean, counts), IsOk());
  LOG(INFO) << "FORGET row by row, point " << point << (clean ? ", clean" : "")
            << ": runs " << counts.ran;
  EXPECT_EQ(counts.failed, 0u) << "runs with a difference, logged as FINDING";
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Points, RowByRowAtEveryPoint,
                         testing::Combine(testing::Range(0, kScenarioSteps + 1),
                                          testing::Bool()));

}  // namespace
}  // namespace dcfs
