// SPDX-License-Identifier: MIT
#include "test/qemu/cost_attribution.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cost {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// BTF v1 u32 words, per docs.kernel.org/bpf/btf.html. Deliberately use
// offsets unlike the guest kernel so a hard-coded layout cannot pass.
void Words(std::string &out, std::initializer_list<uint32_t> values) {
  for (uint32_t value : values)
    for (unsigned int byte = 0; byte < sizeof(value); ++byte)
      out.push_back(static_cast<char>((value >> (byte * 8)) & 255));
}

std::string Btf(std::string_view types, std::string_view strings) {
  std::string result;
  Words(result, {0x0001eb9f, 24, 0, static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(strings.size())});
  absl::StrAppend(&result, types, strings);
  return result;
}

TEST(CostBtfTest, ResolvesMembersAndSuffixSharedNamesAndEnums) {
  constexpr char kStrings[] = "\0file\0prefix_f_inode\0BIO_CGROUP_ACCT\0";
  std::string types;
  Words(types, {1, 4U << 24 | 1, 64, 13, 0, 24 * 8});
  Words(types, {0, 6U << 24 | 1, 4, 21, 7});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), 24);
  EXPECT_EQ(layout.at("enum.BIO_CGROUP_ACCT"), 7);
}

TEST(CostBtfTest, PromotesAnonymousStructAndUnionMembers) {
  constexpr char kStrings[] = "\0file\0f_path\0";
  std::string types;
  Words(types, {1, 4U << 24 | 1, 64, 0, 2, 16 * 8});
  Words(types, {0, 5U << 24 | 1, 32, 0, 3, 8 * 8});
  Words(types, {0, 4U << 24 | 1, 16, 6, 0, 0});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_path"), 24);
}

TEST(CostBtfTest, RejectsAnonymousAggregateCycles) {
  constexpr char kStrings[] = "\0file\0";
  std::string types;
  Words(types, {1, 4U << 24 | 1, 64, 0, 1, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cyclic")));
}

TEST(CostBtfTest, SkipsEveryOtherV1Kind) {
  std::string types;
  for (uint32_t kind = 1; kind <= 19; ++kind) {
    if (kind == 4 || kind == 6) continue;
    uint32_t count = (kind == 5 || kind == 13 || kind == 15 || kind == 19);
    Words(types, {0, kind << 24 | count, 0});
    if (kind == 1 || kind == 14 || kind == 17) Words(types, {0});
    if (kind == 3 || kind == 5 || kind == 15 || kind == 19)
      Words(types, {0, 0, 0});
    if (kind == 13) Words(types, {0, 0});
  }
  constexpr char kStrings[] = "\0file\0f_inode\0";
  Words(types, {1, 4U << 24 | 1, 64, 6, 0, 16 * 8});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), 16);
}

TEST(CostBtfTest, RejectsMalformedInputs) {
  EXPECT_THAT(ReadLayout(""), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ReadLayout(std::string(24, '\0')),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string types;
  Words(types, {0, 20U << 24, 0});
  EXPECT_THAT(ReadLayout(Btf(types, std::string(1, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("kind")));
  types.clear();
  Words(types, {0, 4U << 24 | 1, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(1, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("record")));
  EXPECT_THAT(ReadLayout(Btf("x", std::string(1, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("type")));
  types.clear();
  Words(types, {9, 2U << 24, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(1, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("offset")));
  types.clear();
  Words(types, {0, 2U << 24, 0});
  EXPECT_THAT(ReadLayout(Btf(types, "unterminated")),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("name")));
  std::string truncated = Btf(types, std::string(1, '\0'));
  truncated.pop_back();
  EXPECT_THAT(
      ReadLayout(truncated),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("section")));
}

TEST(CostBtfTest, DoesNotUseBitfieldsOrUnalignedMembersAsOffsets) {
  constexpr char kStrings[] = "\0file\0f_inode\0";
  for (uint32_t bits : {1U, 8U << 24 | 16U}) {
    std::string types;
    Words(types, {1, 1U << 31 | 4U << 24 | 1, 64, 6, 0, bits});
    ASSERT_OK_AND_ASSIGN(auto layout,
                         ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
    EXPECT_FALSE(layout.contains("file.f_inode"));
  }
}

TEST(CostBtfTest, ResolvesModuleNamesAndTypeIdsAgainstTheBase) {
  constexpr char kBaseStrings[] = "\0inode";
  constexpr char kSplitStrings[] = "ext4_io_end\0inode";
  std::string base_types;
  Words(base_types, {1, 4U << 24, 128});
  const std::string base =
      Btf(base_types, {kBaseStrings, sizeof(kBaseStrings)});
  std::string split_types;
  Words(split_types, {sizeof(kBaseStrings), 4U << 24 | 1, 64,
                      sizeof(kBaseStrings) + sizeof("ext4_io_end"), 1, 40 * 8});
  const std::string split =
      Btf(split_types, {kSplitStrings, sizeof(kSplitStrings)});
  ASSERT_OK_AND_ASSIGN(auto layout, ReadLayout(split, base));
  EXPECT_EQ(layout.at("ext4_io_end.inode"), 40);
  EXPECT_THAT(ReadLayout(split, "bad base"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ReadLayout("bad split", base),
              StatusIs(absl::StatusCode::kInvalidArgument));
}
TEST(CostCollectionTest, FailsClosedOnKernelAggregationErrorsAndMissedProbes) {
  EXPECT_THAT(CheckAggregationErrors(0), IsOk());
  EXPECT_THAT(CheckAggregationErrors(1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      CheckProbeProfile(
          "file_open 42 0\nbio_queue 100 0\nvfs_read_entry 1 0\n"
          "vfs_write_entry 2 0\nvfs_readv_entry 3 0\nvfs_writev_entry 4 0\n"
          "vfs_read_return 5 0\nvfs_write_return 6 0\n"
          "vfs_readv_return 7 0\nvfs_writev_return 8 0\n"),
      IsOk());
  for (std::string_view profile : {"", "file_open 42", "file_open 42 invalid"})
    EXPECT_THAT(CheckProbeProfile(profile),
                StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view probe :
       {"file_open", "bio_queue", "vfs_read_entry", "vfs_write_entry",
        "vfs_readv_entry", "vfs_writev_entry", "vfs_read_return",
        "vfs_write_return", "vfs_readv_return", "vfs_writev_return"})
    EXPECT_THAT(CheckProbeProfile(absl::StrCat(probe, " 42 1\n")),
                StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostCollectionTest, RequiresEqualityWithIoStatBeforeAnySubtraction) {
  EXPECT_THAT(
      ReconcileWrites({.raw_bytes = 8192, .excluded_bytes = 4096}, 8192),
      IsOk());
  EXPECT_THAT(ReconcileWrites({.raw_bytes = 4096}, 8192),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReconcileWrites({.raw_bytes = 8192}, 4096),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      ReconcileWrites({.raw_bytes = 4096, .excluded_bytes = 8192}, 4096),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostCollectionTest, ReadsOnlyCompleteNumericLedgerHeaders) {
  ASSERT_OK_AND_ASSIGN(
      auto result,
      ReadCostLedger("raw_bytes=8192\nexcluded_bytes=4096\nledger\n"));
  EXPECT_EQ(result.raw_bytes, 8192);
  EXPECT_EQ(result.excluded_bytes, 4096);
  for (std::string_view invalid :
       {"", "raw_bytes=8192", "raw_bytes=bad\nexcluded_bytes=0",
        "raw_bytes=1\nexcluded_bytes=bad", "raw_bytes=1\nwrong=0"})
    EXPECT_THAT(ReadCostLedger(invalid),
                StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CostCollectionTest, ReadsOnlyCompleteVfsMeterHeaders) {
  ASSERT_OK_AND_ASSIGN(
      auto result,
      ReadVfsCounts("vfs_reads=10 vfs_read_bytes=40960 vfs_writes=2 "
                    "vfs_write_bytes=8192\nCOST-FILE-VFS-READ file=x\n"));
  EXPECT_EQ(result.reads, 10);
  EXPECT_EQ(result.read_bytes, 40960);
  EXPECT_EQ(result.writes, 2);
  EXPECT_EQ(result.write_bytes, 8192);
  for (std::string_view invalid :
       {"", "vfs_reads=10",
        "vfs_reads=bad vfs_read_bytes=0 vfs_writes=0 "
        "vfs_write_bytes=0",
        "vfs_read_bytes=0 vfs_reads=0 vfs_writes=0 vfs_write_bytes=0",
        "vfs_reads=10 vfs_read_bytes=0 vfs_writes=0"})
    EXPECT_THAT(ReadVfsCounts(invalid),
                StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CostCollectionTest, AttributesReadBioToKnownFile) {
  Attribution result;
  AddReadBio(result, "database", 8192, 1);
  AddReadBio(result, "database", 4096, 1);
  EXPECT_EQ(result.reads.at("database").bytes, 12288);
  EXPECT_EQ(result.reads.at("database").count, 2);
  EXPECT_EQ(result.raw_bytes, 0);
  EXPECT_EQ(result.excluded_bytes, 0);
}

TEST(CostCollectionTest, KeepsUnknownReadBioUnattributed) {
  Attribution result;
  AddReadBio(result, "", 4096, 1);
  EXPECT_EQ(result.reads.at("unattributed").bytes, 4096);
  EXPECT_EQ(result.reads.at("unattributed").count, 1);
}

// A report only reads io.stat sums: formatting must not insert the counters a
// cgroup lacks (an insertion rehashes the map and frees the slots of the
// references already passed on, a heap-use-after-free under ASan), and a
// counter the cgroup lacks reads 0. An absent meter (attribution off) prints ?
// for its four keys, not 0, so a missing meter does not read as a measured
// "no I/O"; a present meter prints its counts.
TEST(CostReportTest, FormatCostLineReadsWithoutInserting) {
  absl::flat_hash_map<std::string, uint64_t> io;
  EXPECT_EQ(FormatCostLine(7, {1, 2, 3, 4, 5}, io, 0, std::nullopt),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
            "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
  EXPECT_THAT(io, IsEmpty());
  EXPECT_EQ(FormatCostLine(7, {1, 2, 3, 4, 5}, io, 0,
                           VfsCounts{.reads = 3,
                                     .read_bytes = 12288,
                                     .writes = 2,
                                     .write_bytes = 8192}),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=3 dcfs_vfs_read_bytes=12288 "
            "dcfs_vfs_writes=2 dcfs_vfs_write_bytes=8192");
  EXPECT_THAT(io, IsEmpty());
}

}  // namespace
}  // namespace dcfs::cost
