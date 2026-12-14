// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_attribution.h"

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cost {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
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
  const DiskCounts disks = {1, 2, 3, 4, 5};
  EXPECT_EQ(FormatCostLine(7, disks, io, 0, std::nullopt),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
            "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
  EXPECT_THAT(io, IsEmpty());
  VfsCounts vfs{
      .reads = 3, .read_bytes = 12288, .writes = 2, .write_bytes = 8192};
  EXPECT_EQ(FormatCostLine(7, disks, io, 0, vfs),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=3 dcfs_vfs_read_bytes=12288 "
            "dcfs_vfs_writes=2 dcfs_vfs_write_bytes=8192");
  EXPECT_THAT(io, IsEmpty());
}

// A shard's COST line says which shard it is of (gtest's own variables, which
// run-qemu.sh gives the guest), counted from 1 as the verdict is, so that the
// lines of one target's shards are not summed as one run's.
TEST(CostReportTest, ShardWordNamesTheShardOrIsEmpty) {
  EXPECT_EQ(CostShardWord("5", "0"), " shard=1/5");
  EXPECT_EQ(CostShardWord("5", "4"), " shard=5/5");
  EXPECT_EQ(CostShardWord("", ""), "");
  EXPECT_EQ(CostShardWord("0", "0"), "");
  EXPECT_EQ(CostShardWord("5", "5"), "");
  EXPECT_EQ(CostShardWord("x", "0"), "");
}

// What cost_report prints: the word of the guest's own GTEST variables.
TEST(CostReportTest, ShardWordFromEnvironmentReadsGtestsVariables) {
  ASSERT_EQ(setenv("GTEST_TOTAL_SHARDS", "5", 1), 0);
  ASSERT_EQ(setenv("GTEST_SHARD_INDEX", "2", 1), 0);
  EXPECT_EQ(CostShardWordFromEnvironment(), " shard=3/5");
  ASSERT_EQ(unsetenv("GTEST_TOTAL_SHARDS"), 0);
  ASSERT_EQ(unsetenv("GTEST_SHARD_INDEX"), 0);
  EXPECT_EQ(CostShardWordFromEnvironment(), "");
}

// The disk of a User-Mode Linux guest is ubd<letter>, not vd<letter>: its
// counters are counted like the others.
TEST(CostReportTest, CountsTheDisksOfEveryGuestKernel) {
  for (const char *name : {"vdb", "sda", "loop0", "ubdb"}) {
    EXPECT_TRUE(IsTestDisk(name)) << name;
  }
  for (const char *name : {"ram0", "nbd0", "dm-0", "sr0"}) {
    EXPECT_FALSE(IsTestDisk(name)) << name;
  }
}

// A test that names a disk and has no block device of it reads no counter: the
// disk fields print ?, never a measured-looking 0. The UML kernel builds the
// loop driver in, so /sys/block always lists loop0 to loop7, and a guest that
// found no ubdb must not be taken for one that did. A test with no disk has
// nothing to count, and 0 is right.
TEST(CostReportTest, UnknownDiskCountersPrintAQuestionMark) {
  const std::vector<std::string> only_loops = {
      "loop0", "loop1", "loop2", "loop3", "loop4", "loop5", "loop6", "loop7"};
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", only_loops, {}));
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", {}, {}));
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", {"loop0", "ubda", "vdc"}, {}));
  EXPECT_TRUE(DiskCountersKnown("vdb:ext4", {"loop0", "vda", "vdb"}, {}));
  EXPECT_TRUE(DiskCountersKnown("vdb:ext4", {"loop0", "loop1", "ubdb"}, {}));
  EXPECT_TRUE(DiskCountersKnown("sda:ext4", {"sda"}, {{"sda", 0}}));
  EXPECT_FALSE(DiskCountersKnown("sda:ext4", {"loop0", "vda"}, {}));
  // A declared sda whose disk is counted but has no LUN entry (its link did
  // not resolve) is unknown, not taken for the kernel's own sda.
  EXPECT_FALSE(DiskCountersKnown("sda:ext4", {"sda"}, {}));
  EXPECT_TRUE(DiskCountersKnown("", {}, {}));
  EXPECT_TRUE(DiskCountersKnown("", only_loops, {}));
  // The declared letter of a SCSI disk is its LUN, the kernel names the disk
  // in probe order: the one disk of a test that declares sdb is sda, whose
  // LUN is 1. A link that did not resolve names no LUN.
  EXPECT_TRUE(DiskCountersKnown("sdb:ext4", {"sda"}, {{"sda", 1}}));
  EXPECT_FALSE(DiskCountersKnown("sdb:ext4", {"sda"}, {{"sda", 0}}));
  EXPECT_FALSE(DiskCountersKnown("sdb:ext4", {"sda"}, {}));
  EXPECT_TRUE(
      DiskCountersKnown("sda:ext4", {"sda", "sdb"}, {{"sda", 1}, {"sdb", 0}}));
  EXPECT_THAT(ScsiLunOf("../../../0:0:0:2"), testing::Optional(2));
  EXPECT_THAT(ScsiLunOf("../../../0:0:0:x"), testing::Eq(std::nullopt));
  EXPECT_THAT(ScsiLunOf("device"), testing::Eq(std::nullopt));
  absl::flat_hash_map<std::string, uint64_t> io;
  EXPECT_EQ(FormatCostLine(7, std::nullopt, io, 0, std::nullopt),
            "COST cpu_us=7 reads=? writes=? sectors_read=? sectors_written=? "
            "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
            "dcfs_write_bytes=? dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
            "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
}

// The daemon's own counts, summed over the counters files of every daemon the
// guest started (dcfs/testonly/cost_counter.h writes one file per daemon), by
// the COST key a budget names. FORGET and BATCH_FORGET are left out: the kernel
// chooses how it groups them (6 or 8 of them in identical runs).
TEST(DaemonCountsTest, SumsTheCountersOfEveryDaemonAndLeavesTheForgetsOut) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumDaemonCounters(
          {"steps 10\ntransactions 3\ndurable_transactions 2\n"
           "backing_calls 7\ncache_durable_points 2\nrequest.LOOKUP 4\n"
           "request.FORGET 6\nrequest.BATCH_FORGET 1\n",
           "steps 5\ntransactions 1\ndurable_transactions 1\n"
           "backing_calls 1\ncache_durable_points 1\nrequest.LOOKUP 2\n"
           "request.READDIRPLUS 9\nrequest.FORGET 8\n"}));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_steps", 15),
                          testing::Pair("daemon_transactions", 4),
                          testing::Pair("daemon_durable_transactions", 3),
                          testing::Pair("daemon_cache_durable_points", 3),
                          testing::Pair("daemon_backing_calls", 8),
                          testing::Pair("daemon_requests_LOOKUP", 6),
                          testing::Pair("daemon_requests_READDIRPLUS", 9)));
}

TEST(DaemonCountsTest, ARequestCountOfAnyOtherKernelGroupingIsLeftOut) {
  ASSERT_OK_AND_ASSIGN(auto counts,
                       SumDaemonCounters({"steps 1\nrequest.FORGET 3\n"}));
  EXPECT_THAT(counts, testing::ElementsAre(testing::Pair("daemon_steps", 1)));
  ASSERT_OK_AND_ASSIGN(auto none, SumDaemonCounters({}));
  EXPECT_THAT(none, IsEmpty());
}

// The lines guests wait on (ended.<OP>, lookup_nodes) say when the daemon is
// quiet, not what it cost: COST-DAEMON keeps its keys.
TEST(DaemonCountsTest, TheLinesGuestsWaitOnAreNotACost) {
  ASSERT_OK_AND_ASSIGN(
      auto counts, SumDaemonCounters({"steps 2\nrequest.OPEN 3\nended.OPEN 3\n"
                                      "ended.RELEASE 0\nlookup_nodes 5\n"}));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_steps", 2),
                          testing::Pair("daemon_requests_OPEN", 3)));
  for (std::string_view invalid : {"ended. 3\n", "lookup_nodes\n"})
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
}

TEST(DaemonCountsTest, ACountersFileThatIsNotACountersFileFails) {
  for (std::string_view invalid :
       {"steps\n", "steps x\n", "unknown 3\n", "request. 3\n", "steps 1 2\n"})
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
}

// The VFS meter's per-file rows (guest/cost_lib.sh and cost_attribution_main's
// /tmp/cost-file-vfs), by the file's name: the daemon's read and write calls
// and bytes. Files of a file system with no block device (major 0: /proc, which
// the daemon reads and whose byte counts vary by a byte or two, /sys, and the
// guest's RAM: the counters file) are not the daemon's I/O of the test's disks
// and are left out.
TEST(DaemonCountsTest, SumsTheVfsRowsOfAFileByNameAndLeavesProcOut) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumVfsFiles(
          "vfs_reads=10 vfs_read_bytes=40960 vfs_writes=2 "
          "vfs_write_bytes=8192\n"
          "COST-FILE-VFS-READ file=254:16/12/0/dcfs.db bytes=8192 count=2\n"
          "COST-FILE-VFS-READ file=254:16/13/0/dcfs.db bytes=4096 count=1\n"
          "COST-FILE-VFS-WRITE file=254:16/12/0/dcfs.db-wal bytes=4120 "
          "count=1\n"
          "COST-FILE-VFS-READ file=0:23/4026531/0/status bytes=300 count=3\n"
          "COST-FILE-VFS-WRITE file=0:2/9/0/counters.0 bytes=70 count=2\n"));
  EXPECT_THAT(counts,
              testing::UnorderedElementsAre(
                  testing::Pair("daemon_vfs_read_calls.dcfs.db", 3),
                  testing::Pair("daemon_vfs_read_bytes.dcfs.db", 12288),
                  testing::Pair("daemon_vfs_write_calls.dcfs.db-wal", 1),
                  testing::Pair("daemon_vfs_write_bytes.dcfs.db-wal", 4120)));
}

TEST(DaemonCountsTest, ANameThatWouldBreakAKeyIsEscaped) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumVfsFiles("vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 "
                  "vfs_write_bytes=0\n"
                  "COST-FILE-VFS-READ file=254:16/12/0/a=b\\x20c bytes=1 "
                  "count=1\n"
                  "COST-FILE-VFS-READ file=254:16/13/0/<unknown> bytes=2 "
                  "count=1\n"));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_vfs_read_calls.a_b_x20c", 1),
                          testing::Pair("daemon_vfs_read_bytes.a_b_x20c", 1),
                          testing::Pair("daemon_vfs_read_calls._unknown_", 1),
                          testing::Pair("daemon_vfs_read_bytes._unknown_", 2)));
}

TEST(DaemonCountsTest, AMalformedVfsRowFails) {
  for (std::string_view invalid :
       {"vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/dcfs.db bytes=1 count=1\n",
        "vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/0/x bytes=z count=1\n",
        "vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/0/x bytes=1\n"})
    EXPECT_THAT(SumVfsFiles(std::string(invalid)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
}

// The report of the counters files never fails: a file that cannot be read as
// counters (a reader that caught the writer in the middle of a rewrite saw a
// line cut short) is one more line of the report, and the files that can be
// read are summed. A request that never came is no count.
TEST(DaemonCountsTest, AFileThatCannotBeReadIsReportedAndTheRestAreSummed) {
  EXPECT_EQ(DaemonCountsReport({{"daemon.1",
                                 "steps 10\n"
                                 "request.LOOKUP 4\n"
                                 "request.READDIR 0\n"},
                                {"daemon.2", "steps 5\nrequest.READDIR "},
                                {"daemon.3", "steps 1\n"}},
                               " shard=1/2"),
            "COST-DAEMON-FILES n=3\n"
            "COST-DAEMON daemon_requests_LOOKUP=4 daemon_steps=11 shard=1/2\n"
            "COST-DAEMON-UNREADABLE file=daemon.2");
}

TEST(DaemonCountsTest, NoFilesIsNoReportAndOnlyUnreadableFilesStillSayWhat) {
  EXPECT_EQ(DaemonCountsReport({}, ""), "");
  EXPECT_EQ(DaemonCountsReport({{"daemon.9", "steps"}}, ""),
            "COST-DAEMON-FILES n=1\n"
            "COST-DAEMON\n"
            "COST-DAEMON-UNREADABLE file=daemon.9");
}

// A daemon writes each new text to "<name>.tmp" and renames it over <name>;
// one killed in between leaves the temporary, whole or cut short, which would
// be counted twice or fail to parse. Here it is a directory, which cannot be
// read as a file at all: the report must not even try.
TEST(DaemonCountsTest, ADaemonsTemporaryFileIsNotRead) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      syscalls::mkdtemp(absl::StrCat(
          absl::StripSuffix(::testing::TempDir(), "/"), "/counters.XXXXXX")));
  const std::string text = "steps 3\n";
  ASSERT_THAT(testonly::WriteStringToFile(directory + "/daemon.1.1", text),
              IsOk());
  ASSERT_THAT(testonly::MakeDirectory(directory + "/daemon.1.1.tmp"), IsOk());
  EXPECT_THAT(
      ReadDaemonCountersFiles(directory),
      IsOkAndHolds(testing::ElementsAre(testing::Pair("daemon.1.1", text))));
  EXPECT_THAT(ReadDaemonCountersFiles(directory + "/none"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(DaemonCountsTest, FormatsTheCountsInKeyOrderOnOneLine) {
  EXPECT_EQ(
      FormatDaemonCounts({{"daemon_steps", 15}, {"daemon_backing_calls", 8}}),
      "COST-DAEMON daemon_backing_calls=8 daemon_steps=15");
}

}  // namespace
}  // namespace dcfs::cost
