// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of guest_margin.h: the margin of a guest over made up sizes.
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest_margin.h"
#include "test/qemu/tmpfs_pages.h"

namespace dcfs::guest_margin {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr double kFloor = 8.0;
constexpr uint64_t kMb = 1000000;
constexpr uint64_t kPagesPerMb = kMb / kPageBytes;

ArchiveSize Archive(uint64_t file_mb, uint64_t packed_mb) {
  return {file_mb * kMb, packed_mb * kMb, file_mb * kPagesPerMb};
}

Guest MakeGuest(const std::string &target, int mem) {
  return Guest{target, mem, 1, "image", "modules", "scripts", ""};
}

const Overhead kOverheads[] = {
    {256, 1, 11506}, {256, 2, 11600}, {300, 1, 11900},
    {320, 1, 12018}, {512, 1, 13000}, {4096, 1, 40000},
};

Report Check(const std::vector<Guest> &guests,
             const std::map<std::string, ArchiveSize> &sizes, double floor) {
  return CheckMargins(guests, sizes, kOverheads, floor);
}

const std::map<std::string, ArchiveSize> kSizes = {
    {"image", Archive(60, 25)}, {"modules", Archive(8, 3)},
    {"scripts", Archive(1, 1)}, {"disks", Archive(5, 2)},
    {"big", Archive(80, 33)},
};

// The pages the root of `guest` may hold: what a margin of zero is.
uint64_t LimitPages(const Guest &guest,
                    const std::map<std::string, ArchiveSize> &sizes) {
  return Check({guest}, sizes, -1e9).rows.at(0).limit_pages;
}

TEST(CheckMargins, AGuestThatFitsHasItsRoomAsTheMargin) {
  const Report report = Check({MakeGuest("//t:a", 256)}, kSizes, kFloor);
  ASSERT_THAT(report.rows, SizeIs(1));
  const Row &row = report.rows[0];
  EXPECT_EQ(row.file_pages, 69 * kPagesPerMb);
  EXPECT_DOUBLE_EQ(row.margin_mb,
                   (static_cast<double>(row.limit_pages) - row.file_pages) *
                       kPageBytes / 1e6);
  EXPECT_EQ(row.image_bytes, 60 * kMb);
  EXPECT_EQ(row.packed_bytes, 29 * kMb);
}

TEST(CheckMargins, TheLastPageThatFitsPassesAndOneMoreDoesNot) {
  Guest guest = MakeGuest("//t:edge", 256);
  std::map<std::string, ArchiveSize> sizes = kSizes;
  const uint64_t limit = LimitPages(guest, sizes);
  // The image's files fill the limit but for the other archives' pages.
  const uint64_t others = (8 + 1) * kPagesPerMb;
  sizes["image"].file_pages = limit - others;
  EXPECT_THAT(Check({guest}, sizes, 0).failures, IsEmpty());
  sizes["image"].file_pages = limit - others + 1;
  const Report over = Check({guest}, sizes, 0);
  ASSERT_THAT(over.failures, SizeIs(1));
  EXPECT_THAT(over.failures[0], HasSubstr("//t:edge"));
  EXPECT_LT(over.rows[0].margin_mb, 0);
}

TEST(CheckMargins, JustBelowTheFloorFailsAndNamesTheTarget) {
  const Guest guest = MakeGuest("//t:near", 256);
  std::map<std::string, ArchiveSize> sizes = kSizes;
  const uint64_t limit = LimitPages(guest, sizes);
  const uint64_t floor_pages =
      static_cast<uint64_t>(std::ceil(kFloor * 1e6 / kPageBytes));
  const uint64_t others = (8 + 1) * kPagesPerMb;
  sizes["image"].file_pages = limit - others - floor_pages;
  EXPECT_THAT(Check({guest}, sizes, kFloor).failures, IsEmpty());
  sizes["image"].file_pages += 1;
  const Report report = Check({guest}, sizes, kFloor);
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:near"));
  EXPECT_THAT(report.failures[0], HasSubstr("at mem 256 MiB"));
  EXPECT_THAT(report.failures[0], HasSubstr("floor of 8.0 MB"));
  EXPECT_THAT(report.failures[0], HasSubstr("Raise the test's mem="));
}

TEST(CheckMargins, MoreMemoryRaisesTheLimitByHalfOfWhatItAddsLessOverhead) {
  const uint64_t at_256 = LimitPages(MakeGuest("//t:a", 256), kSizes);
  const uint64_t at_320 = LimitPages(MakeGuest("//t:a", 320), kSizes);
  // 64 MiB is 16384 pages, of which 512 more are the kernel's own.
  EXPECT_EQ(at_320 - at_256, (16384 - (12018 - 11506)) / 2);
}

TEST(CheckMargins, AGuestWhoseMemoryWasNotMeasuredFailsWithoutARow) {
  const Report report = Check({MakeGuest("//t:small", 192)}, kSizes, kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:small"));
  EXPECT_THAT(report.failures[0], HasSubstr("mem 192 MiB with 1 CPUs"));
  EXPECT_THAT(report.failures[0], HasSubstr("kOverheads"));
}

TEST(CheckMargins, TheCpuCountSelectsTheMeasuredOverhead) {
  Guest two = MakeGuest("//t:two", 256);
  two.cpus = 2;
  const uint64_t one_cpu = LimitPages(MakeGuest("//t:one", 256), kSizes);
  EXPECT_EQ(one_cpu - LimitPages(two, kSizes), (11600 - 11506) / 2);
  Guest three = MakeGuest("//t:three", 256);
  three.cpus = 3;
  const Report report = Check({three}, kSizes, kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("with 3 CPUs"));
}

TEST(CheckMargins, ThePackedArchivesAreTakenOutOfTheMemory) {
  std::map<std::string, ArchiveSize> sizes = kSizes;
  const uint64_t before = LimitPages(MakeGuest("//t:a", 256), sizes);
  sizes["image"].packed_bytes += 4 * kMb;
  const uint64_t after = LimitPages(MakeGuest("//t:a", 256), sizes);
  // 4 MB is 977 pages (rounded up), half of which the root loses.
  EXPECT_NEAR(static_cast<double>(before - after), 977 / 2.0, 1.0);
}

TEST(CheckMargins, AGuestWithNoScriptsArchiveHasNone) {
  Guest guest = MakeGuest("//t:traced", 256);
  guest.scripts = "";
  const Report report = Check({guest}, kSizes, kFloor);
  ASSERT_THAT(report.rows, SizeIs(1));
  EXPECT_EQ(report.rows[0].scripts_bytes, 0);
  EXPECT_EQ(report.rows[0].file_pages, 68 * kPagesPerMb);
}

TEST(CheckMargins, AMissingSizeFailsLoudlyAndNeverPasses) {
  Guest guest = MakeGuest("//t:lost", 4096);
  guest.modules = "modules_not_built";
  const Report report = Check({guest}, kSizes, kFloor);
  EXPECT_THAT(report.rows, IsEmpty());
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:lost"));
  EXPECT_THAT(report.failures[0], HasSubstr("modules_not_built"));
  EXPECT_THAT(report.failures[0], HasSubstr("no unpacked size"));
  // Every archive is looked up, not only the first.
  guest.image = "image_not_built";
  EXPECT_THAT(Check({guest}, kSizes, kFloor).failures, SizeIs(2));
}

TEST(CheckMargins, TheRamDisksArchiveCounts) {
  Guest plain = MakeGuest("//t:plain", 256);
  Guest disks = MakeGuest("//t:disks", 256);
  disks.ram_disks = "disks";
  const Report report = Check({plain, disks}, kSizes, kFloor);
  ASSERT_THAT(report.rows, SizeIs(2));
  EXPECT_EQ(report.rows[0].target, "//t:disks");
  EXPECT_EQ(report.rows[0].ram_disks_bytes, 5 * kMb);
  EXPECT_EQ(report.rows[0].file_pages,
            report.rows[1].file_pages + 5 * kPagesPerMb);
  disks.ram_disks = "disks_not_built";
  EXPECT_THAT(Check({disks}, kSizes, kFloor).failures,
              ElementsAre(HasSubstr("ram-disks archive disks_not_built")));
}

TEST(CheckMargins, TwoTargetsSharingAnArchiveAreEachCounted) {
  Guest a = MakeGuest("//t:a", 256);
  Guest b = MakeGuest("//t:b", 256);
  b.image = "big";
  Guest c = MakeGuest("//t:c", 256);
  const Report report = Check({a, b, c}, kSizes, kFloor);
  // The sharers a and c have the one margin; b, with the bigger image, is
  // nearest and the only one to fail.
  ASSERT_THAT(report.rows, SizeIs(3));
  EXPECT_EQ(report.rows[0].target, "//t:b");
  EXPECT_DOUBLE_EQ(report.rows[1].margin_mb, report.rows[2].margin_mb);
  ASSERT_THAT(report.failures, SizeIs(1));
  EXPECT_THAT(report.failures[0], HasSubstr("//t:b"));
}

TEST(CheckMargins, TheRowsAreTheNearestFirst) {
  const Report report =
      Check({MakeGuest("//t:roomy", 512), MakeGuest("//t:tight", 256),
             MakeGuest("//t:mid", 300)},
            kSizes, kFloor);
  ASSERT_THAT(report.rows, SizeIs(3));
  EXPECT_EQ(report.rows[0].target, "//t:tight");
  EXPECT_EQ(report.rows[1].target, "//t:mid");
  EXPECT_EQ(report.rows[2].target, "//t:roomy");
}

TEST(ParseGuests, ReadsALineAndTheDashes) {
  EXPECT_THAT(ParseGuests("//t:a\t256\t1\timg\tmod\tscr\t-\n"
                          "//t:b\t320\t2\timg\tmod\t-\tdisks\n"),
              IsOkAndHolds(ElementsAre(
                  testing::AllOf(testing::Field(&Guest::target, "//t:a"),
                                 testing::Field(&Guest::mem_mib, 256),
                                 testing::Field(&Guest::scripts, "scr"),
                                 testing::Field(&Guest::ram_disks, "")),
                  testing::AllOf(testing::Field(&Guest::target, "//t:b"),
                                 testing::Field(&Guest::mem_mib, 320),
                                 testing::Field(&Guest::cpus, 2),
                                 testing::Field(&Guest::scripts, ""),
                                 testing::Field(&Guest::ram_disks, "disks")))));
}

TEST(ParseGuests, ALineOfAnotherShapeIsAnError) {
  EXPECT_THAT(ParseGuests("//t:a\t256\t1\timg\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseGuests("//t:a\tmany\t1\timg\tmod\tscr\t-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("not a number")));
  // A guest with no memory in its row is not given the default.
  EXPECT_THAT(
      ParseGuests("//t:a\t-\t1\timg\tmod\tscr\t-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("not a number")));
  EXPECT_THAT(ParseGuests("//t:a\t256\t1\t-\tmod\tscr\t-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("image and modules")));
  EXPECT_THAT(ParseGuests("//t:a\t256\tmany\timg\tmod\tscr\t-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("cpus is not a number")));
}

TEST(ParseSizes, ReadsNamesAndThreeSizes) {
  const auto sizes = ParseSizes("a\t1\t2\t3\nb\t22\t33\t44\n");
  ASSERT_TRUE(sizes.ok()) << sizes.status();
  EXPECT_EQ(sizes->at("a").unpacked_bytes, 1);
  EXPECT_EQ(sizes->at("a").packed_bytes, 2);
  EXPECT_EQ(sizes->at("a").file_pages, 3);
  EXPECT_EQ(sizes->at("b").file_pages, 44);
  EXPECT_THAT(ParseSizes("a\t1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseSizes("a\t1\t2\tmany\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs::guest_margin
