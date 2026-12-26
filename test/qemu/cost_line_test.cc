// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_line.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::IsEmpty;

// Chosen: the CPU time and disk counters the COST lines print, distinct from
// one another so that each shows in its own field.
constexpr uint64_t kCpuMicros = 7;
constexpr uint64_t kSectorsRead = 3;
constexpr uint64_t kSectorsWritten = 4;
constexpr uint64_t kFlushes = 5;

// A report only reads io.stat sums: formatting must not insert the counters a
// cgroup lacks (an insertion rehashes the map and frees the slots of the
// references already passed on, a heap-use-after-free under ASan), and a
// counter the cgroup lacks reads 0.
TEST(CostReportTest, FormatCostLineReadsWithoutInserting) {
  absl::flat_hash_map<std::string, uint64_t> io;
  DiskCounts disks = {1, 2, kSectorsRead, kSectorsWritten, kFlushes};
  EXPECT_EQ(FormatCostLine(kCpuMicros, disks, io),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0");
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

// The word of the GTEST variables of an Environment given; the form without
// one, which cost_report calls, reads the process's own start environment
// (environment_probe_test).
TEST(CostReportTest, ShardWordFromEnvironmentReadsGtestsVariables) {
  // Chosen: the shard count and the index (zero-based) the environment names.
  constexpr std::string_view kShards = "5";
  constexpr std::string_view kIndex = "2";
  EXPECT_EQ(CostShardWordFromEnvironment(
                Environment({{"GTEST_TOTAL_SHARDS", std::string(kShards)},
                             {"GTEST_SHARD_INDEX", std::string(kIndex)}})),
            " shard=3/5");
  EXPECT_EQ(CostShardWordFromEnvironment(Environment()), "");
}

// The disk of a User-Mode Linux guest is ubd<letter>, not vd<letter>: its
// counters are counted like the others.
TEST(CostReportTest, CountsTheDisksOfEveryGuestKernel) {
  for (std::string_view name : {"vdb", "sda", "loop0", "ubdb"}) {
    EXPECT_TRUE(IsTestDisk(name)) << name;
  }
  for (std::string_view name : {"ram0", "nbd0", "dm-0", "sr0"}) {
    EXPECT_FALSE(IsTestDisk(name)) << name;
  }
}

// A test that names a disk and has no block device of it reads no counter: the
// disk fields print ?, never a measured-looking 0. The UML kernel builds the
// loop driver in, so /sys/block always lists loop0 to loop7, and a guest that
// found no ubdb must not be taken for one that did. A test with no disk has
// nothing to count, and 0 is right.
TEST(CostReportTest, UnknownDiskCountersPrintAQuestionMark) {
  std::vector<std::string> only_loops = {"loop0", "loop1", "loop2", "loop3",
                                         "loop4", "loop5", "loop6", "loop7"};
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
  EXPECT_EQ(FormatCostLine(kCpuMicros, std::nullopt, io),
            "COST cpu_us=7 reads=? writes=? sectors_read=? sectors_written=? "
            "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
            "dcfs_write_bytes=?");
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
  // Chosen: the sums of the two files' counters, as the files above give them.
  constexpr uint64_t kSteps = 15;
  constexpr uint64_t kTransactions = 4;
  constexpr uint64_t kDurableTransactions = 3;
  constexpr uint64_t kCachePoints = 3;
  constexpr uint64_t kBackingCalls = 8;
  constexpr uint64_t kLookups = 6;
  constexpr uint64_t kReaddirPlus = 9;
  EXPECT_THAT(
      counts,
      testing::UnorderedElementsAre(
          testing::Pair("daemon_steps", kSteps),
          testing::Pair("daemon_transactions", kTransactions),
          testing::Pair("daemon_durable_transactions", kDurableTransactions),
          testing::Pair("daemon_cache_durable_points", kCachePoints),
          testing::Pair("daemon_backing_calls", kBackingCalls),
          testing::Pair("daemon_requests_LOOKUP", kLookups),
          testing::Pair("daemon_requests_READDIRPLUS", kReaddirPlus)));
}

TEST(DaemonCountsTest, ARequestCountOfAnyOtherKernelGroupingIsLeftOut) {
  ASSERT_OK_AND_ASSIGN(auto counts,
                       SumDaemonCounters({"steps 1\nrequest.FORGET 3\n"}));
  EXPECT_THAT(counts, testing::ElementsAre(testing::Pair("daemon_steps", 1)));
  ASSERT_OK_AND_ASSIGN(auto none, SumDaemonCounters({}));
  EXPECT_THAT(none, IsEmpty());
}

// What the daemon asks of its files (io_counts.h) is summed under a key a
// COST-DAEMON row can name: the kind of file and the metric, dots to
// underscores, and a zero is a count.
TEST(DaemonCountsTest, TheDaemonsFileIoIsKeyedByKindAndMetric) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumDaemonCounters({"io.cache.read_bytes 4096\nio.backing.sync_calls 0\n",
                         "io.cache.read_bytes 8\n"}));
  EXPECT_THAT(counts, testing::ElementsAre(
                          testing::Pair("daemon_io_backing_sync_calls", 0),
                          testing::Pair("daemon_io_cache_read_bytes", 4104)));
}

// The lines guests wait on (ended.<OP>, lookup_nodes, root_lookups, work_left)
// say when the daemon is quiet, not what it cost: COST-DAEMON keeps its keys.
TEST(DaemonCountsTest, TheLinesGuestsWaitOnAreNotACost) {
  // Chosen: the OPEN requests the file counts.
  constexpr uint64_t kOpens = 3;
  ASSERT_OK_AND_ASSIGN(auto counts,
                       SumDaemonCounters({absl::StrCat(
                           "steps 2\nrequest.OPEN 3\nended.OPEN 3\n",
                           "ended.RELEASE 0\nok.OPEN 3\nlookup_nodes 5\n",
                           "root_lookups 1\nwork_left 1\n")}));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_steps", 2),
                          testing::Pair("daemon_requests_OPEN", kOpens)));
  for (std::string_view invalid :
       {"ended. 3\n", "lookup_nodes\n", "root_lookups\n", "ok. 3\n"}) {
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
  }
}

TEST(DaemonCountsTest, ACountersFileThatIsNotACountersFileFails) {
  for (std::string_view invalid :
       {"steps\n", "steps x\n", "unknown 3\n", "request. 3\n", "steps 1 2\n"}) {
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
  }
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

// A target that asks for the counters (`dcfs_counters=required`, BUILD) fails
// when there are none; any other guest has no such line.
TEST(DaemonCountsTest, RequiredCountersThatAreNotThereFailTheGuest) {
  EXPECT_EQ(MissingCountersVerdict("console=ttyS0 dcfs_counters=required", 0),
            "TEST dcfs-cost-counters FAIL (no daemon wrote a counters file)");
  EXPECT_EQ(MissingCountersVerdict("dcfs_counters=required", 2), "");
  EXPECT_EQ(MissingCountersVerdict("console=ttyS0", 0), "");
  EXPECT_EQ(MissingCountersVerdict("dcfs_counters=requiredx", 0), "");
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
  std::string text = "steps 3\n";
  ASSERT_THAT(WriteStringToFile(directory + "/daemon.1.1", text), IsOk());
  ASSERT_THAT(MakeDirectory(directory + "/daemon.1.1.tmp"), IsOk());
  EXPECT_THAT(
      ReadDaemonCountersFiles(directory),
      IsOkAndHolds(testing::ElementsAre(testing::Pair("daemon.1.1", text))));
  EXPECT_THAT(ReadDaemonCountersFiles(directory + "/none"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(DaemonCountsTest, FormatsTheCountsInKeyOrderOnOneLine) {
  // Chosen: the counts the line prints, in key order.
  constexpr uint64_t kSteps = 15;
  constexpr uint64_t kBackingCalls = 8;
  EXPECT_EQ(FormatDaemonCounts({{"daemon_steps", kSteps},
                                {"daemon_backing_calls", kBackingCalls}}),
            "COST-DAEMON daemon_backing_calls=8 daemon_steps=15");
}

}  // namespace
}  // namespace dcfs
