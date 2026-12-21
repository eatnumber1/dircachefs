// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lifetime table's cases the walk does not reach or check
// (dcfs/testonly/lifetime_walk.h): inputs out of order, a FORGET of more
// than was counted, the inputs no model step makes, several nodeids at
// once, and the order of each step's effects. What the walk reaches is
// checked there, against formal/lifetime.tla.
#include "dcfs/lifetime_table.h"

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/lifetime.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::VariantWith;

// A descriptor and a row the table only moves.
struct TestFd {
  int n = 0;
  friend bool operator==(const TestFd &, const TestFd &) = default;
};
struct TestRow {
  int n = 0;
};
using Table = LifetimeTable<TestFd, TestRow>;

constexpr Ino kFile = 5;
constexpr Ino kOther = 6;
constexpr TestFd kHeldFd{.n = 1};
constexpr TestFd kRecordFd{.n = 2};
constexpr TestRow kRow{.n = 3};

// `id` handed out once and removed with a descriptor: a removed record.
void MakeRecord(Table &table, Ino id, TestFd fd) {
  ASSERT_THAT(table.Step(Table::EntryReplied{.id = id}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::Retired{.id = id, .held = fd, .row = kRow}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::KeepRecord>(
                  Field(&Table::KeepRecord::id, id)))));
}

// `id` handed out once, written and last released with room under the cap:
// it holds `fd` until its last FORGET.
void MakeHeld(Table &table, Ino id, TestFd fd) {
  ASSERT_THAT(table.Step(Table::EntryReplied{.id = id}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = id}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::LastReleased{.id = id, .row_goes = false}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::OpenHold>(
                  Field(&Table::OpenHold::id, id)))));
  ASSERT_THAT(table.Step(Table::HoldResult{.id = id, .fd = fd}),
              IsOkAndHolds(IsEmpty()));
}

// The effects' order is the order the shell carries them out in, which
// the walk's checks do not see (the trace sees only where Noted falls), so
// the cases below each match a whole list.

TEST(LifetimeTableTest, ARowBackDropsTheRecordOnlyOnceTheHoldIsAnswered) {
  // The hold is reopened from the record's descriptor (OpenHold), so the
  // record must still be there when OpenHold is carried out.
  Table table(/*max_held=*/1);
  MakeRecord(table, kFile, kRecordFd);
  EXPECT_THAT(table.Step(Table::RowGivenBack{.id = kFile}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::OpenHold>(
                  Field(&Table::OpenHold::id, kFile)))));
  EXPECT_TRUE(table.HasRecord(kFile));
  EXPECT_THAT(table.Step(Table::HoldResult{.id = kFile, .fd = kHeldFd}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::DropRecord>(
                  AllOf(Field(&Table::DropRecord::id, kFile),
                        Field(&Table::DropRecord::fd, kRecordFd),
                        Field(&Table::DropRecord::give_row_back, false))))));
  EXPECT_FALSE(table.HasRecord(kFile));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kHeld);
}

TEST(LifetimeTableTest, ARetirementClosesTheWrittenHoldBeforeKeepingTheRecord) {
  // A written file and a removed record of one nodeid never coexist (a
  // record's object gets no written_ entry, and its row back drops the
  // record), so the old record a retirement replaces
  // (ARetirementReplacesTheRecordItHad) never meets a written hold here.
  Table table(/*max_held=*/1);
  MakeHeld(table, kFile, kHeldFd);
  EXPECT_THAT(
      table.Step(Table::Retired{.id = kFile, .held = kRecordFd, .row = kRow}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::CloseFd>(Field(&Table::CloseFd::fd, kHeldFd)),
          VariantWith<Table::KeepRecord>(
              Field(&Table::KeepRecord::id, kFile)))));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kNo);
}

TEST(LifetimeTableTest, ARetirementWithNoRowClosesTheWrittenHoldFirst) {
  Table table(/*max_held=*/1);
  MakeHeld(table, kFile, kHeldFd);
  EXPECT_THAT(
      table.Step(
          Table::Retired{.id = kFile, .held = kRecordFd, .row = std::nullopt}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::CloseFd>(Field(&Table::CloseFd::fd, kHeldFd)),
          VariantWith<Table::CloseFd>(Field(&Table::CloseFd::fd, kRecordFd)))));
}

TEST(LifetimeTableTest, TheLastForgetReconcilesBeforeItsWarningsGo) {
  Table table(/*max_held=*/1);
  MakeHeld(table, kFile, kHeldFd);
  EXPECT_THAT(
      table.Step(Table::Forgot{.forget = {.id = kFile, .n = 1}}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::LastLookupGone>(
              Field(&Table::LastLookupGone::id, kFile)),
          VariantWith<Table::Reconcile>(
              Field(&Table::Reconcile::files,
                    ElementsAre(AllOf(
                        Field(&Table::Reconciled::id, kFile),
                        Field(&Table::Reconciled::held, Optional(kHeldFd)))))),
          VariantWith<Table::ForgetWarnings>(
              Field(&Table::ForgetWarnings::id, kFile)),
          VariantWith<Table::Noted>(AllOf(
              Field(&Table::Noted::id, kFile),
              Field(&Table::Noted::step, LifetimeStep::kForgot),
              Field(&Table::Noted::arg, 1u),
              Field(&Table::Noted::after,
                    Field(&Lifetime::written, Lifetime::Written::kNo)))))));
}

TEST(LifetimeTableTest, ABatchOfSeveralNodeidsNotesEachEntryThenReconciles) {
  constexpr Ino kKept = 7;
  Table table(/*max_held=*/1);
  MakeHeld(table, kFile, kHeldFd);
  MakeRecord(table, kOther, kRecordFd);
  ASSERT_THAT(table.Step(Table::RecordNamed{.id = kOther}),
              IsOkAndHolds(IsEmpty()));
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(table.Step(Table::EntryReplied{.id = kKept}),
                IsOkAndHolds(IsEmpty()));
  }
  EXPECT_THAT(
      table.Step(Table::ForgotBatch{.forgets = {{.id = kFile, .n = 1},
                                                {.id = kKept, .n = 1},
                                                {.id = kOther, .n = 1}}}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::LastLookupGone>(
              Field(&Table::LastLookupGone::id, kFile)),
          VariantWith<Table::Noted>(
              AllOf(Field(&Table::Noted::id, kFile),
                    Field(&Table::Noted::step, LifetimeStep::kForgotInBatch))),
          // Not its last: noted, nothing else.
          VariantWith<Table::Noted>(AllOf(
              Field(&Table::Noted::id, kKept),
              Field(&Table::Noted::after, Field(&Lifetime::lookups, 1u)))),
          VariantWith<Table::DropRecord>(
              AllOf(Field(&Table::DropRecord::id, kOther),
                    Field(&Table::DropRecord::fd, kRecordFd),
                    Field(&Table::DropRecord::give_row_back, true))),
          VariantWith<Table::LastLookupGone>(
              Field(&Table::LastLookupGone::id, kOther)),
          VariantWith<Table::Noted>(AllOf(
              Field(&Table::Noted::id, kOther),
              Field(&Table::Noted::after, Field(&Lifetime::removed, false)))),
          // One reconciliation for the batch, then each last one's warnings.
          VariantWith<Table::Reconcile>(
              Field(&Table::Reconcile::files,
                    ElementsAre(AllOf(
                        Field(&Table::Reconciled::id, kFile),
                        Field(&Table::Reconciled::held, Optional(kHeldFd)))))),
          VariantWith<Table::ForgetWarnings>(
              Field(&Table::ForgetWarnings::id, kFile)),
          VariantWith<Table::ForgetWarnings>(
              Field(&Table::ForgetWarnings::id, kOther)))));
}

TEST(LifetimeTableTest, DestroyReconcilesThenDropsTheRecordsInNodeidOrder) {
  constexpr TestFd kOtherRecordFd{.n = 4};
  constexpr Ino kHeld = 7;
  constexpr Ino kUnheld = 8;
  Table table(/*max_held=*/1);
  // Made out of nodeid order: the order of the effects is the nodeids'.
  MakeRecord(table, kOther, kOtherRecordFd);
  MakeRecord(table, kFile, kRecordFd);
  ASSERT_THAT(table.Step(Table::RecordNamed{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kUnheld}),
              IsOkAndHolds(IsEmpty()));
  MakeHeld(table, kHeld, kHeldFd);
  EXPECT_THAT(
      table.Step(Table::Destroyed{}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::Reconcile>(Field(
              &Table::Reconcile::files,
              ElementsAre(
                  AllOf(Field(&Table::Reconciled::id, kHeld),
                        Field(&Table::Reconciled::held, Optional(kHeldFd))),
                  AllOf(Field(&Table::Reconciled::id, kUnheld),
                        Field(&Table::Reconciled::held, std::nullopt))))),
          VariantWith<Table::DropRecord>(
              AllOf(Field(&Table::DropRecord::id, kFile),
                    Field(&Table::DropRecord::fd, kRecordFd),
                    Field(&Table::DropRecord::give_row_back, true))),
          VariantWith<Table::DropRecord>(
              AllOf(Field(&Table::DropRecord::id, kOther),
                    Field(&Table::DropRecord::fd, kOtherRecordFd),
                    Field(&Table::DropRecord::give_row_back, false))))));
  EXPECT_EQ(table.Counted(kHeld), std::nullopt);
  EXPECT_FALSE(table.HasRecord(kFile));
}

// `id`'s count in `counts`, found by key.
std::optional<uint64_t> CountIn(
    const absl::flat_hash_map<Ino, uint64_t> &counts, Ino id) {
  auto it = counts.find(id);
  if (it == counts.end()) return std::nullopt;
  return it->second;
}

TEST(LifetimeTableTest, CountsAreEveryNodeidTheKernelHolds) {
  Table table(/*max_held=*/1);
  for (Ino id : {kFile, kFile, kOther}) {
    ASSERT_THAT(table.Step(Table::EntryReplied{.id = id}),
                IsOkAndHolds(IsEmpty()));
  }
  // Looked at by key and size only: a matcher over the whole table would
  // walk it in hash order (tools/unordered_walk_sites.txt).
  const absl::flat_hash_map<Ino, uint64_t> &counts = table.Counts();
  EXPECT_EQ(counts.size(), 2u);
  EXPECT_THAT(CountIn(counts, kFile), Optional(2u));
  EXPECT_THAT(CountIn(counts, kOther), Optional(1u));
  // A nodeid leaves with its last lookup.
  ASSERT_THAT(table.Step(Table::Forgot{.forget = {.id = kOther, .n = 1}}),
              IsOkAndHolds(SizeIs(3)));
  EXPECT_EQ(counts.size(), 1u);
  EXPECT_EQ(CountIn(counts, kOther), std::nullopt);
  ASSERT_THAT(table.Step(Table::Destroyed{}), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(counts.size(), 0u);
}

TEST(LifetimeTableTest, AnInputWhileAHoldIsAskedForIsRefused) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::LastReleased{.id = kFile, .row_goes = false}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::OpenHold>(
                  Field(&Table::OpenHold::id, kFile)))));
  EXPECT_THAT(table.Step(Table::EntryReplied{.id = kOther}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("hold was asked for")));
  EXPECT_EQ(table.Counted(kOther), std::nullopt);
  // Still asked for: its answer is taken.
  EXPECT_THAT(table.Step(Table::HoldResult{.id = kFile, .fd = kHeldFd}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kHeld);
}

TEST(LifetimeTableTest, AHoldNotAskedForIsRefused) {
  Table table(/*max_held=*/1);
  EXPECT_THAT(table.Step(Table::HoldResult{.id = kFile, .fd = kHeldFd}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("not asked for")));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kNo);
}

TEST(LifetimeTableTest, AHoldOfAnotherNodeidIsRefused) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::LastReleased{.id = kFile, .row_goes = false}),
              IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(table.Step(Table::HoldResult{.id = kOther, .fd = kHeldFd}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("nodeid 6 that was not asked for")));
}

TEST(LifetimeTableTest, ARowBackWithNoRecordIsRefused) {
  Table table(/*max_held=*/1);
  EXPECT_THAT(table.Step(Table::RowGivenBack{.id = kFile}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("no removed record")));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kNo);
}

TEST(LifetimeTableTest, ANameWithNoRecordIsRefused) {
  Table table(/*max_held=*/1);
  EXPECT_THAT(table.Step(Table::RecordNamed{.id = kFile}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("no removed record")));
}

TEST(LifetimeTableTest, AForgetOfANodeidNeverCountedIsTheLast) {
  Table table(/*max_held=*/1);
  MakeRecord(table, kOther, kRecordFd);
  EXPECT_THAT(table.Step(Table::Forgot{.forget = {.id = kFile, .n = 1}}),
              IsOkAndHolds(ElementsAre(
                  VariantWith<Table::LogUndercount>(
                      AllOf(Field(&Table::LogUndercount::id, kFile),
                            Field(&Table::LogUndercount::n, 1u),
                            Field(&Table::LogUndercount::counted, 0u))),
                  VariantWith<Table::LastLookupGone>(
                      Field(&Table::LastLookupGone::id, kFile)),
                  VariantWith<Table::ForgetWarnings>(
                      Field(&Table::ForgetWarnings::id, kFile)),
                  VariantWith<Table::Noted>(Field(&Table::Noted::id, kFile)))));
  // The other nodeid's record is its own.
  EXPECT_TRUE(table.HasRecord(kOther));
}

TEST(LifetimeTableTest, AForgetOfMoreThanCountedLetsTheRecordGo) {
  Table table(/*max_held=*/1);
  MakeRecord(table, kFile, kRecordFd);
  EXPECT_THAT(table.Step(Table::Forgot{.forget = {.id = kFile, .n = 2}}),
              IsOkAndHolds(ElementsAre(
                  VariantWith<Table::LogUndercount>(
                      AllOf(Field(&Table::LogUndercount::n, 2u),
                            Field(&Table::LogUndercount::counted, 1u))),
                  VariantWith<Table::DropRecord>(
                      AllOf(Field(&Table::DropRecord::fd, kRecordFd),
                            Field(&Table::DropRecord::give_row_back, false))),
                  VariantWith<Table::LastLookupGone>(
                      Field(&Table::LastLookupGone::id, kFile)),
                  VariantWith<Table::ForgetWarnings>(
                      Field(&Table::ForgetWarnings::id, kFile)),
                  VariantWith<Table::Noted>(
                      Field(&Table::Noted::after,
                            AllOf(Field(&Lifetime::lookups, 0u),
                                  Field(&Lifetime::removed, false)))))));
  EXPECT_EQ(table.Counted(kFile), std::nullopt);
}

TEST(LifetimeTableTest, AnUndoneTmpfileLeavesWritten) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(table.Step(Table::TmpfileUndone{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(table.Of(kFile).written, Lifetime::Written::kNo);
}

TEST(LifetimeTableTest, AnUndoneTmpfileClosesItsHeldDescriptor) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::LastReleased{.id = kFile, .row_goes = false}),
              IsOkAndHolds(SizeIs(1)));
  ASSERT_THAT(table.Step(Table::HoldResult{.id = kFile, .fd = kHeldFd}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(table.Step(Table::TmpfileUndone{.id = kFile}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::CloseFd>(
                  Field(&Table::CloseFd::fd, kHeldFd)))));
  // Its room under the cap is free again.
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kOther}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(table.Step(Table::LastReleased{.id = kOther, .row_goes = false}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::OpenHold>(
                  Field(&Table::OpenHold::id, kOther)))));
}

TEST(LifetimeTableTest, ARetirementReplacesTheRecordItHad) {
  Table table(/*max_held=*/1);
  MakeRecord(table, kFile, kRecordFd);
  EXPECT_THAT(
      table.Step(Table::Retired{.id = kFile, .held = kHeldFd, .row = kRow}),
      IsOkAndHolds(
          ElementsAre(VariantWith<Table::DropRecord>(AllOf(
                          Field(&Table::DropRecord::fd, kRecordFd),
                          Field(&Table::DropRecord::give_row_back, false))),
                      VariantWith<Table::KeepRecord>(
                          Field(&Table::KeepRecord::id, kFile)))));
  EXPECT_TRUE(table.HasRecord(kFile));
}

TEST(LifetimeTableTest, ARetirementWithNoRowClosesTheHeldDescriptor) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::EntryReplied{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(table.Step(Table::Retired{
                  .id = kFile, .held = kHeldFd, .row = std::nullopt}),
              IsOkAndHolds(ElementsAre(VariantWith<Table::CloseFd>(
                  Field(&Table::CloseFd::fd, kHeldFd)))));
  EXPECT_FALSE(table.HasRecord(kFile));
}

TEST(LifetimeTableTest, ARetirementOfANodeidNotHeldClosesTheHeldDescriptor) {
  // Its last FORGET came before its retirement: no record, since nothing
  // can ask for it again.
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::EntryReplied{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::Forgot{.forget = {.id = kFile, .n = 1}}),
              IsOkAndHolds(SizeIs(3)));
  EXPECT_THAT(
      table.Step(Table::Retired{.id = kFile, .held = kHeldFd, .row = kRow}),
      IsOkAndHolds(ElementsAre(
          VariantWith<Table::CloseFd>(Field(&Table::CloseFd::fd, kHeldFd)))));
  EXPECT_FALSE(table.HasRecord(kFile));
}

TEST(LifetimeTableTest, DestroyReconcilesInBatchesOf4096) {
  // DirCacheFS::Destroy's batch.
  constexpr Ino kWritten = 4097;
  Table table(/*max_held=*/0);
  for (Ino id = 1; id <= kWritten; ++id) {
    ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = id}),
                IsOkAndHolds(IsEmpty()));
  }
  absl::StatusOr<Table::Effects> effects = table.Step(Table::Destroyed{});
  ASSERT_THAT(effects, IsOkAndHolds(SizeIs(2)));
  const auto &first = std::get<Table::Reconcile>((*effects)[0]).files;
  const auto &second = std::get<Table::Reconcile>((*effects)[1]).files;
  ASSERT_THAT(first, SizeIs(4096));
  EXPECT_EQ(first.front().id, 1);
  EXPECT_EQ(first.back().id, 4096);
  EXPECT_THAT(second, ElementsAre(Field(&Table::Reconciled::id, kWritten)));
  EXPECT_EQ(table.Of(kWritten).written, Lifetime::Written::kNo);
}

TEST(LifetimeTableTest, ASecondWritableOpenKeepsTheHeldDescriptor) {
  Table table(/*max_held=*/1);
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::LastReleased{.id = kFile, .row_goes = false}),
              IsOkAndHolds(SizeIs(1)));
  ASSERT_THAT(table.Step(Table::HoldResult{.id = kFile, .fd = kHeldFd}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::WritableOpenBegan{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(table.Step(Table::EntryReplied{.id = kFile}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(
      table.Step(Table::Forgot{.forget = {.id = kFile, .n = 1}}),
      IsOkAndHolds(Contains(VariantWith<Table::Reconcile>(Field(
          &Table::Reconcile::files,
          ElementsAre(Field(&Table::Reconciled::held, Optional(kHeldFd))))))));
}

}  // namespace
}  // namespace dcfs
