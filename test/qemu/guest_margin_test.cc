// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The margin of every end-to-end guest test between what its initramfs
// unpacks to and what its memory holds of that (guest_margin.h), before any
// guest boots. The log has the table, the nearest guest first. Environment,
// from BUILD.bazel: GUEST_MARGIN_TABLE (a file: ParseMarginGuests' lines),
// GUEST_MARGIN_SIZES (the files of the sizes, each named <archive>.unpacked,
// holding the unpacked bytes, the packed bytes and the file pages),
// GUEST_MARGIN_FLOOR_MB, GUEST_MARGIN_PINS (lines the table must have, one to
// a line: the real rows of a few guests, which fail when the way Bazel prints
// a rule's arguments changes the numbers the parsing finds).
#include "test/qemu/guest_margin.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

std::string ReadFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TEST(GuestMarginTest, EveryGuestHasRoomForWhatItUnpacks) {
  std::string size_files = TestEnvironmentValue("GUEST_MARGIN_SIZES");
  ASSERT_FALSE(size_files.empty()) << "GUEST_MARGIN_SIZES is unset";
  std::string sizes_text;
  std::string suffix = ".unpacked";
  for (std::string_view path :
       absl::StrSplit(size_files, ' ', absl::SkipEmpty())) {
    std::string name = std::filesystem::path(path).filename().string();
    ASSERT_TRUE(
        name.size() > suffix.size() &&
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
        << path;
    name.resize(name.size() - suffix.size());
    std::string text = ReadFile(std::string(path));
    std::vector<std::string_view> fields =
        absl::StrSplit(absl::StripAsciiWhitespace(text), ' ');
    ASSERT_EQ(fields.size(), 3) << path << " holds no size: " << text;
    absl::StrAppend(&sizes_text, name, "\t", absl::StrJoin(fields, "\t"), "\n");
  }
  absl::StatusOr<absl::btree_map<std::string, MarginArchiveSize>> sizes =
      ParseMarginSizes(sizes_text);
  ASSERT_TRUE(sizes.ok()) << sizes.status();
  absl::StatusOr<std::vector<MarginGuest>> guests =
      ParseMarginGuests(ReadFile(TestEnvironmentValue("GUEST_MARGIN_TABLE")));
  ASSERT_TRUE(guests.ok()) << guests.status();
  ASSERT_FALSE(guests->empty()) << "no guest in the table";
  double floor_mb = 0;
  ASSERT_TRUE(absl::SimpleAtod(TestEnvironmentValue("GUEST_MARGIN_FLOOR_MB"),
                               &floor_mb));

  MarginReport report = CheckMargins(*guests, *sizes, kOverheads, floor_mb);
  absl::PrintF(
      "%d guests, the nearest first (floor %g MB; files = pages the root tmpfs "
      "takes, of what it may hold; sizes in 1e6 bytes):\n",
      report.rows.size(), floor_mb);
  for (const MarginRow &row : report.rows) {
    absl::PrintF("%s\n", FormatMarginRow(row));
  }
  for (const std::string &failure : report.failures) {
    ADD_FAILURE() << failure;
  }
}

// The overheads were measured on one kernel series: a new series needs them
// measured again, and the cached verdict of this test must not outlive it. A
// new patch release inside the series (@bedrock//test/env:kernel.bzl) is
// measured equal to within a page, as 6.18.67 and 6.18.68 were.
TEST(GuestMarginTest, TheKernelIsTheSeriesTheOverheadsWereMeasuredOn) {
  std::string config =
      ReadFile(TestEnvironmentValue("GUEST_MARGIN_KERNEL_CONFIG"));
  std::string_view mark = "# Linux/x86_64 ";
  size_t at = config.find(mark);
  ASSERT_NE(at, std::string::npos) << "no release in the kernel configuration";
  std::string release = config.substr(
      at + mark.size(), config.find(' ', at + mark.size()) - at - mark.size());
  std::vector<std::string_view> parts = absl::StrSplit(release, '.');
  ASSERT_GE(parts.size(), 2u) << "release " << release << " has no series";
  EXPECT_EQ(absl::StrCat(parts[0], ".", parts[1]), kMeasuredSeries)
      << "measure the overhead again on " << release
      << ": boot guests of each memory and CPU count with ignore_loglevel, "
         "read the Memory: line and update kOverheads and kMeasuredSeries "
         "(guest_margin.h)";
}

// The rows of two qemu_test guests, one that boots systemd and one that boots
// bedrock's own image, as the parsing of their rule's arguments finds them.
TEST(GuestMarginTest, TheTableHasTheRowsOfPinnedGuests) {
  std::string table = ReadFile(TestEnvironmentValue("GUEST_MARGIN_TABLE"));
  std::vector<std::string_view> lines = absl::StrSplit(table, '\n');
  int pins = 0;
  for (std::string_view pin :
       absl::StrSplit(TestEnvironmentValue("GUEST_MARGIN_PINS"), '\n',
                      absl::SkipEmpty())) {
    ++pins;
    EXPECT_TRUE(absl::c_linear_search(lines, pin))
        << "no row " << pin << " in the table:\n"
        << table;
  }
  EXPECT_GE(pins, 2);
}

}  // namespace
}  // namespace dcfs
