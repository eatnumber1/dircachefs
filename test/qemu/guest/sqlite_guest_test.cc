// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SQLite's own test files through dcfs and natively on ext4
// (docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, F360).
// No proof, and none tried: crux-llvm and TLA+ cannot model SQLite 3.53.4
// running against Linux FUSE, ext4, page cache, fcntl locks and mmap in a
// live kernel.
// Presubmit runs 23 fast files covering locks, mmap, syncs, WAL/-shm, journal
// modes, recovery, symlinks and >2 GiB offsets (from guest/sqlite_groups.txt);
// heavier files run in sqlite_guest_nightly_test.

#include <optional>
#include <string>

#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/error_lines.h"
#include "test/qemu/guest/sqlite_guest_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::ErrorLines;

TEST(CmdlineValueTest, AbsentWordIsNoValueAndPresentWordHasOne) {
  // run_qemu --rootfs puts dcfs_rootfs=DEVICE on the command line.
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> absent,
                       SqliteCmdlineValue("dcfs_no_such_word"));
  EXPECT_EQ(absent, std::nullopt);
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> rootfs,
                       SqliteCmdlineValue("dcfs_rootfs"));
  EXPECT_THAT(rootfs, ::testing::Optional(::testing::StartsWith("/dev/")));
}

TEST(ErrorLinesTest, FindsOnlyTheErrorSeverityLines) {
  EXPECT_THAT(ErrorLines("I1118 10:00:00.000001 7 a.cc:1] started\n"
                         "E1118 10:00:00.000002 7 a.cc:2] boom\n"
                         "W1118 10:00:00.000003 7 a.cc:3] slow\n"
                         "E1118 10:00:00.000004 7 a.cc:4] bang\n"),
              ::testing::ElementsAre("E1118 10:00:00.000002 7 a.cc:2] boom",
                                     "E1118 10:00:00.000004 7 a.cc:4] bang"));
}

TEST(ErrorLinesTest, AContinuationLineThatStartsWithEIsNotAnError) {
  EXPECT_THAT(ErrorLines("I1118 10:00:00.000001 7 a.cc:1] started\n"
                         "Error: not a log prefix\n"
                         "E boom\n"
                         "E11 18 x\n"),
              ::testing::IsEmpty());
}

// The rootfs mount only has to exist before the first file runs; no test
// reads it (docs/rules/style/suite-wide-test-state.md).
class SqliteGuestEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(PrepareSqliteGuest(), IsOk()); }
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new SqliteGuestEnvironment);

void ExpectDcfsMatchesNative(const std::string &file) {
  ASSERT_OK_AND_ASSIGN(SqliteComparison run, RunSqliteComparison(file));
  EXPECT_EQ(SqliteVerdictName(run.verdict), "same")
      << FormatSqliteComparisonFailure(file, run);
  EXPECT_THAT(ErrorLines(run.daemon_log), ::testing::IsEmpty())
      << file << ": dcfs logged an error; the daemon's log:\n"
      << run.daemon_log;
}

class SqliteFileTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SqliteFileTest, DcfsMatchesNative) {
  ExpectDcfsMatchesNative(GetParam().input);
}

// First ext4 presubmit batch: the original 3 files plus 20 fast high-value
// files chosen from test/qemu/guest/sqlite_groups.txt for locks, mmap, syncs,
// WAL/-shm, journal recovery, symlinks and large (>2 GiB) offsets.
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SqliteFileTest,
    testing::Values(
        bedrock::NamedInput<std::string>{"Select1", "select1.test"},
        bedrock::NamedInput<std::string>{"Lock", "lock.test"},
        bedrock::NamedInput<std::string>{"Journal2", "journal2.test"},
        bedrock::NamedInput<std::string>{"Quota2", "quota2.test"},
        bedrock::NamedInput<std::string>{"Sync", "sync.test"},
        bedrock::NamedInput<std::string>{"Sync2", "sync2.test"},
        bedrock::NamedInput<std::string>{"Walbig", "walbig.test"},
        bedrock::NamedInput<std::string>{"Bigfile", "bigfile.test"},
        bedrock::NamedInput<std::string>{"Superlock", "superlock.test"},
        bedrock::NamedInput<std::string>{"Unixexcl", "unixexcl.test"},
        bedrock::NamedInput<std::string>{"Rowallock", "rowallock.test"},
        bedrock::NamedInput<std::string>{"Mmap1", "mmap1.test"},
        bedrock::NamedInput<std::string>{"Mmap3", "mmap3.test"},
        bedrock::NamedInput<std::string>{"Mmapwarm", "mmapwarm.test"},
        bedrock::NamedInput<std::string>{"Walmode", "walmode.test"},
        bedrock::NamedInput<std::string>{"Walpersist", "walpersist.test"},
        bedrock::NamedInput<std::string>{"Walbak", "walbak.test"},
        bedrock::NamedInput<std::string>{"Walcksum", "walcksum.test"},
        bedrock::NamedInput<std::string>{"Waloverwrite", "waloverwrite.test"},
        bedrock::NamedInput<std::string>{"Jrnlmode", "jrnlmode.test"},
        bedrock::NamedInput<std::string>{"Jrnlmode3", "jrnlmode3.test"},
        bedrock::NamedInput<std::string>{"Zerodamage", "zerodamage.test"},
        bedrock::NamedInput<std::string>{"Symlink", "symlink.test"}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
