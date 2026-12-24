// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Step 15.5: the argument parsing, the status combination and the cache
// database checks of fsck.dcfs. The helper as a process (findmnt, the
// backing's fsck, fsck(8)'s statuses through systemd) is the guests'
// (test/qemu/guest/mount_dcfs.sh, mount_dcfs_systemd.sh).
#include "dcfs/fsck.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/log/check.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/sqlite.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

extern "C" {
pid_t __real_fork();
pid_t __real_waitpid(pid_t pid, int *status, int options);
int __real_dup2(int oldfd, int newfd);
int __real_flock(int fd, int operation);
int __real_unlinkat(int dirfd, const char *path, int flags);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_fork) __wrap_fork;
decltype(__real_waitpid) __wrap_waitpid;
decltype(__real_dup2) __wrap_dup2;
decltype(__real_flock) __wrap_flock;
decltype(__real_unlinkat) __wrap_unlinkat;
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
}

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<FileDescriptor> RealFsopen(std::string_view, unsigned int) asm(
    "__real__ZN4dcfs8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11char_"
    "traitsIcEEEEj");
absl::StatusOr<FileDescriptor>
WrapFsopen(std::string_view fsname, unsigned int flags) asm(
    "__wrap__ZN4dcfs8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11char_"
    "traitsIcEEEEj");
absl::StatusOr<FileDescriptor> WrapFsopen(std::string_view fsname,
                                          unsigned int flags) {
  if (Fails(g_fsopen)) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11char_"
            "traitsIcEEEEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(errno, "fsopen (failed by the test)");
  }
  return RealFsopen(fsname, flags);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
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

TEST(ParseFsckArgsTest, OptionsAndVersion) {
  ASSERT_OK_AND_ASSIGN(
      FsckArgs args,
      ParseFsckArgs(Strings{"-o", "dcfs.cache_db=/c.db", "/srv/x"}));
  EXPECT_EQ(args.options, "dcfs.cache_db=/c.db");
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
    (void)BackingUnlinkat(DirFd::Cwd(), path + suffix, 0);
  }
  return path;
}

bool Exists(const std::string &path) {
  return BackingFstatat(DirFd::Cwd(), path).ok();
}

RootIdentity TestRoot() {
  DeviceId id;
  id.uuid.fill(0xAB);
  return RootIdentity{.device_id = id,
                      .backing_ino = 2,
                      .backing_gen = 0,
                      .btime = std::nullopt};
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

TEST(CheckCacheDatabaseTest, AHealthyCacheIsLeftAlone) {
  const std::string path = MakeCache("fsck_ok.db");
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(path, mode);
    EXPECT_EQ(report.status, kFsckOk) << Joined(report);
    EXPECT_TRUE(Exists(path));
  }
}

TEST(CheckCacheDatabaseTest, NotADatabaseIsReportedThenRebuilt) {
  const std::string path = TestFile("fsck_garbage.db");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT, 0600));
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
                         BackingOpenat(DirFd::Cwd(), path, O_RDWR));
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
                       BackingOpenat(DirFd::Cwd(), path, O_RDWR));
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

TEST(CheckCacheDatabaseTest, ADirtyRowForAMissingInodeIsCorrupt) {
  const std::string path =
      MakeCache("fsck_dirty_missing.db",
                "INSERT INTO dirty (inode, seq) VALUES (9999, 1);");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_EQ(report.status, kFsckUncorrected) << Joined(report);
  EXPECT_THAT(Joined(report), HasSubstr("9999"));
  report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  EXPECT_FALSE(Exists(path));
}

// Every such row is as corrupt: three are named.
TEST(CheckCacheDatabaseTest, ThreeMissingInodesAreNamed) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_dirty_many.db",
                "INSERT INTO dirty (inode, seq) "
                "VALUES (91, 1), (92, 1), (93, 1), (94, 1);"),
      "names inodes that do not exist (91, 92, 93))");
}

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
                       "VALUES (1, 1, 3)",
                .finding = "dirty.needs of row 1 is 3"},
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

// A flag's column that is lost: found although no other check reads it.
TEST(CheckCacheDatabaseTest, ALostFlagColumnMeansUnreadableFlags) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_no_xattrs_flag.db",
                "ALTER TABLE inodes DROP COLUMN xattrs_complete;"),
      "flags unreadable");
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

// The next mount starts a cache of an older schema cold whatever it holds, so
// nothing in it is damage, or for -y to delete: here a table that its schema
// did not have yet (held_inodes came with 12).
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

// No dcfs wrote version 0, and the next mount refuses it: no promise of a cold
// start.
TEST(CheckCacheDatabaseTest, AVersionNoDcfsWroteIsNoOlderSchema) {
  std::string path = MakeCache("fsck_version_0.db",
                               "UPDATE cache_state SET schema_version = 0;");
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  EXPECT_THAT(Joined(report), Not(HasSubstr("starts it cold")));
}

TEST(CheckCacheDatabaseTest, ARebuildRemovesTheWalAndSharedMemoryToo) {
  const std::string path = TestFile("fsck_companions.db");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT, 0600));
    ASSERT_THAT(BackingWrite(fd, "not sqlite", 10), IsOk());
    for (const char *suffix : {"-wal", "-shm"}) {
      ASSERT_THAT(
          BackingOpenat(DirFd::Cwd(), path + suffix, O_WRONLY | O_CREAT, 0600),
          IsOk());
    }
  }
  CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckCorrected) << Joined(report);
  for (const char *suffix : {"", "-wal", "-shm"}) {
    EXPECT_FALSE(Exists(path + suffix)) << suffix;
  }
}

// An index dropped from the schema without its pages (what a half-applied
// migration or a tool that edits sqlite_master leaves): integrity_check lists
// the pages nothing uses, and does not fail (garbage in the pages is the case
// above).
TEST(CheckCacheDatabaseTest, PagesNothingUsesAreCorrupt) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_orphans.db",
                "PRAGMA writable_schema=ON;"
                "DELETE FROM sqlite_master WHERE name = 'dentries_inode';"),
      "integrity_check found: ");
}

TEST(CheckCacheDatabaseTest, NoCacheStateRowMeansNoReadableSchemaVersion) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_no_state.db", "DELETE FROM cache_state;"),
      "no readable schema version");
}

TEST(CheckCacheDatabaseTest, ALostDirtyTableMeansAnUnreadableDirtySet) {
  ExpectCorruptThenRebuilt(MakeCache("fsck_no_dirty.db", "DROP TABLE dirty;"),
                           "dirty set unreadable");
}

TEST(CheckCacheDatabaseTest, ALostHeldTableMeansUnreadableHeldFiles) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_no_held.db", "DROP TABLE held_inodes;"),
      "held files unreadable");
}

TEST(CheckCacheDatabaseTest, ALostCleanFlagIsUnreadable) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_no_flag.db",
                "ALTER TABLE cache_state DROP COLUMN clean_shutdown;"),
      "clean-shutdown flag is unreadable");
}

// What a start refuses as damaged (migrate.cc, CheckStoredValues), fsck does
// not call clean: the one record of which filesystem the rows are of.
TEST(CheckCacheDatabaseTest, AMalformedSourceIdentityIsCorrupt) {
  ExpectCorruptThenRebuilt(
      MakeCache("fsck_no_identity.db",
                "UPDATE cache_state SET source_identity = x'00';"),
      "the source's identity is unreadable");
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

// O_NOFOLLOW: a link where the cache database should be is not followed (the
// file it names could be anyone's).
TEST(CheckCacheDatabaseTest, ALinkIsNotFollowed) {
  const std::string target = MakeCache("fsck_link_target.db");
  const std::string link = TestFile("fsck_link.db");
  ASSERT_THAT(BackingSymlinkat(target, DirFd::Cwd(), link), IsOk());
  for (FsckMode mode : {FsckMode::kReport, FsckMode::kRepair}) {
    CacheReport report = CheckCacheDatabase(link, mode);
    EXPECT_EQ(report.status, kFsckOperational) << Joined(report);
    EXPECT_THAT(Joined(report), HasSubstr("cannot open"));
    EXPECT_TRUE(Exists(target));
  }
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
      BackingUnlinkat(DirFd::Cwd(), path, 0).IgnoreError();
    }
  }

  // A file at `path` (its directories made) with `text` in it, mode `mode`.
  void Install(const std::string &path, std::string_view text,
               mode_t mode = 0755) {
    const std::string dir = path.substr(0, path.rfind('/'));
    if (absl::Status made = BackingMkdirat(DirFd::Cwd(), dir, 0755);
        !made.ok()) {
      CHECK(StatusToErrno(made) == EEXIST) << made;
    }
    installed_.push_back(path);
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, mode);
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
  programs_.InstallScript("/bin/findmnt", findmnt_log,
                          absl::StrCat("echo dcfs.cache_db=", db,
                                       "\necho dcfs.cache_db=/other.db"));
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
  EXPECT_EQ(Run({"-o", "dcfs.nosuchoption=1", "/dev/fake"}), kFsckOperational);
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
        absl::StrCat("echo dcfs.cache_db=", db, "\nkill -", signal, " $$"));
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
  EXPECT_EQ(Run({"-o", "dcfs.nosuchoption=1", "/dev/fake"}), kFsckOperational);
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
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT, 0600);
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
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), path), absl_testing::IsOk())
      << "a database that could not be locked is never deleted";
}

// Whether an earlier mount lives cannot be told without fusectl: the corrupt
// cache that records one stays. One that records none needs no fusectl.
TEST_F(FsckFaultTest, ACorruptCacheStaysIfItsMountsCannotBeLookedAt) {
  std::string damage = "INSERT INTO dirty (inode, seq) VALUES (9999, 1);";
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
  Create(path, std::string(8192, 'x'));
  g_unlinkat = {.error = EBUSY, .times = 1};
  const CacheReport report = CheckCacheDatabase(path, FsckMode::kRepair);
  EXPECT_EQ(report.status, kFsckOperational);
  ASSERT_THAT(report.lines, SizeIs(1));
  EXPECT_THAT(report.lines[0], HasSubstr("cannot delete the corrupt cache"));
  EXPECT_THAT(report.lines[0], HasSubstr(": FAILED_PRECONDITION: "));
  EXPECT_THAT(report.lines[0], HasSubstr(kErrnoTypeUrl));
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), path), absl_testing::IsOk());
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
                          absl::StrCat("echo dcfs.cache_db=", db));
  g_waitpid = {.error = EINTR, .times = 2};
  EXPECT_EQ(Check({"-n", "/dev/fake"}), kFsckOk);
  EXPECT_EQ(g_waitpid.times, 0);
}

}  // namespace
}  // namespace dcfs
