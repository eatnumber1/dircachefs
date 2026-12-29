// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Heavy SQLite filesystem test files through dcfs and natively on ext4, run
// nightly via //test/qemu:daily_manual_tests (F360, docs/ci.md).
// No proof, and none tried: crux-llvm and TLA+ cannot model SQLite 3.53.4
// exercising Linux FUSE, ext4, page cache, fcntl locks, WAL/-shm, crash
// recovery and mmap in a live kernel.
// Each file is drawn from test/qemu/guest/sqlite_groups.txt for heavy lock,
// mmap, WAL, ftruncate, savepoint, pager and crash-recovery coverage.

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

class SqliteNightlyGuestEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(PrepareSqliteGuest(), IsOk()); }
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new SqliteNightlyGuestEnvironment);

class SqliteNightlyFileTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SqliteNightlyFileTest, DcfsMatchesNative) {
  const std::string &file = GetParam().input;
  ASSERT_OK_AND_ASSIGN(SqliteComparison run, RunSqliteComparison(file));
  EXPECT_EQ(SqliteVerdictName(run.verdict), "same")
      << FormatSqliteComparisonFailure(file, run);
  EXPECT_THAT(ErrorLines(run.daemon_log), ::testing::IsEmpty())
      << file << ": dcfs logged an error; the daemon's log:\n"
      << run.daemon_log;
}

// Heavyweight ext4 nightly suite (32 files, 20 shards) from
// test/qemu/guest/sqlite_groups.txt: highest lock, mmap, WAL/-shm, ftruncate,
// savepoint, pager and crash-recovery syscall counts. Ordered for 20-shard
// round-robin balance so indices 12..19 (the 8 slowest files) run alone on
// their own shards while indices 0..11 pair with 20..31.
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SqliteNightlyFileTest,
    testing::Values(
        bedrock::NamedInput<std::string>{"Walsetlk", "walsetlk.test"},
        bedrock::NamedInput<std::string>{"Crash3", "crash3.test"},
        bedrock::NamedInput<std::string>{"Crash7", "crash7.test"},
        bedrock::NamedInput<std::string>{"Writecrash", "writecrash.test"},
        bedrock::NamedInput<std::string>{"Wal3", "wal3.test"},
        bedrock::NamedInput<std::string>{"Walprotocol", "walprotocol.test"},
        bedrock::NamedInput<std::string>{"EWalauto", "e_walauto.test"},
        bedrock::NamedInput<std::string>{"Pager2", "pager2.test"},
        bedrock::NamedInput<std::string>{"Walcrash4", "walcrash4.test"},
        bedrock::NamedInput<std::string>{"Walcrash2", "walcrash2.test"},
        bedrock::NamedInput<std::string>{"Incrvacuum2", "incrvacuum2.test"},
        bedrock::NamedInput<std::string>{"Shmlock", "shmlock.test"},
        bedrock::NamedInput<std::string>{"Savepoint6", "savepoint6.test"},
        bedrock::NamedInput<std::string>{"Crash9", "crash9.test"},
        bedrock::NamedInput<std::string>{"Crash", "crash.test"},
        bedrock::NamedInput<std::string>{"Savepoint4", "savepoint4.test"},
        bedrock::NamedInput<std::string>{"Mmap4", "mmap4.test"},
        bedrock::NamedInput<std::string>{"Wal5", "wal5.test"},
        bedrock::NamedInput<std::string>{"Wal", "wal.test"},
        bedrock::NamedInput<std::string>{"Walcrash", "walcrash.test"},
        bedrock::NamedInput<std::string>{"Quota", "quota.test"},
        bedrock::NamedInput<std::string>{"Autovacuum", "autovacuum.test"},
        bedrock::NamedInput<std::string>{"Wal64k", "wal64k.test"},
        bedrock::NamedInput<std::string>{"Wal4", "wal4.test"},
        bedrock::NamedInput<std::string>{"WalsetlkRecover",
                                         "walsetlk_recover.test"},
        bedrock::NamedInput<std::string>{"Incrvacuum", "incrvacuum.test"},
        bedrock::NamedInput<std::string>{"Syscall", "syscall.test"},
        bedrock::NamedInput<std::string>{"Crash8", "crash8.test"},
        bedrock::NamedInput<std::string>{"EWalckpt", "e_walckpt.test"},
        bedrock::NamedInput<std::string>{"Mmap2", "mmap2.test"},
        bedrock::NamedInput<std::string>{"Walro2", "walro2.test"},
        bedrock::NamedInput<std::string>{"Tkt1667", "tkt1667.test"}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
