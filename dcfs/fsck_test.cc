// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Step 15.5: the argument parsing, the status combination and the cache
// database checks of fsck.dcfs. The helper as a process (findmnt, the
// backing's fsck, fsck(8)'s statuses through systemd) is the guests'
// (test/qemu/guest/mount_dcfs_test.cc, mount_dcfs_systemd_test.cc).
#include "dcfs/fsck.h"

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_RDONLY)
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/check.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/cache_failure.h"
#include "dcfs/device_id.h"
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

extern "C" {
pid_t __real_fork();
pid_t __real_waitpid(pid_t pid, int *status, int options);
int __real_dup2(int oldfd, int newfd);
int __real_flock(int fd, int operation);
int __real_unlinkat(int dirfd, const char *path, int flags);
int __real_sqlite3_step(sqlite3_stmt *absl_nonnull stmt);
// pread(2) too: off_t has 64 bits.
ssize_t __real_pread64(int fd, void *absl_nonnull buf, size_t count,
                       off64_t offset);
void *absl_nullable __real_malloc(size_t size);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_fork) __wrap_fork;
decltype(__real_waitpid) __wrap_waitpid;
decltype(__real_dup2) __wrap_dup2;
decltype(__real_flock) __wrap_flock;
decltype(__real_unlinkat) __wrap_unlinkat;
decltype(__real_sqlite3_step) __wrap_sqlite3_step;
decltype(__real_pread64) __wrap_pread64;
decltype(__real_malloc) __wrap_malloc;
}

namespace {

// The error each call answers with once it is armed (0: the real call), and
// how many calls it fails.
struct Fault {
  int error = 0;
  int times = 0;
};
Fault g_fork;
Fault g_waitpid;
Fault g_dup2;
Fault g_flock;
Fault g_fsopen;
Fault g_unlinkat;
Fault g_pread;  // Of what HasTheUnread.
// How many such reads are answered before the first that g_pread fails.
int g_spared_reads = 0;
// The statement steps so far, and the first and last that fail with an SQLite
// code.
int g_steps = 0;
int g_first_failed = 0;
int g_last_failed = 0;
int g_step_code = SQLITE_OK;
// How many pages each integrity_check gets memory for in its first step, which
// walks the trees, before it gets none.
int g_pages_of_a_walk = std::numeric_limits<int>::max();
// Those left to the walk that runs, if one does.
std::optional<int> g_pages_left;
bool g_was_short_of_memory = false;
constexpr size_t kPageSize = 4096;
// The offset in a cache's file whose reads g_pread fails.
off64_t g_unread_offset = -1;

bool HasTheUnread(ssize_t count, off64_t offset) {
  return g_unread_offset >= offset && g_unread_offset < offset + count;
}

// Whether a statement of the text `sql` is SQLite's own, stepped inside another
// call, which takes its error from elsewhere (sqlite3.c, sqlite3_exec): one
// with no text, and its read of the schema (sqlite3InitOne).
bool IsSqlitesOwn(std::string_view sql) {
  return sql.empty() || sql.starts_with("SELECT*FROM");
}

bool Fails(Fault &fault) {
  if (fault.error == 0 || fault.times == 0) return false;
  --fault.times;
  errno = fault.error;
  return true;
}

}  // namespace

extern "C" {
pid_t __wrap_fork() {
  if (Fails(g_fork)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fork"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_fork();
}
pid_t __wrap_waitpid(pid_t pid, int *status, int options) {
  if (Fails(g_waitpid)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "waitpid"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_waitpid(pid, status, options);
}
int __wrap_dup2(int oldfd, int newfd) {
  if (Fails(g_dup2)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "dup2"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_dup2(oldfd, newfd);
}
int __wrap_flock(int fd, int operation) {
  if (Fails(g_flock)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "flock"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_flock(fd, operation);
}
int __wrap_unlinkat(int dirfd, const char *path, int flags) {
  if (Fails(g_unlinkat)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "unlinkat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_unlinkat(dirfd, path, flags);
}
int __wrap_sqlite3_step(sqlite3_stmt *absl_nonnull stmt) {
  std::string_view sql = absl::NullSafeStringView(sqlite3_sql(stmt));
  if (!IsSqlitesOwn(sql)) ++g_steps;
  if (!IsSqlitesOwn(sql) && g_steps >= g_first_failed &&
      g_steps <= g_last_failed) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_step"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    sqlite3_set_errmsg(sqlite3_db_handle(stmt), g_step_code,
                       absl::StrCat("injected into ", sql).c_str());
    return g_step_code;
  }
  if (sql == "PRAGMA integrity_check" && sqlite3_stmt_busy(stmt) == 0) {
    g_pages_left = g_pages_of_a_walk;
  }
  int code = __real_sqlite3_step(stmt);
  g_pages_left.reset();
  return code;
}
ssize_t __wrap_pread64(int fd, void *absl_nonnull buf, size_t count,
                       off64_t offset) {
  ssize_t got = __real_pread64(fd, buf, count, offset);
  if (HasTheUnread(got, offset) && g_spared_reads-- <= 0 && Fails(g_pread)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "pread64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return got;
}
void *absl_nullable __wrap_malloc(size_t size) {
  if (size >= kPageSize && g_pages_left.has_value() && --*g_pages_left < 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "malloc"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    g_was_short_of_memory = true;
    return nullptr;
  }
  return __real_malloc(size);
}
}

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<FileDescriptor> RealFsopen(std::string_view, unsigned int) asm(
    "__real__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<FileDescriptor>
WrapFsopen(std::string_view fsname, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<FileDescriptor> WrapFsopen(std::string_view fsname,
                                          unsigned int flags) {
  if (Fails(g_fsopen)) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
            "ar_traitsIcEEEEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(errno, "fsopen (failed by the test)");
  }
  return RealFsopen(fsname, flags);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

using Strings = std::vector<std::string>;

TEST(FsckNameTest, OnlyFsckDcfs) {
  EXPECT_TRUE(IsFsckHelperName("fsck.dcfs"));
  EXPECT_FALSE(IsFsckHelperName("fsck"));
  EXPECT_FALSE(IsFsckHelperName("fsck.ext4"));
  EXPECT_FALSE(IsFsckHelperName("mount.dcfs"));
}

// fsck(8) ors the statuses of its checkers.
TEST(CombineFsckStatusTest, BitsAreOred) {
  EXPECT_EQ(CombineFsckStatus(kFsckOk, kFsckOk), 0);
  EXPECT_EQ(CombineFsckStatus(kFsckOk, kFsckCorrected), 1);
  EXPECT_EQ(CombineFsckStatus(kFsckCorrected, kFsckUncorrected), 5);
  EXPECT_EQ(
      CombineFsckStatus(kFsckUncorrected | kFsckOperational, kFsckCorrected),
      13);
  EXPECT_EQ(CombineFsckStatus(kFsckReboot, kFsckUsage), 18);
  EXPECT_EQ(kFsckCorrected, 1);
  EXPECT_EQ(kFsckReboot, 2);
  EXPECT_EQ(kFsckUncorrected, 4);
  EXPECT_EQ(kFsckOperational, 8);
  EXPECT_EQ(kFsckUsage, 16);
}

TEST(ParseFsckArgsTest, DeviceAlone) {
  ASSERT_OK_AND_ASSIGN(FsckArgs args, ParseFsckArgs(Strings{"/dev/vda"}));
  EXPECT_EQ(args.device, "/dev/vda");
  EXPECT_EQ(args.mode, FsckMode::kReport);  // nobody to ask: report
  EXPECT_TRUE(args.backing_flags.empty());
  EXPECT_FALSE(args.options.has_value());
}

TEST(ParseFsckArgsTest, ModeFlagsAndPassThrough) {
  for (const char *repair : {"-a", "-p", "-y"}) {
    ASSERT_OK_AND_ASSIGN(FsckArgs args,
                         ParseFsckArgs(Strings{repair, "-f", "/dev/vda"}));
    EXPECT_EQ(args.mode, FsckMode::kRepair) << repair;
    EXPECT_EQ(args.backing_flags, (Strings{repair, "-f"}));
  }
  ASSERT_OK_AND_ASSIGN(FsckArgs report,
                       ParseFsckArgs(Strings{"-n", "/dev/vda"}));
  EXPECT_EQ(report.mode, FsckMode::kReport);
  EXPECT_EQ(report.backing_flags, (Strings{"-n"}));
  // The last mode flag wins, as in e2fsck... except that -n beats a repair:
  // fsck(8) never changes what it was told not to.
  ASSERT_OK_AND_ASSIGN(FsckArgs both,
                       ParseFsckArgs(Strings{"-y", "-n", "/dev/vda"}));
  EXPECT_EQ(both.mode, FsckMode::kReport);
}

TEST(ParseFsckArgsTest, ProgressDescriptorAndUnknownFlagsGoToTheBacking) {
  ASSERT_OK_AND_ASSIGN(FsckArgs args,
                       ParseFsckArgs(Strings{"-a", "-C3", "-T", "/dev/vda"}));
  EXPECT_EQ(args.backing_flags, (Strings{"-a", "-C3", "-T"}));
  EXPECT_EQ(args.device, "/dev/vda");
}

TEST(ParseFsckArgsTest, WithSource) {
  ASSERT_OK_AND_ASSIGN(FsckArgs args, ParseFsckArgs(Strings{"/srv/x"}));
  EXPECT_FALSE(args.with_source);
  for (const Strings &words :
       {Strings{"--with-source", "/srv/x"},
        Strings{"-n", "--with-source", "/srv/x"},
        Strings{"-y", "-n", "--with-source", "/srv/x"}}) {
    ASSERT_OK_AND_ASSIGN(args, ParseFsckArgs(words));
    EXPECT_TRUE(args.with_source);
    EXPECT_EQ(args.mode, FsckMode::kReport);
    EXPECT_THAT(args.backing_flags, Not(Contains("--with-source")));
  }
  ASSERT_OK_AND_ASSIGN(args,
                       ParseFsckArgs(Strings{"-y", "--with-source", "/srv/x"}));
  EXPECT_EQ(args.mode, FsckMode::kRepair);
  // A boot gives these.
  for (const std::string &automatic : Strings{"-a", "-p"}) {
    EXPECT_THAT(
        ParseFsckArgs(Strings{automatic, "-y", "--with-source", "/srv/x"}),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("--with-source repairs with -y")));
  }
}

TEST(ParseFsckArgsTest, OptionsAndVersion) {
  ASSERT_OK_AND_ASSIGN(
      FsckArgs args, ParseFsckArgs(Strings{"-o", "cache_db=/c.db", "/srv/x"}));
  EXPECT_EQ(args.options, "cache_db=/c.db");
  EXPECT_TRUE(args.backing_flags.empty());  // -o is ours, not the backing's
  ASSERT_OK_AND_ASSIGN(FsckArgs version, ParseFsckArgs(Strings{"-V"}));
  EXPECT_TRUE(version.version);
}

TEST(ParseFsckArgsTest, UsageErrors) {
  EXPECT_THAT(
      ParseFsckArgs(Strings{}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("device")));
  EXPECT_THAT(ParseFsckArgs(Strings{"-a"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseFsckArgs(Strings{"/dev/a", "/dev/b"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("one device")));
  EXPECT_THAT(ParseFsckArgs(Strings{"/dev/a", "-o"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("-o")));
}

// --- the cache database ------------------------------------------------------

std::string TestFile(const std::string &name) {
  const char *tmp = std::getenv("TEST_TMPDIR");
  std::string path = absl::StrCat(tmp != nullptr ? tmp : "/tmp", "/", name);
  for (const char *suffix : {"", "-wal", "-shm"}) {
    (void)BackingUnlinkat(DirFd::kCwd, path + suffix, 0);
  }
  return path;
}

bool Exists(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path).ok();
}

RootIdentity TestRoot() {
  constexpr uint8_t kAnyByte = 0xAB;
  SourceIdentity id;
  id.uuid.fill(kAnyByte);
  return RootIdentity{
      .source = id, .backing_ino = 2, .backing_gen = 0, .btime = std::nullopt};
}

// A cache database as dcfs leaves it, closed (checkpointed): `sql` runs on it
// first (foreign keys off, so that it can write what dcfs never would).
std::string MakeCache(const std::string &name, const std::string &sql = "") {
  std::string path = TestFile(name);
  absl::StatusOr<sqlite3::Connection> db =
      sqlite3::ConnectionFactory{.path = path}.Open();
  CHECK_OK(db.status());
  CHECK_OK(Migrate(*db, TestRoot()));
  if (!sql.empty()) {
    CHECK_OK(db->Exec("PRAGMA foreign_keys=OFF"));
    CHECK_OK(db->ExecScript(sql));
  }
  CHECK_OK(db->Checkpoint());
  CHECK_OK(db->Close());
  return path;
}

std::string Joined(const CacheReport &report) {
  return absl::StrJoin(report.lines, "\n");
}

// Reports `path` with -n, then rebuilds it with -y: what the user sees of a
// database that is corrupt in the way `sql` made it.
void ExpectCorruptThenRebuilt(const std::string &path,
                              const std::string &finding) {
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr(finding));
  EXPECT_TRUE(Exists(path));
  report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_FALSE(Exists(path));
}

TEST(CheckCacheDatabaseTest, NoFileIsNothingToCheck) {
  const std::string path = TestFile("fsck_none.db");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOk);
  EXPECT_THAT(Joined(report), HasSubstr("no cache database"));
  EXPECT_FALSE(Exists(path)) << "checking creates nothing";
}

TEST(CheckCacheDatabaseTest, AnEmptyFileIsNoCacheYet) {
  std::string path = TestFile("fsck_empty.db");
  ASSERT_THAT(WriteStringToFile(path, ""), IsOk());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("is empty"));
    EXPECT_TRUE(Exists(path));
  }
}

TEST(CheckCacheDatabaseTest, AHealthyCacheIsLeftAlone) {
  const std::string path = MakeCache("fsck_ok.db");
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_TRUE(Exists(path));
  }
}

// The notes on dirty entries are for a cache that has some.
TEST(CheckCacheDatabaseTest, WithNoDirtyEntriesNoneAreNoted) {
  for (std::string_view clean : {"0", "1"}) {
    std::string path = MakeCache(
        absl::StrCat("fsck_no_dirty_", clean, ".db"),
        absl::StrCat("UPDATE cache_state SET clean_shutdown = ", clean, ";"));
    CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_THAT(Joined(report), Not(HasSubstr("dirty entries")));
  }
}

TEST(CheckCacheDatabaseTest, NotADatabaseIsReportedThenRebuilt) {
  const std::string path = TestFile("fsck_garbage.db");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT, 0600));
    const std::string junk(8192, 'x');
    ASSERT_THAT(BackingWrite(fd, junk.data(), junk.size()), IsOk());
  }
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
  EXPECT_THAT(Joined(report),
              HasSubstr("; first unmount every dcfs mount of this source "
                        "(without -l), or reboot, then fsck -y"));
  EXPECT_TRUE(Exists(path));
  report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("cold"));
  EXPECT_FALSE(Exists(path));
}

// The pages after the first (the tables') overwritten: integrity_check (or the
// first read of the page) says so.
TEST(CheckCacheDatabaseTest, AFailedIntegrityCheckIsReportedThenRebuilt) {
  const std::string path = MakeCache("fsck_corrupt.db");
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::kCwd, path, O_RDWR));
    const std::string junk(16384, '\xff');
    ASSERT_THAT(BackingPwrite(fd, junk.data(), junk.size(), 4096), IsOk());
  }
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
  EXPECT_TRUE(Exists(path));
  report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_FALSE(Exists(path));
}

TEST(CheckCacheDatabaseTest, ADatabaseADaemonHoldsIsReportedNotWaitedFor) {
  const std::string path = MakeCache("fsck_held.db");
  // The daemon's instance lock (dcfs/instance_lock.h).
  ASSERT_OK_AND_ASSIGN(FileDescriptor opened,
                       BackingOpenat(DirFd::kCwd, path, O_RDWR));
  ASSERT_OK_AND_ASSIGN(std::optional<InstanceLock> holder,
                       InstanceLock::TryAcquire(std::move(opened)));
  ASSERT_TRUE(holder.has_value());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("in use by a running dcfs"));
    EXPECT_TRUE(Exists(path)) << "a held database is never deleted";
  }
}

// What a removal leaves until a sync point: the object's inode row is gone, its
// dirty row is not (schema.sql, dirty).
TEST(CheckCacheDatabaseTest, ADirtyRowMayOutliveItsInode) {
  std::string path =
      MakeCache("fsck_dirty_missing.db",
                "INSERT INTO dirty (inode, seq) VALUES (9999, 1);");
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("stopped cleanly with 1 dirty"));
    EXPECT_TRUE(Exists(path));
  }
}

struct CorruptCache {
  std::string_view name;
  std::string file;
  std::string statements;
  std::string message;
};

class CorruptCacheTest : public testing::TestWithParam<CorruptCache> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CorruptCacheTest, IsNamedThenRebuilt) {
  ExpectCorruptThenRebuilt(MakeCache(GetParam().file, GetParam().statements),
                           GetParam().message);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CorruptCacheTest,
    testing::Values(
        // Every damaged row is as corrupt: three are named.
        CorruptCache{"ThreeDamagedRowsAreNamed", "fsck_dirty_many.db",
                     "PRAGMA ignore_check_constraints = ON;"
                     "INSERT INTO dirty (inode, seq, carried) "
                     "VALUES (91, 1, 2), (92, 1, 2), (93, 1, 2), (94, 1, 2);",
                     "never writes: dirty.carried of row 91 is 2, "
                     "dirty.carried of row 92 is "
                     "2, dirty.carried of row 93 is 2)"},
        // A flag's column that is lost: found although no other check reads it.
        CorruptCache{"ALostFlagColumnMeansUnreadableFlags",
                     "fsck_no_xattrs_flag.db",
                     "ALTER TABLE inodes DROP COLUMN xattrs_complete;",
                     "flags unreadable"},
        // An index dropped from the schema without its pages (what a
        // half-applied migration or a tool that edits sqlite_master leaves):
        // integrity_check lists the pages nothing uses, and does not fail
        // (AFailedIntegrityCheckIsReportedThenRebuilt has garbage in the
        // pages).
        CorruptCache{"PagesNothingUsesAreCorrupt", "fsck_orphans.db",
                     "PRAGMA writable_schema=ON;"
                     "DELETE FROM sqlite_master WHERE name = 'dentries_inode';",
                     "integrity_check found: "},
        CorruptCache{"NoCacheStateRowMeansNoReadableSchemaVersion",
                     "fsck_no_state.db", "DELETE FROM cache_state;",
                     "no readable schema version"},
        CorruptCache{"ALostDirtyTableMeansAnUnreadableDirtySet",
                     "fsck_no_dirty.db", "DROP TABLE dirty;",
                     "dirty set unreadable"},
        CorruptCache{"ALostHeldTableMeansUnreadableHeldFiles",
                     "fsck_no_held.db", "DROP TABLE held_inodes;",
                     "held files unreadable"},
        CorruptCache{"ALostCleanFlagIsUnreadable", "fsck_no_flag.db",
                     "ALTER TABLE cache_state DROP COLUMN clean_shutdown;",
                     "clean-shutdown flag is unreadable"},
        // What a start refuses as damaged (migrate.cc, CheckStoredValues), fsck
        // does not call clean: the one record of which filesystem the rows are
        // of.
        CorruptCache{"AMalformedSourceIdentityIsCorrupt", "fsck_no_identity.db",
                     "UPDATE cache_state SET source_identity = x'00';",
                     "the source's identity is unreadable"},
        // A record of the earlier mounts that is damaged itself says nothing.
        CorruptCache{"ADamagedRecordOfEarlierMountsKeepsNoCache",
                     "fsck_damaged_mounts.db",
                     "UPDATE inodes SET xattrs_complete = 2;"
                     "PRAGMA ignore_check_constraints = ON;"
                     "INSERT INTO held_mounts (connection) VALUES (-1);",
                     "inodes.xattrs_complete of row 1 is 2"}),
    bedrock::CaseName());

// FinishRun marks a clean shutdown only with no file held open for writing
// (a held_inodes row with a mutation's row).
TEST(CheckCacheDatabaseTest, CleanShutdownWithAWritersRowIsInconsistent) {
  const std::string path =
      MakeCache("fsck_clean_writer.db",
                "INSERT INTO dirty (inode, seq) VALUES (1, 1);"
                "INSERT INTO held_inodes (inode, copied) VALUES (1, 0);"
                "UPDATE cache_state SET clean_shutdown = 1;");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("clean shutdown"));
  report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_FALSE(Exists(path));
}

// The stop makes no sync, so a clean stop may leave dirty rows: the next
// start carries or recovers them, so it is not an error.
TEST(CheckCacheDatabaseTest, ACleanStopsDirtySetIsConsistent) {
  std::string path = MakeCache("fsck_clean_dirty.db",
                               "INSERT INTO dirty (inode, seq) VALUES (1, 1);"
                               "UPDATE cache_state SET clean_shutdown = 1;");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOk) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("stopped cleanly with 1 dirty"));
  EXPECT_TRUE(Exists(path));
}

// What a crash leaves: unclean, with rows for inodes that exist. The next
// start recovers it by itself, so it is not an error.
TEST(CheckCacheDatabaseTest, ACrashedRunsDirtySetIsRecoverable) {
  const std::string path =
      MakeCache("fsck_crashed.db",
                "INSERT INTO dirty (inode, seq) VALUES (1, 1);"
                "UPDATE cache_state SET clean_shutdown = 0;");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOk) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("recovers"));
  EXPECT_TRUE(Exists(path));
}

// A flag that is neither 0 nor 1 is damage, found in each column that holds
// one and named with its row. (SQLite's integrity_check does not find it, not
// even where the schema has a CHECK: fsck.cc, Inspect.)
TEST(CheckCacheDatabaseTest, AFlagThatIsNeither0Nor1IsCorrupt) {
  struct Case {
    std::string_view sql;
    std::string_view finding;
  };
  for (const Case &c : {
           Case{.sql = "INSERT INTO dirty (inode, seq, carried) "
                       "VALUES (1, 1, 2)",
                .finding = "dirty.carried of row 1 is 2"},
           Case{.sql = "INSERT INTO dirty (inode, seq, reason) "
                       "VALUES (1, 1, 'bogus')",
                .finding = "dirty.reason of row 1 is bogus"},
           Case{.sql = "INSERT INTO dirty (inode, seq, needs) "
                       "VALUES (1, 1, 4)",
                .finding = "dirty.needs of row 1 is 4"},
           Case{.sql = "INSERT INTO held_inodes (inode, copied) VALUES (1, 2)",
                .finding = "held_inodes.copied of row 1 is 2"},
           Case{.sql = "INSERT INTO held_inodes (inode, copied, written) "
                       "VALUES (1, 0, 2)",
                .finding = "held_inodes.written of row 1 is 2"},
           Case{.sql = "INSERT INTO xattrs (inode, name, state, recorded) "
                       "VALUES (1, x'61', 'unknown', 2)",
                .finding = "xattrs.recorded of row 1 is 2"},
           Case{.sql = "UPDATE inodes SET attrs_valid = 4294967296",
                .finding = "inodes.attrs_valid of row 1 is 4294967296"},
           Case{.sql = "UPDATE inodes SET xattrs_complete = -1",
                .finding = "inodes.xattrs_complete of row 1 is -1"},
           Case{.sql = "UPDATE directories SET children_complete = 2",
                .finding = "directories.children_complete of row 1 is 2"},
           Case{.sql = "UPDATE cache_state SET clean_shutdown = 2",
                .finding = "cache_state.clean_shutdown of row 1 is 2"},
           Case{.sql = "UPDATE cache_state SET sync_owed = 2",
                .finding = "cache_state.sync_owed of row 1 is 2"},
       }) {
    SCOPED_TRACE(c.sql);
    ExpectCorruptThenRebuilt(
        MakeCache(
            "fsck_flag.db",
            absl::StrCat("PRAGMA ignore_check_constraints = ON; ", c.sql)),
        absl::StrCat("holds a flag dcfs never writes: ", c.finding));
  }
}

TEST(CheckCacheDatabaseTest, ANewerSchemaIsNeverDeleted) {
  const std::string path = MakeCache(
      "fsck_newer.db", absl::StrCat("UPDATE cache_state SET schema_version = ",
                                    kSchemaVersion + 1, ";"));
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("newer"));
    EXPECT_THAT(
        Joined(report),
        HasSubstr("first unmount every dcfs mount of this source "
                  "(without -l), or reboot, then delete the database "));
    EXPECT_TRUE(Exists(path));
  }
}

// The next mount starts a cache of a schema before the first kept one cold
// whatever it holds, so nothing in it is damage, or for -y to delete: here a
// table that its schema did not have yet (held_inodes came with 12).
TEST(CheckCacheDatabaseTest, AnOlderSchemaIsLeftToTheNextMount) {
  const std::string path =
      MakeCache("fsck_older.db",
                "UPDATE cache_state SET schema_version = 11;"
                "DROP TABLE held_inodes;");
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_THAT(Joined(report),
                HasSubstr(absl::StrCat(
                    "has schema version 11, older than this dcfs's ",
                    kSchemaVersion, ": the next mount starts it cold")));
    EXPECT_TRUE(Exists(path));
  }
}

// No dcfs wrote a version below 1, and the next mount refuses it: it is no
// older schema, which that mount would start cold, but damage.
TEST(CheckCacheDatabaseTest, AVersionNoDcfsWroteIsCorrupt) {
  for (int64_t version : {int64_t{0}, int64_t{-1}}) {
    std::string path = MakeCache(
        "fsck_no_version.db",
        absl::StrCat("UPDATE cache_state SET schema_version = ", version, ";"));
    ExpectCorruptThenRebuilt(path,
                             absl::StrCat("holds schema version ", version,
                                          ", which dcfs never writes"));
  }
}

// A crash while a database is made leaves a rollback journal, which SQLite
// would play back into it. A check changes neither, and judges nothing.
TEST(CheckCacheDatabaseTest, ARollbackJournalIsNotPlayedBack) {
  std::string path = TestFile("fsck_journal.db");
  std::vector<std::string> crashed;  // The database and its journal, midway.
  {
    // Not in WAL mode, as a new database at first; one page of cache, so that
    // the change is in the file before its commit.
    ::sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    absl::Cleanup close = [db] { sqlite3_close(db); };
    ASSERT_EQ(sqlite3_exec(db,
                           "PRAGMA cache_size=1; CREATE TABLE t (x);"
                           "INSERT INTO t VALUES (zeroblob(100000)); BEGIN;"
                           "UPDATE t SET x = randomblob(100000);",
                           nullptr, nullptr, nullptr),
              SQLITE_OK);
    ASSERT_EQ(sqlite3_db_cacheflush(db), SQLITE_OK);
    for (std::string_view suffix : {"", "-journal"}) {
      ASSERT_OK_AND_ASSIGN(crashed.emplace_back(),
                           ReadFileToString(absl::StrCat(path, suffix)));
    }
  }
  ASSERT_THAT(WriteStringToFile(path, crashed[0]), IsOk());
  ASSERT_THAT(WriteStringToFile(path + "-journal", crashed[1]), IsOk());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("could not be checked"));
    ASSERT_OK_AND_ASSIGN(std::string database, ReadFileToString(path));
    ASSERT_OK_AND_ASSIGN(std::string journal,
                         ReadFileToString(path + "-journal"));
    // (Not a matcher: it would print the files.)
    EXPECT_TRUE(database == crashed[0]);
    EXPECT_TRUE(journal == crashed[1]);
  }
}

// Whether a rollback journal is beside a database whose name leaves no room for
// the journal's cannot be asked, so nothing is judged.
TEST(CheckCacheDatabaseTest, ANameTooLongForAJournalIsNotChecked) {
  constexpr size_t kRoomForTheLog = 251;  // NAME_MAX less that of "-wal"
  std::string made = MakeCache("fsck_long_name.db");
  std::string path = TestFile(std::string(kRoomForTheLog, 'n'));
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, made, DirFd::kCwd, path, 0),
              IsOk());
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("File name too long"));
}

// A cache whose filesystem is read-only, as at a boot, after a clean stop and
// after a crash: it could not be locked, so it is not looked at, and stays.
TEST(CheckCacheDatabaseTest, ACacheOnAReadOnlyFilesystemIsNotChecked) {
  std::string dir = TestFile("fsck_read_only");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, dir, 0700), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", dir, "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup unmount = [&dir] {
    EXPECT_THAT(BackingUmount2(dir, 0), IsOk());
  };
  std::string clean = MakeCache("fsck_read_only/clean.db");
  std::string crashed = MakeCache("fsck_read_only/crashed.db");
  {
    sqlite3::ConnectionFactory factory = {.path = crashed, .only_user = true};
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, factory.Open());
    ASSERT_THAT(db.Exec("UPDATE cache_state SET mount_id = 7"), IsOk());
    ASSERT_THAT(db.LeaveWalAsFound(), IsOk());
    ASSERT_THAT(db.Close(), IsOk());
  }
  ASSERT_TRUE(Exists(crashed + "-wal"));
  ASSERT_THAT(
      BackingMount(nullptr, dir, nullptr, MS_REMOUNT | MS_RDONLY, nullptr),
      IsOk());
  for (const std::string &path : {clean, crashed}) {
    for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
      CacheReport report = CheckCacheDatabase(path, mode);
      EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
      EXPECT_THAT(Joined(report), HasSubstr("cannot open the cache database"));
      EXPECT_THAT(Joined(report), HasSubstr("Read-only file system"));
      EXPECT_TRUE(Exists(path));
    }
  }
}

TEST(CheckCacheDatabaseTest, ARebuildRemovesTheFilesBesideTheDatabaseToo) {
  const std::string path = TestFile("fsck_companions.db");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT, 0600));
    ASSERT_THAT(BackingWrite(fd, "not sqlite", 10), IsOk());
    for (const char *suffix : {"-wal", "-shm", "-recorded"}) {
      ASSERT_THAT(
          BackingOpenat(DirFd::kCwd, path + suffix, O_WRONLY | O_CREAT, 0600),
          IsOk());
    }
  }
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  for (const char *suffix : {"", "-wal", "-shm", "-recorded"}) {
    EXPECT_FALSE(Exists(path + suffix)) << suffix;
  }
}

// Someone holds the database in a way flock does not show (a process that
// is not a dcfs daemon, with the exclusive lock of WAL mode): reported, not
// waited for and not touched.
TEST(CheckCacheDatabaseTest, ADatabaseSQLiteHasLockedIsReportedNotTouched) {
  const std::string path = MakeCache("fsck_sqlite_locked.db");
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection holder,
                       sqlite3::ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(holder.Exec("PRAGMA locking_mode=EXCLUSIVE"), IsOk());
  ASSERT_THAT(holder.Exec("UPDATE cache_state SET boot_id = 'held'"), IsOk());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("is locked: database is locked"));
    EXPECT_THAT(Joined(report), Not(HasSubstr("UNAVAILABLE")));
    EXPECT_TRUE(Exists(path)) << "a locked database is never deleted";
  }
}

// The codes that say nothing of what the database holds, and those that do.
constexpr int kNoDamageCodes[] = {
    SQLITE_BUSY,     SQLITE_LOCKED,        SQLITE_NOMEM,
    SQLITE_READONLY, SQLITE_IOERR_READ,    SQLITE_FULL,
    SQLITE_CANTOPEN, SQLITE_PROTOCOL,      SQLITE_INTERRUPT,
    SQLITE_INTERNAL, SQLITE_IOERR_NOMEM,   SQLITE_BUSY_RECOVERY,
    SQLITE_PERM,     SQLITE_IOERR_SHMOPEN, SQLITE_READONLY_CANTINIT,
};
constexpr int kPrimaryCodeBits = 0xFF;
constexpr int kDamageCodes[] = {SQLITE_CORRUPT, SQLITE_NOTADB, SQLITE_ERROR};

// A check of `path` whose statement step number `step` fails with `code`, and
// if `on` every one after it; nullopt if it makes no so many.
std::optional<CacheReport> CheckWithAFailedStep(const std::string &path,
                                                FsckMode mode, int step,
                                                int code, bool on = false) {
  constexpr int kPast = 1000000;  // More than any check makes.
  g_steps = 0;
  g_first_failed = step;
  g_last_failed = on ? kPast : step;
  g_step_code = code;
  CacheReport report = CheckCacheDatabase(path, mode);
  g_first_failed = kPast;
  g_last_failed = 0;
  if (g_steps < step) return std::nullopt;
  return report;
}

// The steps of fsck's open of the database (fsck.cc, OpenToLook).
int StepsOfAnOpen(const std::string &path) {
  g_steps = 0;
  sqlite3::ConnectionFactory look = {
      .path = path, .flags = SQLITE_OPEN_READWRITE, .only_look = true};
  absl::StatusOr<sqlite3::Connection> db = look.Open();
  EXPECT_THAT(db, IsOk());
  if (db.ok()) {
    EXPECT_THAT(db->Exec("PRAGMA ignore_check_constraints=ON"), IsOk());
  }
  return g_steps;
}

// A healthy cache of which a look fails, whichever it is, at the open or after
// it: only a code that says so means damage.
TEST(CheckCacheDatabaseTest, AFailedLookIsNoDamage) {
  std::string path = MakeCache("fsck_unread.db");
  int steps_of_an_open = StepsOfAnOpen(path);
  for (int code : kNoDamageCodes) {
    int primary = code & kPrimaryCodeBits;
    bool locked = primary == SQLITE_BUSY || primary == SQLITE_LOCKED;
    int step = 1;
    for (;; ++step) {
      SCOPED_TRACE(absl::StrCat(sqlite3_errstr(code), ", step ", step));
      std::optional<CacheReport> report =
          CheckWithAFailedStep(path, FsckMode::kRepair, step, code);
      if (!report.has_value()) break;
      EXPECT_EQ(report->status, kFsckOperational) << Joined(*report);
      EXPECT_THAT(Joined(*report), HasSubstr("injected"));
      EXPECT_THAT(Joined(*report), Not(HasSubstr("corrupt")));
      EXPECT_EQ(absl::StrContains(Joined(*report), "is locked"), locked);
      // What to do, unless whoever has it locked will be done.
      EXPECT_NE(absl::StrContains(Joined(*report), "delete the database"),
                locked);
      ASSERT_TRUE(Exists(path)) << "a healthy cache deleted";
    }
    EXPECT_GT(step, steps_of_an_open + 1);
  }
}

TEST(CheckCacheDatabaseTest, ALookThatSaysDamageIsDamage) {
  int steps_of_an_open = StepsOfAnOpen(MakeCache("fsck_said.db"));
  for (int code : kDamageCodes) {
    int step = 1;
    for (;; ++step) {
      SCOPED_TRACE(absl::StrCat(sqlite3_errstr(code), ", from step ", step));
      std::string path = MakeCache("fsck_said.db");
      std::optional<CacheReport> report = CheckWithAFailedStep(
          path, FsckMode::kRepair, step, code, /*on=*/true);
      if (!report.has_value()) break;
      EXPECT_EQ(report->status, kFsckCorrected) << Joined(*report);
      EXPECT_FALSE(Exists(path));
    }
    EXPECT_GT(step, steps_of_an_open + 1);
  }
}

// Damage that a second look does not find was a read that failed once.
TEST(CheckCacheDatabaseTest, DamageThatPassesIsNoDamage) {
  std::string path = MakeCache("fsck_passing.db");
  for (int code : kDamageCodes) {
    for (int step = 1;; ++step) {
      SCOPED_TRACE(absl::StrCat(sqlite3_errstr(code), ", step ", step));
      std::optional<CacheReport> report =
          CheckWithAFailedStep(path, FsckMode::kRepair, step, code);
      if (!report.has_value()) break;
      EXPECT_EQ(report->status, kFsckOk) << Joined(*report);
      ASSERT_TRUE(Exists(path)) << "a healthy cache deleted";
    }
  }
}

// A corrupt cache whose record of earlier mounts could not be read, for a
// reason that is no damage: one of them may still live. Only the boot id's read
// may fail: the mounts are then read whatever the boot (HeldMountsOfThisBoot).
TEST(CheckCacheDatabaseTest, AnUnreadRecordOfEarlierMountsKeepsTheCache) {
  constexpr std::string_view kDamage = "UPDATE inodes SET xattrs_complete = 2;";
  std::string path = MakeCache("fsck_unread_mounts.db", std::string(kDamage));
  int steps_of_an_open = StepsOfAnOpen(path);
  g_steps = 0;
  EXPECT_EQ(CheckCacheDatabase(path, FsckMode::kReport).status,
            kFsckUncorrected);
  int kept = 0;
  int deleted = 0;
  for (int step = g_steps + 1;; ++step) {
    SCOPED_TRACE(step);
    std::optional<CacheReport> report =
        CheckWithAFailedStep(path, FsckMode::kRepair, step, SQLITE_NOMEM);
    if (!report.has_value()) break;
    if (Exists(path)) {
      ++kept;
      EXPECT_EQ(report->status, kFsckUncorrected) << Joined(*report);
      EXPECT_THAT(Joined(*report), HasSubstr("but not deleted"));
    } else {
      ++deleted;
      MakeCache("fsck_unread_mounts.db", std::string(kDamage));
    }
  }
  EXPECT_GT(kept, steps_of_an_open);
  EXPECT_EQ(deleted, 1);
  EXPECT_FALSE(Exists(path));
}

// A cache that its open refuses though it is whole: SQLite cannot put it in
// WAL mode, and says so, or, where the filesystem has no shared memory, dcfs
// does (bedrock's sqlite_test, FileBackedWithoutWalFailsToOpen).
TEST(CheckCacheDatabaseTest, ACacheThatCannotUseAWalIsNoDamage) {
  std::string path = MakeCache("fsck_no_wal.db", "PRAGMA journal_mode=DELETE;");
  for (const std::string &vfs : Strings{"unix", "unix-none"}) {
    ASSERT_EQ(
        sqlite3_vfs_register(sqlite3_vfs_find(vfs.c_str()), /*makeDflt=*/1),
        SQLITE_OK);
    CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
    ASSERT_EQ(sqlite3_vfs_register(sqlite3_vfs_find("unix"), /*makeDflt=*/1),
              SQLITE_OK);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("could not be checked"));
    ASSERT_TRUE(Exists(path)) << vfs;
  }
}

// A file called no database, whose write-ahead log cannot be opened (SQLite
// takes a dangling link for no log).
TEST(CheckCacheDatabaseTest, AWalThatCannotBeOpenedKeepsTheCache) {
  std::string path = TestFile("fsck_link_wal.db");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT, 0600));
    std::string_view junk = "no database";
    ASSERT_THAT(BackingWrite(fd, junk.data(), junk.size()), IsOk());
  }
  ASSERT_THAT(BackingSymlinkat("nowhere", DirFd::kCwd, path + "-wal"), IsOk());
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("could not be checked"));
  EXPECT_TRUE(Exists(path));
}

// Whichever page of the file cannot be read: SQLite calls the database
// malformed for some, and for others has the page among integrity_check's
// findings, in words of its own. The free pages that the first of them lists it
// never reads.
TEST(CheckCacheDatabaseTest, APageThatCannotBeReadIsNoDamage) {
  std::string path = MakeCache(
      "fsck_unread_page.db",
      "CREATE TABLE t (x BLOB); INSERT INTO t VALUES (zeroblob(9999));"
      "DROP TABLE t;");
  int64_t free = 0;
  {
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db,
                         sqlite3::ConnectionFactory{.path = path}.Open());
    ASSERT_OK_AND_ASSIGN(sqlite3::Statement * count,
                         db.Prepared("PRAGMA freelist_count"));
    ASSERT_THAT(count->Step(), IsOkAndHolds(true));
    free = count->Column<int64_t>(0);
  }
  ASSERT_GT(free, 1);
  ASSERT_OK_AND_ASSIGN(struct stat file, BackingFstatat(DirFd::kCwd, path));
  int clean = 0;
  for (off64_t at = 0; at < file.st_size; at += off64_t{kPageSize}) {
    SCOPED_TRACE(at);
    // Once: what was wrong is over by the second look.
    g_unread_offset = at;
    g_pread = {.error = EIO, .times = 1};
    CacheReport once = CheckCacheDatabase(path, FsckMode::kRepair);
    g_pread = {};
    ASSERT_TRUE(Exists(path)) << Joined(once);
    g_unread_offset = at;
    g_pread = {.error = EIO, .times = std::numeric_limits<int>::max()};
    CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
    g_pread = {};
    ASSERT_TRUE(Exists(path)) << Joined(report);
    if (report.status == kFsckOk) {
      ++clean;
      continue;
    }
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("could not be checked"));
  }
  EXPECT_EQ(clean, free - 1);
}

// A page that only the write-ahead log has: the file is read without an error.
TEST(CheckCacheDatabaseTest, APageOfTheWalThatCannotBeReadIsNoDamage) {
  std::string path = MakeCache("fsck_unread_wal.db");
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection holder,
                       sqlite3::ConnectionFactory{.path = path}.Open());
  ASSERT_OK_AND_ASSIGN(struct stat file, BackingFstatat(DirFd::kCwd, path));
  // Each commit writes one page to the log: more of them than the file has.
  for (int64_t at = 0; at <= file.st_size; at += int64_t{kPageSize}) {
    ASSERT_THAT(
        holder.Exec(absl::StrCat("UPDATE cache_state SET mount_id = ", at + 1)),
        IsOk());
  }
  ASSERT_OK_AND_ASSIGN(struct stat wal,
                       BackingFstatat(DirFd::kCwd, path + "-wal"));
  ASSERT_GT(wal.st_size, file.st_size);
  // The log stays, as a crash leaves it.
  ASSERT_THAT(holder.LeaveWalAsFound(), IsOk());
  ASSERT_THAT(holder.Close(), IsOk());
  g_unread_offset = wal.st_size - 1;  // The newest page; the file has no such.
  // At the open, which reads the log whole, and at the first look at the page
  // after it, where a second look finds no fault that has passed.
  for (int spared : {0, 1}) {
    for (int times : {1, std::numeric_limits<int>::max()}) {
      SCOPED_TRACE(absl::StrCat(spared, " spared, ", times, " failed"));
      g_spared_reads = spared;
      g_pread = {.error = EIO, .times = times};
      CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
      EXPECT_LT(g_pread.times, times) << "no read failed";
      g_pread = {};
      g_spared_reads = 0;
      EXPECT_EQ(report.status,
                spared == 1 && times == 1 ? kFsckOk : kFsckOperational)
          << Joined(report);
      ASSERT_TRUE(Exists(path)) << "a healthy cache deleted";
    }
  }
}

// Too little memory for a page, while it walks the trees, is no error of
// integrity_check's: it has the page among its findings, at each look.
TEST(CheckCacheDatabaseTest, TooLittleMemoryForAPageIsNoDamage) {
  // More pages than SQLite takes the memory of at once, before the check.
  std::string path = MakeCache(
      "fsck_no_memory.db",
      "WITH RECURSIVE n (id) AS (SELECT 100 UNION ALL SELECT id + 1 FROM n "
      "WHERE id < 3000) INSERT INTO inodes (id, backing_ino, backing_gen, "
      "fuse_gen, handle_type, handle) SELECT id, id, 0, 1, 1, x'01' FROM n");
  int pages = 0;
  for (;; ++pages) {
    SCOPED_TRACE(pages);
    g_pages_of_a_walk = pages;
    g_was_short_of_memory = false;
    CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
    g_pages_of_a_walk = std::numeric_limits<int>::max();
    ASSERT_TRUE(Exists(path)) << "a healthy cache deleted: " << Joined(report);
    EXPECT_EQ(report.status, g_was_short_of_memory ? kFsckOperational : kFsckOk)
        << Joined(report);
    if (!g_was_short_of_memory) break;
    EXPECT_THAT(Joined(report), HasSubstr("memory"));
  }
  EXPECT_GT(pages, 1);
}

// A damaged number of the schema's format, in the file's header: SQLite then
// says SQLITE_ERROR, at the open.
TEST(CheckCacheDatabaseTest, ASchemaFormatThatSqliteDoesNotKnowIsCorrupt) {
  constexpr off_t kLowByteOfTheFormat = 47;
  std::string path = MakeCache("fsck_format.db");
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::kCwd, path, O_WRONLY));
    ASSERT_THAT(BackingPwrite(fd, "\x7f", 1, kLowByteOfTheFormat),
                IsOkAndHolds(1));
  }
  ExpectCorruptThenRebuilt(path, "unsupported file format");
}

// O_NOFOLLOW: a link where the cache database should be is not followed (the
// file it names could be anyone's).
TEST(CheckCacheDatabaseTest, ALinkIsNotFollowed) {
  const std::string target = MakeCache("fsck_link_target.db");
  const std::string link = TestFile("fsck_link.db");
  ASSERT_THAT(BackingSymlinkat(target, DirFd::kCwd, link), IsOk());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(link, mode);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("cannot open"));
    EXPECT_TRUE(Exists(target));
  }
}

void ExpectNoAnswerAboutTheDisk(const std::string &path) {
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("cannot tell whether the disk"));
  EXPECT_TRUE(Exists(path));
}

// Whether a run recorded that the cache's disk failed (dcfs/cache_failure.h)
// cannot be read: what might be such a cache is not deleted.
TEST(CheckCacheDatabaseTest, WithNoAnswerAboutTheDiskNothingIsDeleted) {
  std::string path = TestFile("fsck_unknown_disk.db");
  ASSERT_THAT(WriteStringToFile(path, "no database"), IsOk());
  // Not the daemons' directory, which this guest has not made.
  ASSERT_THAT(WriteStringToFile(kDaemonLockDir, ""), IsOk());
  absl::Cleanup remove = [] { RemoveAll(kDaemonLockDir); };
  ExpectNoAnswerAboutTheDisk(path);

  // The directory, with a record that is no file.
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, kDaemonLockDir, 0), IsOk());
  ASSERT_THAT(MakeDirectory(kDaemonLockDir), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor lock_dir,
      BackingOpenat(DirFd::kCwd, kDaemonLockDir, O_PATH | O_DIRECTORY));
  ASSERT_THAT(
      MakeDirectory(CacheFailureRecord(std::move(lock_dir), path).Path()),
      IsOk());
  ExpectNoAnswerAboutTheDisk(path);
}

// --- fsck.dcfs as a process: the programs it runs
// ------------------------------
//
// FsckMain runs findmnt by the path fsck(8) would find it at. The guest has
// none, so each test puts a script there (and takes it away).

// Programs a test puts at the paths fsck.dcfs runs them from (findmnt, which
// it finds by a fixed path), and takes away again when the object goes. The
// test guest has none of them.
class StandInPrograms {
 public:
  StandInPrograms() = default;
  StandInPrograms(const StandInPrograms &) = delete;
  StandInPrograms &operator=(const StandInPrograms &) = delete;
  StandInPrograms(StandInPrograms &&) = delete;
  StandInPrograms &operator=(StandInPrograms &&) = delete;
  ~StandInPrograms() {
    for (const std::string &path : installed_) {
      BackingUnlinkat(DirFd::kCwd, path, 0).IgnoreError();
    }
  }

  // Everyone may run a program and search its directory.
  static constexpr mode_t kProgramMode = 0755;

  // A file at `path` (its directories made) with `text` in it, mode `mode`.
  void Install(const std::string &path, std::string_view text,
               mode_t mode = kProgramMode) {
    const std::string dir = path.substr(0, path.rfind('/'));
    if (absl::Status made = BackingMkdirat(DirFd::kCwd, dir, kProgramMode);
        !made.ok()) {
      CHECK(StatusToErrno(made) == EEXIST) << made;
    }
    installed_.push_back(path);
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    CHECK_OK(fd.status());
    CHECK_OK(BackingFchmod(*fd, mode));
    CHECK_OK(BackingWrite(*fd, text.data(), text.size()).status());
  }

  // A shell script at `path` that writes its arguments to `log`, then runs
  // `body`.
  void InstallScript(const std::string &path, const std::string &log,
                     std::string_view body) {
    Install(path,
            "#!/bin/sh\necho \"$*\" >" + log + "\n" + std::string(body) + "\n");
  }

 private:
  std::vector<std::string> installed_;
};

// The text of the ERROR lines logged while it lives.
struct ErrorLines : public absl::LogSink {
  ErrorLines() { absl::AddLogSink(this); }
  ErrorLines(const ErrorLines &) = delete;
  ErrorLines &operator=(const ErrorLines &) = delete;
  ErrorLines(ErrorLines &&) = delete;
  ErrorLines &operator=(ErrorLines &&) = delete;
  ~ErrorLines() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() == absl::LogSeverity::kError) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

class FsckMainTest : public ::testing::Test {
 protected:
  static std::string Contents(const std::string &path) {
    absl::StatusOr<std::string> text = ReadFileToString(path);
    CHECK_OK(text.status());
    return *text;
  }

  static int Run(const std::vector<std::string> &words) {
    return FsckMain(words);
  }

  StandInPrograms programs_;
};

// The fsck(8) of a line with a passno gets only the device: the options are
// the fstab line's, as findmnt prints them (the first line only).
TEST_F(FsckMainTest, TheFstabLineSuppliesTheOptions) {
  const std::string db = TestFile("fsck_main_fstab.db");
  const std::string findmnt_log = TestFile("findmnt.args");
  programs_.InstallScript(
      "/bin/findmnt", findmnt_log,
      absl::StrCat("echo cache_db=", db, "\necho cache_db=/other.db"));
  EXPECT_EQ(Run({"-n", "/dev/fstabdev"}), kFsckOk);
  EXPECT_EQ(Contents(findmnt_log),
            "--fstab --noheadings --raw --output OPTIONS --source "
            "/dev/fstabdev\n");
}

// Each refusal of FsckMain logs the whole status, its code included.
TEST_F(FsckMainTest, ARefusedLineLogsTheWholeStatus) {
  ErrorLines logged;
  EXPECT_EQ(Run({}), kFsckUsage);
  programs_.InstallScript("/bin/findmnt", TestFile("findmnt.args"), "exit 1");
  EXPECT_EQ(Run({"-n", "/dev/nowhere"}), kFsckOperational);
  EXPECT_EQ(Run({"-o", "nosuchoption=1", "/dev/fake"}), kFsckOperational);
  ASSERT_THAT(logged.lines, SizeIs(3));
  EXPECT_THAT(logged.lines[0], StartsWith("INVALID_ARGUMENT: "));
  EXPECT_THAT(logged.lines[1], StartsWith("NOT_FOUND: "));
  EXPECT_THAT(logged.lines[2], StartsWith("INVALID_ARGUMENT: "));
}

// findmnt that died of a signal after printing a line was not read to the
// end: its output is not trusted, whichever signal it was (fsck.cc,
// RunChecker answers kFsckOperational for any signal; FstabOptions refuses
// every nonzero status).
TEST_F(FsckMainTest, AFindmntKilledBySignalIsNotTrusted) {
  std::string db = TestFile("fsck_main_signal.db");
  for (std::string_view signal : {"INT", "KILL"}) {
    ErrorLines logged;
    programs_.InstallScript(
        "/bin/findmnt", TestFile("findmnt.args"),
        absl::StrCat("echo cache_db=", db, "\nkill -", signal, " $$"));
    EXPECT_EQ(Run({"-n", "/dev/signalled"}), kFsckOperational) << signal;
    ASSERT_THAT(logged.lines, SizeIs(1)) << signal;
    EXPECT_THAT(logged.lines[0], StartsWith("NOT_FOUND: ")) << signal;
  }
}

TEST_F(FsckMainTest, NoFstabLineIsOperational) {
  programs_.InstallScript("/bin/findmnt", TestFile("findmnt.args"), "exit 1");
  EXPECT_EQ(Run({"-n", "/dev/nowhere"}), kFsckOperational);
  // findmnt exits 0 and prints nothing for a source with an empty line.
  programs_.InstallScript("/bin/findmnt", TestFile("findmnt.args"), "exit 0");
  EXPECT_EQ(Run({"-n", "/dev/nowhere"}), kFsckOperational);
}

TEST_F(FsckMainTest, OptionsThatDoNotSplitAreOperational) {
  EXPECT_EQ(Run({"-o", "nosuchoption=1", "/dev/fake"}), kFsckOperational);
}

// --- fork, waitpid, dup2, flock and unlink answering with an error
// ----------------
//
// What no real run makes on demand: a Linux that has run out of processes
// (RLIMIT_NPROC), a lock manager that refuses (flock on NFS: ENOLCK), a cache
// directory the user cannot write. Link-time wraps of the five calls
// (fsck_test's linkopts in BUILD.bazel) forward to the real call unless a test
// armed a fault for it. The child of RunProgram is a forked copy of this
// process, so the armed fault is what it sees.

class FsckFaultTest : public ::testing::Test {
 protected:
  void TearDown() override {
    g_fork = g_waitpid = g_dup2 = g_flock = g_fsopen = g_unlinkat = Fault();
  }

  static void Create(const std::string &path, const std::string &text) {
    constexpr mode_t kFileMode = 0600;
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT, kFileMode);
    CHECK_OK(fd.status());
    CHECK_OK(BackingWrite(*fd, text.data(), text.size()).status());
  }

  static int Check(const std::vector<std::string> &words) {
    return FsckMain(words);
  }

  StandInPrograms programs_;
};

// flock refusing with something other than "held": the user is told what.
TEST_F(FsckFaultTest, ALockThatCannotBeTakenIsReported) {
  const std::string path = TestFile("fsck_fault_lock.db");
  Create(path, "not looked at");
  g_flock = {.error = ENOLCK, .times = 1};
  const CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOperational);
  ASSERT_THAT(report.lines, SizeIs(1));
  EXPECT_THAT(report.lines[0], HasSubstr("cannot lock the cache database"));
  // The status code and the errno payload.
  EXPECT_THAT(report.lines[0], HasSubstr(": UNAVAILABLE: "));
  EXPECT_THAT(report.lines[0], HasSubstr(kErrnoTypeUrl));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, path), absl_testing::IsOk())
      << "a database that could not be locked is never deleted";
}

// Whether an earlier mount lives cannot be told without fusectl: the corrupt
// cache that records one stays. One that records none needs no fusectl.
TEST_F(FsckFaultTest, ACorruptCacheStaysIfItsMountsCannotBeLookedAt) {
  std::string damage = "UPDATE inodes SET xattrs_complete = 2;";
  std::string held =
      MakeCache("fsck_fault_fusectl.db",
                absl::StrCat(damage, "INSERT INTO held_mounts VALUES (7);"));
  g_fsopen = {.error = ENODEV, .times = 1};
  CacheReport report = CheckCacheDatabase(held, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckUncorrected);
  EXPECT_THAT(Joined(report),
              HasSubstr("but not deleted: whether an earlier dcfs mount of it "
                        "still lives is not known: "));
  EXPECT_TRUE(Exists(held));

  std::string none = MakeCache("fsck_fault_no_mounts.db", damage);
  g_fsopen = {.error = ENODEV, .times = 1};
  report = CheckCacheDatabase(none, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_FALSE(Exists(none));
}

// The corrupt cache that cannot be deleted stays, and the user is told.
TEST_F(FsckFaultTest, ACorruptCacheThatCannotBeDeletedIsReported) {
  const std::string path = TestFile("fsck_fault_unlink.db");
  constexpr size_t kTwoPages = 8192;
  Create(path, std::string(kTwoPages, 'x'));
  g_unlinkat = {.error = EBUSY, .times = 1};
  const CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOperational);
  ASSERT_THAT(report.lines, SizeIs(1));
  EXPECT_THAT(report.lines[0], HasSubstr("cannot delete the corrupt cache"));
  EXPECT_THAT(report.lines[0], HasSubstr(": FAILED_PRECONDITION: "));
  EXPECT_THAT(report.lines[0], HasSubstr(kErrnoTypeUrl));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, path), absl_testing::IsOk());
}

TEST_F(FsckFaultTest, NoProcessForFindmntIsOperational) {
  g_fork = {.error = EAGAIN, .times = 1};
  EXPECT_EQ(Check({"/dev/fake"}), kFsckOperational);
}

// findmnt's standard output could not be made its own: it does not run, and
// the status says so.
TEST_F(FsckFaultTest, AChildWhoseOutputCannotBeRedirectedDoesNotRun) {
  g_dup2 = {.error = EBADF, .times = 1};
  EXPECT_EQ(Check({"/dev/fake"}), kFsckOperational);
}

TEST_F(FsckFaultTest, AWaitThatFailsIsOperational) {
  programs_.InstallScript("/bin/findmnt", TestFile("findmnt.args"), "exit 0");
  g_waitpid = {.error = ECHILD, .times = 1};
  EXPECT_EQ(Check({"/dev/fake"}), kFsckOperational);
}

// A signal that interrupts the wait is not the checker's failure.
TEST_F(FsckFaultTest, AWaitThatASignalInterruptedIsRetried) {
  const std::string db = TestFile("fsck_retry_wait.db");
  programs_.InstallScript("/bin/findmnt", TestFile("findmnt.args"),
                          absl::StrCat("echo cache_db=", db));
  g_waitpid = {.error = EINTR, .times = 2};
  EXPECT_EQ(Check({"-n", "/dev/fake"}), kFsckOk);
  EXPECT_EQ(g_waitpid.times, 0);
}

}  // namespace
}  // namespace dcfs
