// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Nightly SQLite filesystem tests through dcfs and natively on ext4, xfs and
// btrfs (//test/qemu:daily_manual_tests; F360, docs/ci.md).
// No proof, and none tried: crux-llvm and TLA+ cannot model SQLite 3.53.4
// exercising Linux FUSE, ext4/xfs/btrfs, locks, WAL/-shm, fallocate,
// ftruncate, crash recovery and mmap in a live kernel.
// One binary serves all three backings via statfs(2) on TestTmp().

#include <linux/magic.h>
#include <sys/statfs.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/error_lines.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/sqlite_guest_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::ErrorLines;

// Heavyweight ext4 nightly suite (52 files, 28 shards) from
// test/qemu/guest/sqlite_groups.txt. Ordered for 28-shard round-robin balance
// so indices 24..27 (the 4 slowest files: savepoint6, crash9, backup, crash)
// run alone on their own shards while indices 0..23 pair with 28..51.
constexpr std::array<std::string_view, 52> kExt4NightlyFiles = {
    "savepoint4.test",
    "corrupt.test",
    "trans2.test",
    "mmap4.test",
    "wal5.test",
    "wal.test",
    "avtrans.test",
    "walcrash.test",
    "tkt2686.test",
    "walsetlk.test",
    "memjournal2.test",
    "multiplex.test",
    "crash3.test",
    "trans.test",
    "walcrash4.test",
    "crash7.test",
    "walcrash2.test",
    "incrvacuum2.test",
    "shmlock.test",
    "writecrash.test",
    "temptable2.test",
    "wal3.test",
    "walprotocol.test",
    "walro2.test",
    "savepoint6.test",
    "crash9.test",
    "backup.test",
    "crash.test",
    "bigfile2.test",
    "shortread1.test",
    "chunksize.test",
    "walnoshm.test",
    "delete_db.test",
    "external_reader.test",
    "fallocate.test",
    "lock5.test",
    "quota.test",
    "mjournal.test",
    "autovacuum.test",
    "wal64k.test",
    "wal4.test",
    "pager2.test",
    "walsetlk_recover.test",
    "incrvacuum.test",
    "vacuummem.test",
    "syscall.test",
    "crash8.test",
    "e_walckpt.test",
    "mmap2.test",
    "e_walauto.test",
    "vacuum6.test",
    "tkt1667.test",
};

// XFS-specific subset (25 files, 4 shards) for XFS kernel and dcfs
// differences: speculative preallocation/fallocate/CHUNK_SIZE/sparse extents
// and ftruncate; 64-bit AG (st_dev, st_ino)/XfsGeneration/open-unlink;
// passthrough mmap+ftruncate; SyncScheme::kEachObjectAndAsk/fsync/st_blksize
// and directory unlink (see docs/testing.md). Balanced for 4 shards.
constexpr std::array<std::string_view, 25> kXfsNightlyFiles = {
    "mmap4.test",           "incrvacuum2.test", "multiplex.test",
    "vacuum6.test",         "quota2.test",      "mjournal.test",
    "walro2.test",          "walcrash4.test",   "shortread1.test",
    "mmap2.test",           "mmap1.test",       "shmlock.test",
    "bigfile2.test",        "wal64k.test",      "syscall.test",
    "fallocate.test",       "bigfile.test",     "lock5.test",
    "symlink.test",         "jrnlmode.test",    "walbig.test",
    "external_reader.test", "delete_db.test",   "walpersist.test",
    "chunksize.test",
};

// Btrfs-specific subset (28 files, 5 shards) for btrfs kernel and dcfs
// differences: CoW WAL overwrites/checkpoints and SyncScheme::kOneCommit;
// CoW fallocate/inline-extent promotion/sparse holes/ftruncate; 64-bit
// objectids/BTRFS_IOC_GET_SUBVOL_INFO/open-unlink; CoW passthrough
// mmap+ftruncate and directory unlink (see docs/testing.md). Balanced for 5
// shards.
constexpr std::array<std::string_view, 28> kBtrfsNightlyFiles = {
    "mmap4.test",        "vacuum6.test",         "wal.test",
    "e_walauto.test",    "multiplex.test",       "shortread1.test",
    "e_walckpt.test",    "walro2.test",          "incrvacuum2.test",
    "walcrash4.test",    "quota2.test",          "wal64k.test",
    "mmap2.test",        "mjournal.test",        "shmlock.test",
    "chunksize.test",    "fallocate.test",       "walbak.test",
    "mmap1.test",        "lock5.test",           "walbig.test",
    "bigfile.test",      "delete_db.test",       "jrnlmode.test",
    "waloverwrite.test", "external_reader.test", "walpersist.test",
    "symlink.test",
};

std::string CaseNameOf(std::string_view file) {
  std::string_view stem = absl::StripSuffix(file, ".test");
  std::string name;
  name.reserve(stem.size());
  bool upper = true;
  for (char c : stem) {
    if (c == '_') {
      upper = true;
      continue;
    }
    name.push_back(upper ? absl::ascii_toupper(static_cast<unsigned char>(c))
                         : c);
    upper = false;
  }
  return name;
}

absl::StatusOr<absl::Span<const std::string_view>> FilesForBacking() {
  ASSIGN_OR_RETURN(struct statfs st, syscalls::statfs(TestTmp()));
  switch (static_cast<uint64_t>(st.f_type)) {
    case EXT4_SUPER_MAGIC:
      return absl::MakeConstSpan(kExt4NightlyFiles);
    case XFS_SUPER_MAGIC:
      return absl::MakeConstSpan(kXfsNightlyFiles);
    case BTRFS_SUPER_MAGIC:
      return absl::MakeConstSpan(kBtrfsNightlyFiles);
    default:
      return bedrock::FailedPreconditionErrorBuilder()
             << "unexpected backing filesystem magic "
             << absl::StrFormat("0x%x", static_cast<uint64_t>(st.f_type))
             << " at " << TestTmp();
  }
}

std::vector<bedrock::NamedInput<std::string>> SqliteNightlyCases() {
  absl::StatusOr<absl::Span<const std::string_view>> files = FilesForBacking();
  if (!files.ok()) {
    // Return one sentinel case so gtest never passes silently with 0 tests;
    // SqliteNightlyGuestEnvironment::SetUp also fails with the exact status.
    return {{.name = "UnknownBacking",
             .input = absl::StrCat("backing: ", files.status())}};
  }
  // NamedInput::name is a string_view; keep the formatted names alive for the
  // process so CaseName() never reads a destroyed temporary.
  static const absl::NoDestructor<std::vector<std::string>> kNames([&files] {
    std::vector<std::string> names;
    names.reserve(files->size());
    for (std::string_view file : *files) {
      names.push_back(CaseNameOf(file));
    }
    return names;
  }());
  std::vector<bedrock::NamedInput<std::string>> cases;
  cases.reserve(files->size());
  for (size_t i = 0; i < files->size(); ++i) {
    cases.push_back({.name = (*kNames)[i], .input = std::string((*files)[i])});
  }
  return cases;
}

class SqliteNightlyGuestEnvironment : public ::testing::Environment {
 public:
  void SetUp() override {
    ASSERT_THAT(FilesForBacking(), IsOk());
    ASSERT_THAT(PrepareSqliteGuest(), IsOk());
  }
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

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, SqliteNightlyFileTest,
                         testing::ValuesIn(SqliteNightlyCases()),
                         bedrock::CaseName());

}  // namespace
}  // namespace dcfs
