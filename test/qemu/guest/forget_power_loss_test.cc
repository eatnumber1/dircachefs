// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs may forget any cache row that no Kept entry holds (row F3116), and a
// power loss after it still leaves right answers: what a daemon started after
// the boot says is what the disk had. The scenario of the harness
// (forget_harness.h, RunPowerLossAt) runs on vdc, under a device-mapper device
// whose writes the test loses; the cache is on vdb.
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/forget_list.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;
using ::testing::Not;

// The first step that syncs: of the points before it, but for the first, the
// disk has nothing that the scenario made.
constexpr int kFirstSyncStep = 7;
// The step after it renames d/b to d/c: the disk has the directory, and the old
// name.
constexpr int kRenamedPoint = 8;

class ForgetPowerLossTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    FailingDiskTest::SetUp();
    if (HasFatalFailure()) return;
    ASSERT_OK_AND_ASSIGN(fstype_, VariantFilesystem());
    ASSERT_THAT(MountIt(), IsOk());
    aside_ = absl::StrCat(TestTmp(), "/aside");
    ASSERT_THAT(MakeDirectory(aside_), IsOk());
  }
  void TearDown() override {
    EXPECT_THAT(Unmount(), IsOk());
    RemoveAll(aside_);
    FailingDiskTest::TearDown();
  }

  // No commit of its own, but those that the scenario asks for: an answer that
  // a fault makes wrong is wrong in every run.
  absl::Status MountIt() const {
    std::string_view options = MountOptions(fstype_);
    if (fstype_ == "ext4") options = "commit=3600";
    if (fstype_ == "xfs") {
      // The most it takes (Documentation/admin-guide/xfs.rst): two hours.
      RETURN_IF_ERROR(
          WriteStringToFile("/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"));
    }
    return Mount(fstype_, options);
  }

  PowerLoss Power() {
    return PowerLoss{.lose = [this] { return DropWrites(); },
                     .boot = [this]() -> absl::Status {
                       RETURN_IF_ERROR(Unmount());
                       RETURN_IF_ERROR(Works());
                       return MountIt();
                     }};
  }

  // `drop_caches`: as the harness does everywhere else, so that the kernel asks
  // dcfs again for what it knew. It makes xfs write what it has, or some of it,
  // on a thread of its own (fs/xfs/xfs_icache.c:xfs_reclaim_inodes_nr pushes
  // the log's items, Linux v7.3-rc7; Read, not pinned: only what is expected to
  // be lost rests on it), so only a run without it is sure to lose what no sync
  // wrote.
  ForgetHarness Harness(const ForgetList &list, bool drop_caches) const {
    return ForgetHarness(mount_point_,
                         HarnessOptions{.drop_caches = drop_caches,
                                        .forgettable = list.forgettable,
                                        .kept = list.kept,
                                        .aside = aside_});
  }

  std::string fstype_;
  std::string aside_;
};

// The rows of `plan` that no Kept entry holds, those of each forget function
// together.
std::vector<std::vector<size_t>> RowsByFunction(const Plan &plan) {
  absl::btree_map<size_t, std::vector<size_t>> by_entry;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    if (plan.rows[i].kept.has_value()) continue;
    by_entry[plan.rows[i].entry].push_back(i);
  }
  std::vector<std::vector<size_t>> rows;
  for (auto &[entry, of_entry] : by_entry) rows.push_back(std::move(of_entry));
  return rows;
}

class PowerLossAtEveryPoint : public ForgetPowerLossTest,
                              public testing::WithParamInterface<int> {};

// One run for each forget function, of all its rows that no Kept entry holds,
// and one of them all; and, with the kernel's caches kept, the control, which
// forgets nothing, and again one of them all. As the steps left the point:
// after a clean moment there is nothing that the disk lacks.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PowerLossAtEveryPoint, AfterAForgetTheAnswersAreTheDisks) {
  int point = GetParam();
  ForgetList list = MakeForgetList();
  PowerLoss power = Power();
  for (bool drop_caches : {false, true}) {
    ForgetHarness harness = Harness(list, drop_caches);
    ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(point));
    std::vector<Selection> runs = {Selection{.kind = Selection::Kind::kAll}};
    if (drop_caches) {
      for (const std::vector<size_t> &rows : RowsByFunction(plan)) {
        runs.push_back(Selection{.kind = Selection::Kind::kRows, .rows = rows});
      }
    } else {
      runs.push_back(Selection{});
    }
    for (const Selection &selection : runs) {
      ASSERT_OK_AND_ASSIGN(
          RunReport report,
          harness.RunPowerLossAt(point, plan, selection, power));
      EXPECT_THAT(report.mismatches, IsEmpty())
          << ForgetHarness::Describe(point, report);
      EXPECT_THAT(report.forget_errors, IsEmpty())
          << ForgetHarness::Describe(point, report);
      if (!drop_caches && point > 0 && point < kFirstSyncStep) {
        EXPECT_THAT(report.lost, Not(IsEmpty()));
      }
    }
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Points, PowerLossAtEveryPoint,
                         testing::Range(0, kScenarioSteps + 1));

// The product's list without the Kept entries that `off` says of.
template <typename Off>
ForgetList ListWithout(Off off) {
  ForgetList list = MakeForgetList();
  std::vector<Kept> kept;
  for (Kept &entry : list.kept) {
    if (!off(entry)) kept.push_back(std::move(entry));
  }
  list.kept = std::move(kept);
  return list;
}

// What the entry of `dirty` guards, and that the harness would see a mark of
// the disk lost: with the entry off, the daemon after the boot shows what the
// disk never had.
TEST_F(ForgetPowerLossTest, TheDirtyRowsForgottenShowWhatTheDiskNeverHad) {
  ForgetList list =
      ListWithout([](const Kept &entry) { return entry.table == "dirty"; });
  ForgetHarness harness = Harness(list, /*drop_caches=*/false);
  PowerLoss power = Power();
  ASSERT_OK_AND_ASSIGN(Plan plan, harness.PlanAt(kRenamedPoint));
  ASSERT_OK_AND_ASSIGN(
      RunReport report,
      harness.RunPowerLossAt(
          kRenamedPoint, plan,
          Selection{.kind = Selection::Kind::kTable, .table = "dirty"}, power));
  EXPECT_GT(report.functions_run, 0);
  EXPECT_THAT(report.lost, Not(IsEmpty()));
  EXPECT_THAT(report.mismatches, Not(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
