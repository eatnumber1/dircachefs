// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of guest_margin.h: the margin of a guest over made up sizes.
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest_margin.h"
#include "test/qemu/tmpfs_pages.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr double kFloor = 8.0;
constexpr uint64_t kMb = 1000000;
constexpr uint64_t kPagesPerMb = kMb / kMarginPageBytes;
// The guests' memory in MiB, matching the measured kOverheads below, and the
// floor that no margin is under.
constexpr int kMem256 = 256;
constexpr int kMem300 = 300;
constexpr int kMem320 = 320;
constexpr int kMem512 = 512;
constexpr int kMem4096 = 4096;
// A memory size no overhead was measured for.
constexpr int kMemUnmeasured = 192;
constexpr double kNoFloor = -1e9;
// The sizes the tests change or count by hand.
constexpr uint64_t kModulesMb = 8;
constexpr uint64_t kScriptsMb = 1;
constexpr uint64_t kDisksMb = 5;
constexpr uint64_t kExtraPackedMb = 4;
constexpr int kThreeCpus = 3;

MarginArchiveSize Archive(uint64_t file_mb, uint64_t packed_mb) {
  return {.unpacked_bytes = file_mb * kMb,
          .packed_bytes = packed_mb * kMb,
          .file_pages = file_mb * kPagesPerMb};
}

MarginGuest MakeGuest(const std::string &target, int mem) {
  return MarginGuest{.target = target,
                     .mem_mib = mem,
                     .cpus = 1,
                     .image = "image",
                     .modules = "modules",
                     .scripts = "scripts",
                     .ram_disks = ""};
}

const MarginOverhead kOverheads[] = {
    {.mem_mib = 256, .cpus = 1, .pages = 11506},
    {.mem_mib = 256, .cpus = 2, .pages = 11600},
    {.mem_mib = 300, .cpus = 1, .pages = 11900},
    {.mem_mib = 320, .cpus = 1, .pages = 12018},
    {.mem_mib = 512, .cpus = 1, .pages = 13000},
    {.mem_mib = 4096, .cpus = 1, .pages = 40000},
};

MarginReport Check(const std::vector<MarginGuest> &guests,
                   const absl::btree_map<std::string, MarginArchiveSize> &sizes,
                   double floor) {
  return CheckMargins(guests, sizes, kOverheads, floor);
}

const absl::NoDestructor<absl::btree_map<std::string, MarginArchiveSize>>
    kSizes(absl::btree_map<std::string, MarginArchiveSize>{
        {"image", Archive(60, 25)},
        {"modules", Archive(kModulesMb, 3)},
        {"scripts", Archive(kScriptsMb, 1)},
        {"disks", Archive(kDisksMb, 2)},
        {"big", Archive(80, 33)},
    });

// The pages the root of `guest` may hold: what a margin of zero is.
uint64_t LimitPages(
    const MarginGuest &guest,
    const absl::btree_map<std::string, MarginArchiveSize> &sizes) {
  return Check({guest}, sizes, kNoFloor).rows.at(0).limit_pages;
}

TEST(CheckMargins, AGuestThatFitsHasItsRoomAsTheMargin) {
  MarginReport report = Check({MakeGuest("//t:a", kMem256)}, (*kSizes), kFloor);
  ASSERT_THAT(report.rows, SizeIs(1));
  MarginRow &row = report.rows[0];
  EXPECT_EQ(row.file_pages, 69 * kPagesPerMb);
  EXPECT_DOUBLE_EQ(row.margin_mb, (static_cast<double>(row.limit_pages) -
                                   static_cast<double>(row.file_pages)) *
                                      kMarginPageBytes / 1e6);
  EXPECT_EQ(row.image_bytes, 60 * kMb);
  EXPECT_EQ(row.packed_bytes, 29 * kMb);
}

TEST(CheckMargins, TheLastPageThatFitsPassesAndOneMoreDoesNot) {
  MarginGuest guest = MakeGuest("//t:edge", kMem256);
  absl::btree_map<std::string, MarginArchiveSize> sizes = (*kSizes);
  uint64_t limit = LimitPages(guest, sizes);
  // The image's files fill the limit but for the other archives' pages.
  uint64_t others = (kModulesMb + kScriptsMb) * kPagesPerMb;
  sizes["image"].file_pages = limit - others;
  EXPECT_THAT(Check({guest}, sizes, 0).failures, IsEmpty());
  sizes["image"].file_pages = limit - others + 1;
  MarginReport over = Check({guest}, sizes, 0);
  ASSERT_THAT(over.failures, SizeIs(1));
  EXPECT_THAT(over.failures[0], HasSubstr("//t:edge"));
  EXPECT_LT(over.rows[0].margin_mb, 0);
}

TEST(CheckMargins, JustBelowTheFloorFailsAndNamesTheTarget) {
  MarginGuest guest = MakeGuest("//t:near", kMem256);
  absl::btree_map<std::string, MarginArchiveSize> sizes = (*kSizes);
  uint64_t limit = LimitPages(guest, sizes);
  uint64_t floor_pages = static_cast<uint64_t>(
      std::ceil(kFloor * static_cast<double>(kMb) / kMarginPageBytes));
  uint64_t others = (kModulesMb + kScriptsMb) * kPagesPerMb;
  sizes["image"].file_pages = limit - others - floor_pages;
  EXPECT_THAT(Check({guest}, sizes, kFloor).failures, IsEmpty());
  sizes["image"].file_pages += 1;
  MarginReport report = Check({guest}, sizes, kFloor);
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:near"));
  EXPECT_THAT(report.failures[0], HasSubstr("at mem 256 MiB"));
  EXPECT_THAT(report.failures[0], HasSubstr("floor of 8.0 MB"));
  EXPECT_THAT(report.failures[0], HasSubstr("Raise the test's mem="));
}

TEST(CheckMargins, MoreMemoryRaisesTheLimitByHalfOfWhatItAddsLessOverhead) {
  uint64_t at_256 = LimitPages(MakeGuest("//t:a", kMem256), (*kSizes));
  uint64_t at_320 = LimitPages(MakeGuest("//t:a", kMem320), (*kSizes));
  // 64 MiB is 16384 pages, of which 512 more are the kernel's own.
  EXPECT_EQ(at_320 - at_256, (16384 - (12018 - 11506)) / 2);
}

TEST(CheckMargins, AGuestWhoseMemoryWasNotMeasuredFailsWithoutARow) {
  MarginReport report =
      Check({MakeGuest("//t:small", kMemUnmeasured)}, (*kSizes), kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:small"));
  EXPECT_THAT(report.failures[0], HasSubstr("mem 192 MiB with 1 CPUs"));
  EXPECT_THAT(report.failures[0], HasSubstr("kOverheads"));
}

TEST(CheckMargins, TheCpuCountSelectsTheMeasuredOverhead) {
  MarginGuest two = MakeGuest("//t:two", kMem256);
  two.cpus = 2;
  uint64_t one_cpu = LimitPages(MakeGuest("//t:one", kMem256), (*kSizes));
  EXPECT_EQ(one_cpu - LimitPages(two, (*kSizes)), (11600 - 11506) / 2);
  MarginGuest three = MakeGuest("//t:three", kMem256);
  three.cpus = kThreeCpus;
  MarginReport report = Check({three}, (*kSizes), kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("with 3 CPUs"));
}

TEST(CheckMargins, ThePackedArchivesAreTakenOutOfTheMemory) {
  absl::btree_map<std::string, MarginArchiveSize> sizes = (*kSizes);
  uint64_t before = LimitPages(MakeGuest("//t:a", kMem256), sizes);
  sizes["image"].packed_bytes += kExtraPackedMb * kMb;
  uint64_t after = LimitPages(MakeGuest("//t:a", kMem256), sizes);
  // 4 MB is 977 pages (rounded up), half of which the root loses.
  EXPECT_NEAR(static_cast<double>(before - after), 977 / 2.0, 1.0);
}

TEST(CheckMargins, AGuestWithNoScriptsArchiveHasNone) {
  MarginGuest guest = MakeGuest("//t:traced", kMem256);
  guest.scripts = "";
  MarginReport report = Check({guest}, (*kSizes), kFloor);
  ASSERT_THAT(report.rows, SizeIs(1));
  EXPECT_EQ(report.rows[0].scripts_bytes, 0);
  EXPECT_EQ(report.rows[0].file_pages, 68 * kPagesPerMb);
}

TEST(CheckMargins, AMissingSizeFailsLoudlyAndNeverPasses) {
  MarginGuest guest = MakeGuest("//t:lost", kMem4096);
  guest.modules = "modules_not_built";
  MarginReport report = Check({guest}, (*kSizes), kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:lost"));
  EXPECT_THAT(report.failures[0], HasSubstr("modules_not_built"));
  EXPECT_THAT(report.failures[0], HasSubstr("no unpacked size"));
  // Every archive is looked up, not only the first.
  guest.image = "image_not_built";
  EXPECT_THAT(Check({guest}, (*kSizes), kFloor).failures, SizeIs(2));
}

TEST(CheckMargins, TheRamDisksArchiveCounts) {
  MarginGuest plain = MakeGuest("//t:plain", kMem256);
  MarginGuest disks = MakeGuest("//t:disks", kMem256);
  disks.ram_disks = "disks";
  MarginReport report = Check({plain, disks}, (*kSizes), kFloor);
  ASSERT_THAT(report.rows, SizeIs(2));
  EXPECT_EQ(report.rows[0].target, "//t:disks");
  EXPECT_EQ(report.rows[0].ram_disks_bytes, 5 * kMb);
  EXPECT_EQ(report.rows[0].file_pages,
            report.rows[1].file_pages + (kDisksMb * kPagesPerMb));
  disks.ram_disks = "disks_not_built";
  EXPECT_THAT(Check({disks}, (*kSizes), kFloor).failures,
              ElementsAre(HasSubstr("ram-disks archive disks_not_built")));
}

TEST(CheckMargins, TwoTargetsSharingAnArchiveAreEachCounted) {
  MarginGuest a = MakeGuest("//t:a", kMem256);
  MarginGuest b = MakeGuest("//t:b", kMem256);
  b.image = "big";
  MarginGuest c = MakeGuest("//t:c", kMem256);
  MarginReport report = Check({a, b, c}, (*kSizes), kFloor);
  // The sharers a and c have the one margin; b, with the bigger image, is
  // nearest and the only one to fail.
  ASSERT_THAT(report.rows, SizeIs(3));
  EXPECT_EQ(report.rows[0].target, "//t:b");
  EXPECT_DOUBLE_EQ(report.rows[1].margin_mb, report.rows[2].margin_mb);
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:b"));
}

TEST(CheckMargins, TheRowsAreTheNearestFirst) {
  MarginReport report =
      Check({MakeGuest("//t:roomy", kMem512), MakeGuest("//t:tight", kMem256),
             MakeGuest("//t:mid", kMem300)},
            (*kSizes), kFloor);
  ASSERT_THAT(report.rows, SizeIs(3));
  EXPECT_EQ(report.rows[0].target, "//t:tight");
  EXPECT_EQ(report.rows[1].target, "//t:mid");
  EXPECT_EQ(report.rows[2].target, "//t:roomy");
}

TEST(ParseGuests, ReadsALineAndTheDashes) {
  EXPECT_THAT(
      ParseMarginGuests("//t:a\t256\t1\timg\tmod\tscr\t-\n"
                        "//t:b\t320\t2\timg\tmod\t-\tdisks\n"),
      IsOkAndHolds(ElementsAre(
          testing::AllOf(testing::Field(&MarginGuest::target, "//t:a"),
                         testing::Field(&MarginGuest::mem_mib, kMem256),
                         testing::Field(&MarginGuest::scripts, "scr"),
                         testing::Field(&MarginGuest::ram_disks, "")),
          testing::AllOf(testing::Field(&MarginGuest::target, "//t:b"),
                         testing::Field(&MarginGuest::mem_mib, 320),
                         testing::Field(&MarginGuest::cpus, 2),
                         testing::Field(&MarginGuest::scripts, ""),
                         testing::Field(&MarginGuest::ram_disks, "disks")))));
}

TEST(ParseGuests, ALineOfAnotherShapeIsAnError) {
  EXPECT_THAT(ParseMarginGuests("//t:a\t256\t1\timg\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseMarginGuests("//t:a\tmany\t1\timg\tmod\tscr\t-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("not a number")));
  // A guest with no memory in its row is not given the default.
  EXPECT_THAT(
      ParseMarginGuests("//t:a\t-\t1\timg\tmod\tscr\t-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("not a number")));
  EXPECT_THAT(ParseMarginGuests("//t:a\t256\t1\t-\tmod\tscr\t-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("image and modules")));
  EXPECT_THAT(ParseMarginGuests("//t:a\t256\tmany\timg\tmod\tscr\t-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpus is not a number")));
}

TEST(ParseSizes, ReadsNamesAndThreeSizes) {
  auto sizes = ParseMarginSizes("a\t1\t2\t3\nb\t22\t33\t44\n");
  ASSERT_TRUE(sizes.ok()) << sizes.status();
  EXPECT_EQ(sizes->at("a").unpacked_bytes, 1);
  EXPECT_EQ(sizes->at("a").packed_bytes, 2);
  EXPECT_EQ(sizes->at("a").file_pages, 3);
  EXPECT_EQ(sizes->at("b").file_pages, 44);
  EXPECT_THAT(ParseMarginSizes("a\t1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseMarginSizes("a\t1\t2\tmany\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
