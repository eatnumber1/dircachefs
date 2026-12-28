// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/durability_oracle.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/crash_epochs.h"
#include "test/qemu/judge_summary.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the commits and offsets
// of made records, which the tests repeat.

constexpr std::string_view kWal = "/cache/dcfs.db-wal";
// Three commits: the first two of one frame of a 4096-byte page and its
// 24-byte header, the last of two.
constexpr std::array<int64_t, 3> kEnds = {4152, 8272, 16512};

auto IsSync(int64_t commit, bool exact) {
  return AllOf(Field(&WalSync::commit, commit), Field(&WalSync::exact, exact));
}

TEST(WalSyncsTest, AnFsyncIsOfTheLastWholeCommitBeforeIt) {
  EXPECT_THAT(
      WalSyncsIn(
          "71 pwrite64(9</cache/dcfs.db-wal>, \"7\\177\", 32, 0) = 32\n"
          "71 fdatasync(9</cache/dcfs.db-wal>) = 0\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"a, b) = 1\"..., 24, 32) = 24\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4096, 56) = 4096\n"
          "71 fdatasync(9</cache/dcfs.db-wal>)      = 0\n"
          "71 fsync(8</cache/dcfs.db>) = 0\n"
          "71 pwrite64(8</cache/dcfs.db>, \"\"..., 4096, 0) = 4096\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4120, 4152) = 4120\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4120, 8272) = 4120\n"
          "71 fsync(9</cache/dcfs.db-wal>) = -1 EIO (Input/output error)\n"
          "72 fsync(9</cache/dcfs.db-wal>) = 0\n",
          kWal, kEnds),
      IsOkAndHolds(ElementsAre(IsSync(1, true), IsSync(2, false))));
}

TEST(WalSyncsTest, ARestartForgetsWhatCameBefore) {
  EXPECT_THAT(
      WalSyncsIn(
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4120, 90000) = 4120\n"
          "71 fsync(9</cache/dcfs.db-wal>) = 0\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 32, 0) = 32\n"
          "71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4120, 32) = 4120\n"
          "71 fsync(9</cache/dcfs.db-wal>) = 0\n",
          kWal, kEnds),
      IsOkAndHolds(ElementsAre(IsSync(1, true))));
}

TEST(WalSyncsTest, ACallInTwoHalvesIsRefused) {
  EXPECT_THAT(WalSyncsIn("71 pwrite64(9</cache/dcfs.db-wal>, \"\"..., 4120, 32 "
                         "<unfinished ...>\n",
                         kWal, kEnds),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("two halves")));
}

// The start, with two commits; a synced operation; a normal one; and an FSYNC,
// whose durable point is of the commit before it.
std::vector<OperationRecord> Operations() {
  return {{.name = "start", .commits = 2, .synced_transactions = 7},
          {.name = "create", .commits = 5, .synced_transactions = 8},
          {.name = "unlink", .commits = 7, .synced_transactions = 8},
          {.name = "fsync",
           .commits = 7,
           .synced_transactions = 8,
           .durable_points = 1}};
}

WalSync Sync(int64_t commit) { return {.commit = commit, .exact = true}; }

TEST(MatchSyncsTest, EachFsyncIsAnOperations) {
  std::vector<WalSync> syncs = {Sync(1), Sync(2), Sync(4), Sync(7)};
  SyncedOperations matched = MatchSyncs(Operations(), syncs);
  EXPECT_THAT(matched.commits, ElementsAre(0, 4, 0, 7));
  EXPECT_THAT(matched.mismatches, IsEmpty());
}

TEST(MatchSyncsTest, AMissingFsyncIsAMismatch) {
  std::vector<WalSync> syncs = {Sync(4)};
  EXPECT_THAT(MatchSyncs(Operations(), syncs).mismatches,
              ElementsAre(HasSubstr("fsync, commits 7 to 7: 1 synced "
                                    "transactions and durable points and 0 "
                                    "fsyncs")));
}

TEST(MatchSyncsTest, AnFsyncOfNoOperationIsAMismatch) {
  std::vector<WalSync> syncs = {Sync(4), Sync(7), Sync(7)};
  EXPECT_THAT(MatchSyncs(Operations(), syncs).mismatches,
              ElementsAre("1 fsyncs of the WAL of no operation"));
}

TEST(MatchSyncsTest, AnFsyncOfAnotherOperationsCommitIsAMismatch) {
  std::vector<WalSync> syncs = {Sync(6), Sync(7)};
  EXPECT_THAT(MatchSyncs(Operations(), syncs).mismatches,
              ElementsAre(HasSubstr("create, commits 2 to 5: an fsync of "
                                    "commit 6,")));
}

// Its durable point alone is no fsync of the commit that it says is synced.
TEST(MatchSyncsTest, ASyncedTransactionWithNoFsyncOfItsOwnIsAMismatch) {
  std::vector<OperationRecord> operations = {
      {.name = "start"},
      {.name = "earlier", .commits = 3},
      {.name = "synced", .commits = 4, .synced_transactions = 1}};
  std::vector<WalSync> syncs = {Sync(3)};
  EXPECT_THAT(
      MatchSyncs(operations, syncs).mismatches,
      ElementsAre(HasSubstr("synced, commits 3 to 4: no fsync of a commit")));
}

TEST(MatchSyncsTest, NoOperationsHaveNone) {
  EXPECT_THAT(MatchSyncs({}, {}).commits, IsEmpty());
}

TEST(BoundsTest, TheMarksBeforeAnEpochAndAfterItBoundItsCommits) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<LogEntry> log,
      ParseLogList("0 0 0 MARK op0\n1 0 0 FLUSH\n2 0 0 MARK op1\n"
                   "3 0 0 FLUSH\n4 0 0 MARK op2\n5 0 0 FLUSH\n"
                   "6 0 0 MARK op3\n7 0 0 FLUSH\n"));
  constexpr std::array<int64_t, 4> kSynced = {0, 4, 0, 7};
  auto are = [](int64_t lower, int64_t acked, int64_t upper) {
    return AllOf(Field(&CommitBounds::lower, lower),
                 Field(&CommitBounds::acked, acked),
                 Field(&CommitBounds::upper, upper));
  };
  std::vector<OperationRecord> operations = Operations();
  EXPECT_THAT(BoundsOf(log, operations, kSynced, 1, 3), are(0, 2, 7));
  EXPECT_THAT(BoundsOf(log, operations, kSynced, 3, 5), are(4, 5, 7));
  EXPECT_THAT(BoundsOf(log, operations, kSynced, 5, 7), are(4, 7, 7));
  EXPECT_THAT(BoundsOf(log, operations, kSynced, 7, 8), are(7, 7, 7));
  EXPECT_THAT(BoundsOf(log, operations, kSynced, 0, 1), are(0, 0, 5));
}

TEST(BoundsTest, ALogWithoutMarksAllowsEveryCommit) {
  std::vector<int64_t> synced(Operations().size());
  EXPECT_THAT(BoundsOf({}, Operations(), synced, 0, 1),
              Field(&CommitBounds::upper, 7));
  EXPECT_THAT(BoundsOf({}, {}, {}, 0, 1), Field(&CommitBounds::upper, 0));
}

TEST(ReferenceStatesTest, TheLastCommitThatLeavesADatabaseCounts) {
  ReferenceStates states;
  for (std::string_view database : {"empty", "a", "a", "b"}) {
    states.Add(std::string(database));
  }
  EXPECT_EQ(states.Distinct(), 3);
  ReferenceStates::Verdict met = states.Judge("a", 2);
  EXPECT_EQ(met.outcome, Outcome::kAllowed);
  EXPECT_THAT(met.first, Optional(1));
  EXPECT_THAT(met.last, Optional(2));
  EXPECT_EQ(states.Judge("a", 3).outcome, Outcome::kLost);
  EXPECT_EQ(states.Judge("empty", 0).outcome, Outcome::kAllowed);
  ReferenceStates::Verdict none = states.Judge("c", 0);
  EXPECT_EQ(none.outcome, Outcome::kNoState);
  EXPECT_EQ(none.last, std::nullopt);
}

// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)

}  // namespace
}  // namespace dcfs
