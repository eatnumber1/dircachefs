// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/magic.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/utsname.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proc_status.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/backing_fixture.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/own_request.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"
#include "sqlite3.h"

// The f_namelen fstatfs(2) reports for every descriptor while set: a
// filesystem with a small name limit, which no mkfs we have can make. And the
// f_type it reports while set: a /proc that is not procfs, which a test
// process cannot make of its own /proc without taking it from every other
// test.
namespace {
std::optional<int64_t> g_fake_namelen;
std::optional<int64_t> g_fake_f_type;
// While set, every pread(2), or every read(2), fails with EIO: a writeback
// setting WritebackWatch cannot read again, or its watch's events.
bool g_fail_pread = false;
bool g_fail_read = false;
// While set, every fstatfs(2) fails with EBADF, and what every file holds that
// is read(2) to its end: of ProcDir::Open's, what no /proc says of this
// process.
bool g_fail_fstatfs = false;
std::optional<std::string_view> g_fake_contents;
}  // namespace

extern "C" {
int __real_fstatfs64(int fd, struct statfs64 *buf);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_fstatfs64) __wrap_fstatfs64;
int __wrap_fstatfs64(int fd, struct statfs64 *buf) {
  int rc = __real_fstatfs64(g_fail_fstatfs ? -1 : fd, buf);
  if (g_fail_fstatfs ||
      (rc == 0 && (g_fake_namelen.has_value() || g_fake_f_type.has_value()))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fstatfs64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
  }
  if (rc == 0 && g_fake_namelen.has_value()) buf->f_namelen = *g_fake_namelen;
  if (rc == 0 && g_fake_f_type.has_value()) buf->f_type = *g_fake_f_type;
  return rc;
}
ssize_t __real_pread64(int fd, void *buf, size_t count, off_t offset);
decltype(__real_pread64) __wrap_pread64;
ssize_t __wrap_pread64(int fd, void *buf, size_t count, off_t offset) {
  if (g_fail_pread) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "pread64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = EIO;
    return -1;
  }
  return __real_pread64(fd, buf, count, offset);
}
ssize_t __real_read(int fd, void *buf, size_t count);
decltype(__real_read) __wrap_read;
ssize_t __wrap_read(int fd, void *buf, size_t count) {
  if (g_fail_read || g_fake_contents.has_value()) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "read"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    if (g_fail_read) {
      errno = EIO;
      return -1;
    }
    size_t n = g_fake_contents->copy(static_cast<char *>(buf), count);
    g_fake_contents->remove_prefix(n);
    return static_cast<ssize_t>(n);
  }
  return __real_read(fd, buf, count);
}
}

namespace dcfs {
namespace {

// The unique mount id the tests' starts pass as SOURCE's (SourceMountId):
// one instance of the backing filesystem throughout.
constexpr uint64_t kMountId = 1;

// The xattr the fixture sets on "file" ("user.test" = "value"): the bytes of
// its value, of the list holding its name (NUL-terminated), and a buffer that
// holds either with room to spare.
constexpr size_t kUserTestValueBytes = sizeof("value") - 1;
constexpr size_t kUserTestListBytes = sizeof("user.test");
constexpr size_t kRoomyBuffer = 64;

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::AnyNumber;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Optional;

// Matches a LookupResult of `kind`.
auto IsLookup(LookupResult::Kind kind) {
  return Field("kind", &LookupResult::kind, kind);
}

// The time a statx field carries, as the cache holds it.
absl::Time TimeOf(const struct statx_timestamp &t) {
  return absl::FromUnixSeconds(t.tv_sec) + absl::Nanoseconds(t.tv_nsec);
}

// Matches a CachedAttr::times that holds times whose `field` is `time`.
auto TimeIs(absl::Time StatxTimeSet::*field, absl::Time time) {
  return Optional(Field(field, time));
}

int ErrnoOf(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0);
}

std::vector<std::string> ListNames(Context &ctx, InodeId dir) {
  std::vector<std::string> names;
  EXPECT_THAT(ListDir(ctx, dir, 0,
                      [&](std::string_view name, InodeId, int64_t) {
                        names.emplace_back(name);
                        return true;
                      }),
              IsOk());
  absl::c_sort(names);
  return names;
}

TEST_F(BackingTest, PopulatedDirectoryIsServedFromTheCache) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  const std::vector<std::string> names = {"dir", "fifo", "file",
                                          "hl1", "hl2",  "link"};
  std::vector<struct statx> expected;
  expected.reserve(names.size());
  for (const std::string &name : names) {
    expected.push_back(StatPath(Path(name)));
  }

  // Lock() (chmod 0) no longer proves the backing filesystem is
  // unreachable: dcfs always runs as root now, and root's CAP_DAC_OVERRIDE
  // bypasses file permission checks entirely. It is still exercised below
  // as a smoke check that cache reads need no permission on the backing
  // tree, but it can no longer serve as the "really would have failed"
  // control that it was when tests ran unprivileged.
  Lock();

  for (size_t i = 0; i < names.size(); ++i) {
    SCOPED_TRACE(names[i]);
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(names[i]));
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    const struct statx &stx = expected[i];
    EXPECT_TRUE(attr.valid);
    EXPECT_EQ(attr.backing_ino, stx.stx_ino);
    EXPECT_EQ(attr.st.st_ino, stx.stx_ino);
    EXPECT_EQ(attr.st.st_mode, stx.stx_mode);
    EXPECT_EQ(attr.st.st_nlink, stx.stx_nlink);
    EXPECT_EQ(attr.st.st_uid, stx.stx_uid);
    EXPECT_EQ(attr.st.st_gid, stx.stx_gid);
    EXPECT_EQ(attr.st.st_size, static_cast<off_t>(stx.stx_size));
    EXPECT_THAT(attr.times,
                TimeIs(&StatxTimeSet::mtime, TimeOf(stx.stx_mtime)));
    EXPECT_THAT(attr.times,
                TimeIs(&StatxTimeSet::ctime, TimeOf(stx.stx_ctime)));
    if ((stx.stx_mask & STATX_BTIME) != 0) {
      EXPECT_THAT(attr.btime,
                  Optional(Eq(absl::FromUnixSeconds(stx.stx_btime.tv_sec) +
                              absl::Nanoseconds(stx.stx_btime.tv_nsec))));
    }
    EXPECT_THAT(ListXattrs(ctx_, id), IsOkAndHolds(Optional(testing::_)));
  }

  ASSERT_OK_AND_ASSIGN(InodeId hl1, Id("hl1"));
  ASSERT_OK_AND_ASSIGN(InodeId hl2, Id("hl2"));
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  EXPECT_EQ(hl1, hl2);
  EXPECT_NE(hl1, file);

  EXPECT_THAT(CachedReadlink(ctx_, link), IsOkAndHolds("file"));
  EXPECT_THAT(CachedReadlink(ctx_, file),
              StatusIs(absl::StatusCode::kNotFound));
  if (xattrs_supported_) {
    ASSERT_OK_AND_ASSIGN(std::optional<std::vector<std::string>> xattrs,
                         ListXattrs(ctx_, file));
    ASSERT_TRUE(xattrs.has_value());
    EXPECT_THAT(*xattrs, Contains("user.test"));
    EXPECT_THAT(GetXattr(ctx_, file, "user.test"),
                IsOkAndHolds(Optional(std::string("value"))));
    EXPECT_THAT(GetXattr(ctx_, file, "user.absent"),
                StatusIs(absl::StatusCode::kNotFound));
  }

  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(ListNames(ctx_, kRootInode),
              ElementsAre("dir", "fifo", "file", "hl1", "hl2", "link"));
}

// russ, 2026-12-28: "No, read only what was asked". So a lookup in
// a directory that no program has listed reads its own name alone.
TEST_F(BackingTest, ALookupInAnUnlistedDirectoryResolvesItsNameAlone) {
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "dir"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  // Both answers are recorded: neither needs the backing again.
  uint64_t before = ctx_.backing_calls;
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_EQ(ctx_.backing_calls, before);
}

TEST_F(BackingTest, MissingNameIsCachedAsNegative) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));

  Lock();
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  // The listing is complete, so another absent name needs no I/O either.
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "also_missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
}

TEST_F(BackingTest, RepopulationTracksChangesOnDisk) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "ghost"), IsOk());

  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Path("fifo"), 0), IsOk());
  WriteFixtureFile(Path("new"), "new");
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());

  // Gone from the listing, which is complete: absent.
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "fifo"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "ghost"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "new"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(Id("file"), IsOkAndHolds(file));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(ListNames(ctx_, kRootInode),
              ElementsAre("dir", "file", "hl1", "hl2", "link", "new"));
}

// ... under the nodeid that the number makes, with the new object's generation.
TEST_F(BackingTest, RecycledInodeNumberGetsANewRow) {
  ASSERT_OK_AND_ASSIGN(InodeId old_id, Id("file"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, old_id));
  if (!Recreate("file")) GTEST_SKIP() << "the inode number was not reused";

  // (A first listing probes no name that is known.)
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId new_id, Id("file"));
  EXPECT_EQ(new_id, old_id);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, new_id));
  EXPECT_NE(after.fuse_gen, before.fuse_gen);
  EXPECT_NE(after.backing_gen, before.backing_gen);
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
}

TEST_F(BackingTest, OpenNodeRejectsARecycledInode) {
  ASSERT_OK_AND_ASSIGN(InodeId old_id, Id("file"));
  ASSERT_THAT(OpenNode(ctx_, request_, old_id, O_RDONLY), IsOk());
  if (!Recreate("file")) GTEST_SKIP() << "the inode number was not reused";

  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx_, request_, old_id, O_RDONLY);
  ASSERT_FALSE(fd.ok());
  EXPECT_EQ(ErrnoOf(fd.status()), ESTALE) << fd.status();
  EXPECT_THAT(GetAttr(ctx_, old_id), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

// Records the identity checks OpenNode reports (ProtocolEvents::
// IdentityResolved), for the identity model's trace validation.
class IdentityChecks final : public ProtocolEvents {
 public:
  void IdentityResolved(Context &, Ino id,
                        const IdentityCheck &check) override {
    checks.emplace_back(id, check);
  }
  std::vector<std::pair<Ino, IdentityCheck>> checks;
};

// Every reopen by handle reports what it reached: the row's object
// (served), another object with the row's inode number (here: a row whose
// recorded generation is not the object's, as after a recycling the handle
// does not show), or nothing (the handle is stale: the object was freed).
TEST_F(BackingTest, OpenNodeReportsItsIdentityCheck) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  IdentityChecks events;
  ctx_.events = &events;

  ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
  ASSERT_EQ(events.checks.size(), 1u);
  EXPECT_EQ(events.checks[0].first, file);
  const IdentityCheck &served = events.checks[0].second;
  EXPECT_EQ(served.outcome, IdentityCheck::Outcome::kServed);
  EXPECT_EQ(served.row_ino, attr.backing_ino);
  EXPECT_EQ(served.found_ino, attr.backing_ino);
  EXPECT_EQ(served.row_gen, attr.backing_gen);
  EXPECT_EQ(served.found_gen, attr.backing_gen);
  timespec row_btime = BtimeOrZero(attr);
  EXPECT_EQ(served.row_btime_sec, row_btime.tv_sec);
  EXPECT_EQ(served.found_btime_known, row_btime.tv_sec != 0);
  EXPECT_EQ(served.found_btime_sec, row_btime.tv_sec);

  if (attr.backing_gen != 0) {
    ASSERT_OK_AND_ASSIGN(
        sqlite3::Statement * doctor,
        db_.Prepared("UPDATE inodes SET backing_gen = ? WHERE id = ?"));
    ASSERT_THAT(doctor->BindAll(attr.backing_gen + 1, file), IsOk());
    ASSERT_THAT(doctor->ExecuteOnce(), IsOk());
    absl::StatusOr<FileDescriptor> fd =
        OpenNode(ctx_, request_, file, O_RDONLY);
    EXPECT_EQ(ErrnoOf(fd.status()), ESTALE) << fd.status();
    ASSERT_EQ(events.checks.size(), 2u);
    const IdentityCheck &mismatch = events.checks[1].second;
    EXPECT_EQ(mismatch.outcome, IdentityCheck::Outcome::kMismatch);
    EXPECT_EQ(mismatch.row_gen, attr.backing_gen + 1);
    EXPECT_EQ(mismatch.found_gen, attr.backing_gen);
    EXPECT_EQ(mismatch.found_ino, attr.backing_ino);
    EXPECT_THAT(GetAttr(ctx_, file), StatusIs(absl::StatusCode::kNotFound));
  }

  ASSERT_OK_AND_ASSIGN(InodeId again, Id("file"));
  Recreate("file");
  events.checks.clear();
  absl::StatusOr<FileDescriptor> fd = OpenNode(ctx_, request_, again, O_RDONLY);
  EXPECT_EQ(ErrnoOf(fd.status()), ESTALE) << fd.status();
  ASSERT_EQ(events.checks.size(), 1u);
  EXPECT_EQ(events.checks[0].second.outcome,
            IdentityCheck::Outcome::kStaleHandle);
  ctx_.events = &NoProtocolEvents();
}

// ReadXattrs, for a caller that is no coroutine.
absl::StatusOr<std::vector<std::pair<std::string, std::string>>>
ReadXattrsAtOnce(Context &ctx, InodeId id) {
  OwnRequest request;
  InlineIo io;
  co::Request<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
      run(io, ReadXattrs(ctx, request, id));
  return AnswerAtOnce(io, run);
}

TEST_F(BackingTest, BackingReadsByInode) {
  // The root is reachable without handle decoding.
  ASSERT_OK_AND_ASSIGN(struct statx root_stx,
                       StatNode(ctx_, request_, kRootInode));
  EXPECT_EQ(root_stx.stx_ino, StatPath(source_).stx_ino);
  EXPECT_THAT(ReadXattrsAtOnce(ctx_, kRootInode), IsOk());

  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  ASSERT_OK_AND_ASSIGN(InodeId fifo, Id("fifo"));
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_OK_AND_ASSIGN(struct statx file_stx, StatNode(ctx_, request_, file));
  EXPECT_EQ(file_stx.stx_size, 5u);
  ASSERT_OK_AND_ASSIGN(SymlinkQuestion question,
                       BeginReadSymlink(ctx_, request_, link));
  InlineIo io;
  co::Request<SymlinkAnswer> request(io, AskSymlink(ctx_, question));
  request.Start();
  ASSERT_TRUE(request.result().has_value());
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): checked right above
  SymlinkAnswer answer = *std::move(request.result());
  EXPECT_THAT(
      EndReadSymlink(ctx_, request_, std::move(question), std::move(answer)),
      IsOkAndHolds("file"));
  EXPECT_THAT(ReadXattrsAtOnce(ctx_, link), IsOk());
  EXPECT_THAT(ReadXattrsAtOnce(ctx_, fifo), IsOk());
  if (xattrs_supported_) {
    EXPECT_THAT(ReadXattrsAtOnce(ctx_, file),
                IsOkAndHolds(Contains(std::make_pair(std::string("user.test"),
                                                     std::string("value")))));
  }
  // A subdirectory is populated through its handle.
  EXPECT_THAT(ListAndProbe(ctx_, dir), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, dir, "inner"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(true));
}

// What ReadGeneration says, and CoReadGeneration too.
absl::StatusOr<uint64_t> GenerationOfBoth(const FileDescriptor &fd,
                                          mode_t mode) {
  AssertMayWaitForDisk();
  InlineIo io;
  co::Request<absl::StatusOr<uint64_t>> request(io, CoReadGeneration(fd, mode));
  absl::StatusOr<uint64_t> waited_for = AnswerAtOnce(io, request);
  absl::StatusOr<uint64_t> read = ReadGeneration(fd, mode);
  EXPECT_EQ(waited_for, read);
  return read;
}

TEST_F(BackingTest, ReadGeneration) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_PATH));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(DirFd::kCwd, Path("link"), O_PATH | O_NOFOLLOW));

  EXPECT_THAT(GenerationOfBoth(link, S_IFLNK), IsOkAndHolds(0u));
  EXPECT_THAT(GenerationOfBoth(file, S_IFIFO), IsOkAndHolds(0u));

  ASSERT_OK_AND_ASSIGN(struct statfs sfs, BackingFstatfs(file));
  if (sfs.f_type != EXT4_SUPER_MAGIC) {
    GTEST_SKIP() << "generations are only known to be nonzero on ext4";
  }
  ASSERT_OK_AND_ASSIGN(uint64_t gen, GenerationOfBoth(file, S_IFREG));
  EXPECT_NE(gen, 0u);
  // Stable across calls, which is what identity checks rely on.
  EXPECT_THAT(GenerationOfBoth(file, S_IFREG), IsOkAndHolds(gen));
}

// Regression test: tmpfs doesn't implement FS_IOC_GETVERSION (ENOTTY), and
// ReadGeneration() must recognize that via the errno payload
// bedrock::ErrnoToStatus() attaches and report "generation unknown" (0) rather
// than propagating an error. TEST_TMPDIR may be a real disk (see
// @bedrock//test/qemu:guest/init_main.cc), so this creates the file directly
// under /tmp, which is always tmpfs in the QEMU guest.
TEST_F(BackingTest, ReadGenerationOnTmpfsFileIsZero) {
  std::string path = "/tmp/dcfs_backing_test_tmpfs_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::mkstemp(path));

  ASSERT_OK_AND_ASSIGN(struct statfs sfs, BackingFstatfs(file));
  ASSERT_EQ(sfs.f_type, TMPFS_MAGIC) << "/tmp is not tmpfs in this guest";

  EXPECT_THAT(GenerationOfBoth(file, S_IFREG), IsOkAndHolds(0u));
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());
}

// What GenerationOf says of a `mode` whose handle is `handle`, and
// CoGenerationOf too. Neither may ask: there is no descriptor.
absl::StatusOr<uint64_t> GenerationUnasked(const BackingFilesystem &filesystem,
                                           const FileHandle &handle,
                                           mode_t mode) {
  FileDescriptor none;
  AssertMayWaitForDisk();
  InlineIo io;
  co::Request<absl::StatusOr<uint64_t>> request(
      io, CoGenerationOf(filesystem, handle, none, mode));
  absl::StatusOr<uint64_t> waited_for = AnswerAtOnce(io, request);
  absl::StatusOr<uint64_t> read = GenerationOf(filesystem, handle, none, mode);
  EXPECT_EQ(waited_for, read);
  return read;
}

// No proof, and none tried: the proofs of the opens (tools/parser_proof) say
// what is made of a generation, with a stand-in for the bytes of a handle.
TEST_F(BackingTest, AGenerationThatTheHandleHoldsIsNotAskedFor) {
  constexpr uint32_t kGeneration = 7;
  ASSERT_OK_AND_ASSIGN(
      FileHandle handle,
      MakeHandle(HandleFormat::kExt4, {.ino = 12, .generation = kGeneration}));
  BackingFilesystem filesystem = {.handle_format = HandleFormat::kExt4};
  EXPECT_THAT(GenerationUnasked(filesystem, handle, S_IFREG),
              IsOkAndHolds(kGeneration));
  EXPECT_THAT(GenerationUnasked(filesystem, handle, S_IFLNK), IsOkAndHolds(0u));
  EXPECT_THAT(GenerationUnasked(filesystem, FileHandle(), S_IFREG),
              StatusIs(absl::StatusCode::kInvalidArgument));
  filesystem.has_generations = false;
  EXPECT_THAT(GenerationUnasked(filesystem, handle, S_IFREG), IsOkAndHolds(0u));
}

// (Who else counts, a mapping above all: kernel_facts_lease_test.)
TEST_F(BackingTest, NoOpenFileIsLeftOnlyWithoutAnotherOpen) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(FileDescriptor path,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_PATH));
  EXPECT_THAT(NoOpenFileLeft(path), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer, ReopenFd(path, O_RDWR));
  EXPECT_THAT(NoOpenFileLeft(path), IsOkAndHolds(false));
  ASSERT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(NoOpenFileLeft(path), IsOkAndHolds(true))
      << "the lease was given up";
}

// One that cannot be asked about, here a symlink, which no open reopens
// (ELOOP), is a failure and not one with an open file left.
TEST_F(BackingTest, AnObjectThatCannotBeOpenedCannotBeAskedAbout) {
  AssertMayWaitForDisk();
  ASSERT_THAT(BackingSymlinkat("file", DirFd::kCwd, Path("asked")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(DirFd::kCwd, Path("asked"), O_PATH | O_NOFOLLOW));
  EXPECT_EQ(ErrnoOf(NoOpenFileLeft(link).status()), ELOOP);
}

TEST_F(BackingTest, ReopenFdReopensAnOPathDescriptorForReal) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(FileDescriptor path,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_PATH));

  ASSERT_OK_AND_ASSIGN(FileDescriptor reopened, ReopenFd(path, O_RDWR));
  ASSERT_OK_AND_ASSIGN(struct stat original, BackingFstat(path));
  ASSERT_OK_AND_ASSIGN(struct stat now, BackingFstat(reopened));
  EXPECT_EQ(original.st_ino, now.st_ino);
  ASSERT_OK_AND_ASSIGN(int fd_flags, syscalls::fcntl<F_GETFD>(reopened));
  EXPECT_NE(fd_flags & FD_CLOEXEC, 0);

  // What the reopening is for: xattr calls reject O_PATH descriptors.
  if (!xattrs_supported_) GTEST_SKIP() << "no user xattrs here";
  EXPECT_THAT(BackingFsetxattr(reopened, "user.dcfs_reopen", BlobOf("test"), 0),
              IsOk());
}

// ReadXattrFdSized, for a caller that is no coroutine.
absl::StatusOr<std::optional<XattrBytes>> ReadXattrAtOnce(
    const FileDescriptor &fd, std::string_view name, size_t size) {
  AssertMayWaitForDisk();
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<XattrBytes>>> request(
      io, ReadXattrFdSized(fd, name, size));
  return AnswerAtOnce(io, request);
}

// ListXattrsFdSized goes through /proc/self/fd, so an O_PATH descriptor on a
// symlink lists the symlink's own xattrs, not its target's.
TEST_F(BackingTest, ListXattrsFdSizedListsTheObjectNotTheSymlinkTarget) {
  AssertMayWaitForDisk();
  if (!xattrs_supported_) GTEST_SKIP() << "no user xattrs here";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_PATH));
  EXPECT_THAT(ListXattrsFdSized(file, kRoomyBuffer),
              IsOkAndHolds(AllOf(
                  Field(&XattrBytes::length, kUserTestListBytes),
                  Field(&XattrBytes::bytes,
                        std::string("user.test\0", kUserTestListBytes)))));
  EXPECT_THAT(ReadXattrAtOnce(file, "user.test", kUserTestValueBytes),
              IsOkAndHolds(Optional(
                  AllOf(Field(&XattrBytes::length, kUserTestValueBytes),
                        Field(&XattrBytes::bytes, "value")))));

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(DirFd::kCwd, Path("link"), O_PATH | O_NOFOLLOW));
  EXPECT_THAT(ListXattrsFdSized(link, kRoomyBuffer),
              IsOkAndHolds(Field(&XattrBytes::length, 0u)));
  EXPECT_THAT(ReadXattrAtOnce(link, "user.test", kUserTestValueBytes),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// ReadSymlinkFd, for a caller that is no coroutine.
absl::StatusOr<std::string> TargetOf(Context &ctx, const FileDescriptor &link) {
  OwnRequest request;
  InlineIo io;
  co::Request<absl::StatusOr<std::string>> run(
      io, ReadSymlinkFd(ctx, request, link));
  return AnswerAtOnce(io, run);
}

TEST_F(BackingTest, ReadSymlinkFdReadsALongTarget) {
  const std::string long_target(500, 'a');
  ASSERT_THAT(BackingSymlinkat(long_target, DirFd::kCwd, Path("long_link")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(DirFd::kCwd, Path("long_link"), O_PATH | O_NOFOLLOW));
  EXPECT_THAT(TargetOf(ctx_, link), IsOkAndHolds(long_target));
}

// A magic link reports size 0 (procfs's /proc/self sets no i_size), so the
// buffer cannot be sized from it.
TEST_F(BackingTest, ReadSymlinkFdReadsALinkThatReportsSizeZero) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(DirFd::kCwd, "/proc/self", O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(struct statx stx, StatFd(ctx_, request_, link));
  ASSERT_EQ(stx.stx_size, 0u);
  EXPECT_THAT(TargetOf(ctx_, link),
              IsOkAndHolds(absl::StrCat(syscalls::getpid())));
}

// The start warns once that the source is served the generic way, and only
// then: the source here is on whatever type the test runs on, so the count is
// that of the type's own choices (the warning's text is
// backing_filesystem_test's).
TEST_F(BackingTest, InitRootWarnsOnceOfTheGenericWayAndOnlyForAGenericType) {
  ASSERT_OK_AND_ASSIGN(struct statfs source_fs, BackingFstatfs(SourceFd()));
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  bool generic =
      !BackingFilesystemFor(static_cast<int64_t>(source_fs.f_type), uts.release)
           .has_own_choices;
  {
    absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
    EXPECT_CALL(log, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, _,
                         HasSubstr(GenericWayWarning(
                             static_cast<int64_t>(source_fs.f_type)))))
        .Times(generic ? 1 : 0);
    log.StartCapturingLogs();
    ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
    ASSERT_THAT(InitRoot(ctx_, request_, std::move(again)), IsOk());
  }
}

// Before the start has set the mount fd, nothing opens the root.
TEST_F(BackingTest, TheRootWithNoMountFdIsNotFound) {
  mounts_ = MountFds();
  EXPECT_THAT(OpenNode(ctx_, request_, kRootInode, O_PATH),
              StatusIs(absl::StatusCode::kNotFound));
}

// InitRoot sets the source's mount fd once: a second call (the database
// already has the root) is not an error, and the first fd stays.
TEST_F(BackingTest, InitRootTwiceKeepsTheFirstMountFd) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
  std::string again_path = ProcFdPath(again);
  EXPECT_NE(again_path, ProcFdPath(SourceFd()));
  std::string first = ProcFdPath(SourceFd());
  EXPECT_THAT(InitRoot(ctx_, request_, std::move(again)), IsOk());
  ASSERT_EQ(mounts_.Fds().size(), 1u);
  EXPECT_EQ(ProcFdPath(*mounts_.Fds()[0]), first);
  EXPECT_NE(first, again_path);
}

// A directory fsync's failure reaches the caller. /proc's directories have
// no fsync, so fsync(2) on one fails with EINVAL (the reopen, as a
// directory, succeeds).
TEST_F(BackingTest, FsyncDirFdReportsTheFsyncsFailure) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, syscalls::dup(SourceFd()));
  EXPECT_THAT(FsyncDirFd(source, false), IsOk());
  EXPECT_THAT(FsyncDirFd(source, true), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::kCwd, "/proc", O_PATH | O_DIRECTORY));
  absl::Status failed = FsyncDirFd(proc, false);
  EXPECT_THAT(failed, Not(IsOk()));
  EXPECT_EQ(ErrnoOf(failed), EINVAL) << failed;
  EXPECT_EQ(ErrnoOf(FsyncDirFd(proc, true)), EINVAL);
}

// --- Crash safety of writable opens (step 4.6) -------------------------------

TEST_F(BackingTest, AttrsOfAFileOpenForWriteStayUnknown) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  absl::flat_hash_set<int64_t> open_for_write = {file};
  ctx_.open_for_write = &open_for_write;
  ASSERT_OK_AND_ASSIGN(FileDescriptor owned,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_RDONLY));
  WriteFixtureFile(Path("file"), "longer contents");

  // Every way of recording fresh attributes stores them (so they can be
  // served) but leaves them unknown while the file is open for writing.
  ASSERT_THAT(RefreshAttrsFromFd(ctx_, request_, file, owned), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 15);
  ASSERT_THAT(RefreshAttrs(ctx_, request_, file), IsOk());
  EXPECT_THAT(GetAttr(ctx_, file),
              IsOkAndHolds(testing::Field(&CachedAttr::valid, false)));
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  EXPECT_THAT(GetAttr(ctx_, file),
              IsOkAndHolds(testing::Field(&CachedAttr::valid, false)));

  // Once the last writable open is gone, they are recorded as current.
  open_for_write.clear();
  ASSERT_THAT(RefreshAttrsFromFd(ctx_, request_, file, owned), IsOk());
  EXPECT_THAT(GetAttr(ctx_, file),
              IsOkAndHolds(testing::Field(&CachedAttr::valid, true)));
  ctx_.open_for_write = nullptr;
}

// A descriptor whose statx fails tells nothing, and the row stays as it is.
TEST_F(BackingTest, AttrsThatCannotBeReadChangeNothing) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, file));
  EXPECT_EQ(
      StatusToErrno(RefreshAttrsFromFd(ctx_, request_, file, FileDescriptor())),
      EBADF);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, file));
  EXPECT_EQ(after.valid, before.valid);
  EXPECT_EQ(after.st.st_size, before.st.st_size);
}

// --- Out-of-band change detection (step 4.6) ---------------------------------

// Coarse kernel timestamps can make a change made right after the previous
// one leave mtime/ctime unchanged; waiting a few ticks makes the out-of-band
// changes below observable through the timestamps too.
void WaitForNextTimestamp() {
  // 30 ms, three ticks of the slowest clock: CONFIG_HZ is 100 at least.
  constexpr int64_t kThreeTicksNanoseconds = 30'000'000;
  struct timespec ts = {.tv_sec = 0, .tv_nsec = kThreeTicksNanoseconds};
  EXPECT_THAT(syscalls::nanosleep(ts), IsOk());
}

// Expects exactly `times` "out-of-band" warnings while it is alive, and
// allows any other log line.
class OutOfBandLog {
 public:
  explicit OutOfBandLog(int times)
      : log_(absl::MockLogDefault::kIgnoreUnexpected) {
    EXPECT_CALL(log_, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log_,
                Log(absl::LogSeverity::kWarning, _, HasSubstr("out-of-band")))
        .Times(times);
    log_.StartCapturingLogs();
  }

 private:
  absl::ScopedMockLog log_;
};

TEST_F(BackingTest, OpenNodeDetectsOutOfBandChmod) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  WaitForNextTimestamp();
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Path("file"), 0600, 0), IsOk());
  {
    OutOfBandLog log(1);
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
    // Adopted, so a second open has nothing left to report.
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_mode, S_IFREG | 0600);
}

TEST_F(BackingTest, OpenNodeDetectsOutOfBandAppend) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  WaitForNextTimestamp();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd_owner,
      BackingOpenat(DirFd::kCwd, Path("file"), O_WRONLY | O_APPEND));
  ASSERT_THAT(BackingWrite(fd_owner, " world", 6), IsOkAndHolds(6u));
  ASSERT_THAT(syscalls::close(std::move(fd_owner)), IsOk());
  {
    OutOfBandLog log(1);
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  EXPECT_EQ(attr.st.st_size, 11);
  struct statx stx = StatPath(Path("file"));
  EXPECT_THAT(attr.times, TimeIs(&StatxTimeSet::mtime, TimeOf(stx.stx_mtime)));
}

TEST_F(BackingTest, OpenNodeDetectsOutOfBandTouch) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  constexpr time_t kLongAgo = 1'000'000'000;  // 2001-09-09T01:46:40Z
  struct timespec times[2] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                              {.tv_sec = kLongAgo, .tv_nsec = 0}};
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, Path("file"), times, 0), IsOk());
  {
    OutOfBandLog log(1);
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_PATH), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  EXPECT_THAT(attr.times, TimeIs(&StatxTimeSet::mtime,
                                 absl::FromUnixSeconds(times[1].tv_sec)));
}

TEST_F(BackingTest, OpenNodeDetectsANewFileInADirectory) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_THAT(ListAndProbe(ctx_, dir), IsOk());
  // Caches "newfile" as known absent.
  ASSERT_THAT(LookupOrPopulate(ctx_, request_, dir, "newfile"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  ASSERT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(true));
  WaitForNextTimestamp();
  WriteFixtureFile(Path("dir/newfile"), "new");
  {
    OutOfBandLog log(1);
    ASSERT_THAT(OpenNode(ctx_, request_, dir, O_RDONLY | O_DIRECTORY), IsOk());
    EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
    // Relisting finds it, without reporting `dir` (already adopted) or
    // its unchanged children again.
    ASSERT_THAT(ListAndProbe(ctx_, dir), IsOk());
    ASSERT_OK_AND_ASSIGN(LookupResult found,
                         LookupOrPopulate(ctx_, request_, dir, "newfile"));
    EXPECT_EQ(found.kind, LookupResult::Kind::kFound);
  }
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(true));
  EXPECT_THAT(Id("inner", dir), IsOk());
}

TEST_F(BackingTest, OpenNodeDetectsAnOutOfBandXattr) {
  if (!xattrs_supported_) GTEST_SKIP() << "no user xattrs here";
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(ListXattrs(ctx_, file),
              IsOkAndHolds(Optional(ElementsAre("user.test"))));
  WaitForNextTimestamp();
  ASSERT_THAT(SetUserXattr(Path("file"), "user.added", "x"), IsOk());
  {
    OutOfBandLog log(1);
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
  }
  EXPECT_THAT(ListXattrs(ctx_, file), IsOkAndHolds(std::nullopt));
  ASSERT_THAT(RefreshXattrs(ctx_, request_, file), IsOk());
  ASSERT_OK_AND_ASSIGN(std::optional<std::vector<std::string>> names,
                       ListXattrs(ctx_, file));
  ASSERT_TRUE(names.has_value());
  EXPECT_THAT(*names, Contains("user.added"));
  EXPECT_THAT(GetXattr(ctx_, file, "user.added"),
              IsOkAndHolds(Optional(std::string("x"))));
}

TEST_F(BackingTest, RepopulationDetectsAnOutOfBandChangeOnce) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  WaitForNextTimestamp();
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Path("file"), 0600, 0), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  {
    OutOfBandLog log(1);
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
  }
  EXPECT_THAT(GetAttr(ctx_, file),
              IsOkAndHolds(testing::Field(
                  &CachedAttr::st,
                  testing::Field(&StatFields::st_mode, S_IFREG | 0600))));
}

TEST_F(BackingTest, UnchangedNodesReportNothing) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  ASSERT_THAT(ListAndProbe(ctx_, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, file));
  WaitForNextTimestamp();
  {
    OutOfBandLog log(0);
    ASSERT_THAT(OpenNode(ctx_, request_, file, O_RDONLY), IsOk());
    ASSERT_THAT(OpenNode(ctx_, request_, dir, O_RDONLY | O_DIRECTORY), IsOk());
    ASSERT_THAT(OpenNode(ctx_, request_, link, O_PATH | O_NOFOLLOW), IsOk());
    ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, file));
  EXPECT_TRUE(after.valid);
  if (!before.times.has_value()) FAIL() << "the row has no times";
  EXPECT_THAT(after.times, TimeIs(&StatxTimeSet::ctime, before.times->ctime));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(true));
  EXPECT_THAT(ListXattrs(ctx_, file), IsOkAndHolds(Optional(_)));
}

// A fresh statx whose atime alone is no time (a nanosecond field of a
// second or more): the warning names the atime as not a time, and not the
// mtime or ctime, which are times and agree with the row; the row is left
// unknown, since such a statx is never cached.
TEST_F(BackingTest, ReconcileNamesOnlyTheTimeThatIsNoTime) {
  constexpr uint32_t kNotATimeNanoseconds = 1'000'000'000;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(CachedAttr cached, GetAttr(ctx_, file));
  ASSERT_TRUE(cached.valid);
  struct statx fresh = StatPath(Path("file"));
  fresh.stx_atime.tv_nsec = kNotATimeNanoseconds;
  {
    absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
    EXPECT_CALL(log, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log,
                Log(absl::LogSeverity::kWarning, _,
                    AllOf(HasSubstr("out-of-band"), HasSubstr("atime "),
                          HasSubstr(".1000000000)"), Not(HasSubstr("mtime")),
                          Not(HasSubstr("ctime")))))
        .Times(1);
    log.StartCapturingLogs();
    ASSERT_THAT(ReconcileAttrs(ctx_, BeginFill(ctx_), file, cached, fresh),
                IsOk());
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, file));
  EXPECT_FALSE(after.valid) << "a statx with a time that is no time is not "
                               "adopted";
}

// Runs `change` once, right before the first probe of a name.
class ChangeAtTheFirstProbe final : public ProtocolEvents {
 public:
  explicit ChangeAtTheFirstProbe(absl::AnyInvocable<void() &&> change)
      : change_(std::move(change)) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*site*/) override {
    if (change_ && what == "ProbeChild") {
      std::exchange(change_, nullptr)();
    }
  }

 private:
  absl::AnyInvocable<void() &&> change_;
};

// Nor are the xattrs that a lookup read of a file while one of them changed.
TEST_F(BackingTest, ALookupRecordsNoXattrsAMutationOvertook) {
  AssertMayWaitForDisk();
  ASSERT_TRUE(xattrs_supported_);
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  std::string names[] = {"file"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, names), IsOk());
  ChangeAtTheFirstProbe change(
      [&] { EXPECT_THAT(BeginXattrChange(ctx_, file, "user.test"), IsOk()); });
  ctx_.events = &change;
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  ctx_.events = &NoProtocolEvents();
  EXPECT_THAT(ListXattrs(ctx_, file), IsOkAndHolds(std::nullopt));
}

// Whether a descriptor of inode `ino` was open when the last transaction began.
class HeldAtTransaction final : public ProtocolEvents {
 public:
  explicit HeldAtTransaction(uint64_t ino) : ino_(ino) {}
  void SqliteTransaction(bool /*durable*/) override {
    absl::StatusOr<std::vector<std::string>> fds =
        ListDirectory("/proc/self/fd");
    ASSERT_THAT(fds, IsOk());
    held_last_ = absl::c_any_of(*fds, [this](std::string_view fd) {
      absl::StatusOr<struct statx> stx =
          BackingStatx(DirFd::Cwd(), absl::StrCat("/proc/self/fd/", fd), 0,
                       STATX_INO | STATX_TYPE);
      return stx.ok() && stx->stx_ino == ino_ && S_ISREG(stx->stx_mode);
    });
  }
  bool held_last() const { return held_last_; }

 private:
  uint64_t ino_;
  bool held_last_ = false;
};

// A probe keeps its object open until its row is in the cache, by name or by
// number. So the object has its inode number until then, and a row of another
// object with that number is an older one's: UpsertInode takes it out.
// No proof: none was tried of a lookup whole. //tools/parser_proof proves parts
// of it against stand-ins for RecordByNumber (lookup_stubs.cc) and for the
// probes and their records (probe_stubs.cc, listing_stubs.cc), since SQLite and
// the descriptor table are below both; what is held across them shows here.
TEST_F(BackingTest, AProbedObjectIsHeldWhileItIsRecorded) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  std::string names[] = {"file"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, names), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file));
  HeldAtTransaction by_name(attr.backing_ino);
  db_.set_observer(&by_name);
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  HeldAtTransaction by_number(attr.backing_ino);
  db_.set_observer(&by_number);
  EXPECT_THAT(RecordByNumber(ctx_, request_, ProcDir(), file), IsOk());
  db_.set_observer(nullptr);
  EXPECT_TRUE(by_name.held_last()) << "by its name";
  EXPECT_TRUE(by_number.held_last()) << "by its number";
}

// Birth-time design note T3 (C1c): the listing's compare of a child row
// (RecordChild) is BtimesAgree, so a row whose birth time is unknown still
// gets an out-of-band mtime change reconciled: the negative dentry inside is
// forgotten. Today the compare reads the raw fields, calls the unknown row
// and the reply different, and skips ReconcileAttrs.
TEST_F(BackingTest, ListingReconcilesARowWithAnUnknownBirthTime) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  // The row's birth time, unknown: the columns are NULL (schema v7).
  ASSERT_THAT(db_.ExecScript(absl::StrCat(
                  "UPDATE inodes SET btime_s = NULL, btime_ns = NULL WHERE"
                  " id = ",
                  dir)),
              IsOk());
  ASSERT_THAT(SetNegative(ctx_, dir, "gone"), IsOk());
  WaitForNextTimestamp();
  WriteFixtureFile(Path("dir/appeared"), "x");
  // (A first listing probes no name that is known.)
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  // The reconcile forgot the negative dentry and marked `dir` incomplete,
  // so the name reads unknown; today it is still cached absent.
  EXPECT_THAT(CachedLookup(ctx_, dir, "gone"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

// --- Durability: sync points and recovery (step 4.10) -----------------------

TEST_F(BackingTest, SyncBackingClearsTheDirtySetExceptOpenWriters) {
  AssertMayWaitForDisk();
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId hl1, Id("hl1"));
  ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());
  ASSERT_THAT(BeginCreate(ctx_, kRootInode, "new"), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, hl1), IsOk());
  ASSERT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::UnorderedElementsAre(
                                   file, kRootInode, hl1)));

  // hl1 still has a writable open: the kernel may keep writing to it after
  // the sync, so it stays dirty.
  absl::flat_hash_set<int64_t> open_for_write = {hl1};
  ctx_.open_for_write = &open_for_write;
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::ElementsAre(hl1)));
  EXPECT_FALSE(ctx_.dirty.any) << "none a point could clear";
  EXPECT_TRUE(ctx_.dirty.durable.empty());

  open_for_write.clear();
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
  ctx_.open_for_write = nullptr;
}

// The time is for a line of the log alone: without a clock, from the beginning
// or by the end, the sync is made all the same.
TEST_F(BackingTest, SyncBackingNeedsNoClock) {
  AssertMayWaitForDisk();
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  for (const std::vector<ClockReading> &reads :
       {std::vector<ClockReading>{ClockReading::Failed(EPERM),
                                  absl::UnixEpoch()},
        {absl::UnixEpoch(), ClockReading::Failed(EPERM)}}) {
    ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());
    testing::MockFunction<ClockReading()> clock;
    testing::InSequence in_order;
    for (ClockReading read : reads) {
      EXPECT_CALL(clock, Call()).WillOnce(testing::Return(read));
    }
    ctx_.now = [&clock] { return clock.Call(); };
    EXPECT_THAT(SyncBacking(ctx_, request_), IsOk());
    EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
  }
}

// A start goes on with the dirty table's clock from the largest seq the
// last run left (RecoverDirty), so that a row that run stamped late is in
// this run's first sync point's snapshot and goes with it; started at 0,
// the clock would keep such a row past every sync point until it caught
// up.
TEST_F(BackingTest, AStartGoesOnWithTheLastRunsDirtyClock) {
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  // chosen: a seq past any this test's few marks reach.
  constexpr int64_t kLateSeq = 1000;
  ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO dirty (inode, seq) VALUES (",
                                    file, ", ", kLateSeq, ")")),
              IsOk());
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// formal/ finding sync_during_mutation: a sync point that runs between a
// mutation's phase 1 and its backing syscall must not drop the mutation's
// dirty rows. The syncfs ran before the syscall, so it did not make the
// syscall durable; if the dirty row went, a power loss that kept phase 3
// and lost the syscall would leave the cache ahead with nothing for
// recovery to forget. (Unreachable while dcfs is single-threaded; real
// under coroutines, where a sync point can run while a request waits on
// its syscall.)
TEST_F(BackingTest, SyncPointKeepsAMutationInFlightDirty) {
  AssertMayWaitForDisk();
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  ASSERT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));

  // Phase 1 of a mkdir of "new" in the root.
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginCreate(ctx_, kRootInode, "new"));
  // A sync point now: the mkdir has not been issued yet.
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::ElementsAre(kRootInode)));
  EXPECT_TRUE(ctx_.dirty.any);

  // Phase 2 and phase 3.
  absl::StatusOr<FileDescriptor> parent =
      OpenNode(ctx_, request_, kRootInode, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  ASSERT_THAT(parent, IsOk());
  const Credentials root{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  ASSERT_THAT(MkdirAt(ctx_, request_, none_, root, *parent, "new", 0755),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      NewChild child,
      RecordNewChild(ctx_, request_, mutation, kRootInode, *parent, "new"));
  mutation.End();
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "new"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  // Still dirty, the new child too: no syncfs since the mkdir.
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::UnorderedElementsAre(
                                   kRootInode, child.id)));

  // The next sync point covers the mkdir: now both may go.
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
}

// Birth-time design note T20 (C7): the start's root check refuses a cache
// whose root row holds another known birth time than the source's, with
// the same inode number, generation and handle: the swapped-in backing
// is another object.
TEST_F(BackingTest, StartRefusesARootWithAnotherBirthTime) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, fd));
  ASSERT_THAT(root.btime, Optional(_)) << "the source reports no birth time";
  ASSERT_THAT(Migrate(db_, root), IsOk());
  ASSERT_THAT(
      db_.ExecScript(absl::StrCat(
          "UPDATE inodes SET btime_s = btime_s + 1 WHERE id = ", kRootInode)),
      IsOk());
  EXPECT_THAT(Migrate(db_, root),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// The root check's other branches: a generation of 0 on either side is unknown
// and agrees, two known generations must be equal, a handle that differs is
// refused, and the refusal names an unknown birth time as such. The last two
// reach the check's error returns.
class RootCheckTest : public BackingTest {
 protected:
  static constexpr uint64_t kGen = 5;
  static constexpr uint64_t kOtherGen = 6;

  void SetUp() override {
    BackingTest::SetUp();
    ASSERT_OK_AND_ASSIGN(
        fd_, BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(root_, ProbeRoot(ctx_, request_, fd_));
  }

  absl::Status Check() { return Migrate(db_, root_); }

  // Foreign keys are off in the script that writes what dcfs never would
  // (a deleted root), as fsck_test does.
  void Sql(const std::string &sql) {
    ASSERT_THAT(db_.ExecScript(sql), IsOk()) << sql;
  }

  FileDescriptor fd_;
  RootIdentity root_;
};

TEST_F(RootCheckTest, GenerationsOfZeroAgreeWithAnything) {
  Sql(absl::StrCat("UPDATE inodes SET backing_gen = 0 WHERE id = ",
                   kRootInode));
  root_.backing_gen = kGen;
  EXPECT_THAT(Check(), IsOk());
  Sql(absl::StrCat("UPDATE inodes SET backing_gen = ", kGen,
                   " WHERE id = ", kRootInode));
  root_.backing_gen = 0;
  EXPECT_THAT(Check(), IsOk());
}

TEST_F(RootCheckTest, KnownGenerationsMustBeEqual) {
  Sql(absl::StrCat("UPDATE inodes SET backing_gen = ", kGen,
                   " WHERE id = ", kRootInode));
  root_.backing_gen = kGen;
  EXPECT_THAT(Check(), IsOk());
  root_.backing_gen = kOtherGen;
  EXPECT_THAT(Check(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                HasSubstr("different source directory")));
}

TEST_F(RootCheckTest, AnotherHandleIsRefused) {
  Sql(absl::StrCat("UPDATE inodes SET handle = X'0102030405060708' WHERE id = ",
                   kRootInode));
  EXPECT_THAT(Check(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                HasSubstr("different source directory")));
}

TEST_F(RootCheckTest, ARefusalNamesAnUnknownBirthTime) {
  root_.btime = std::nullopt;
  // Unknown birth times agree, so the inode is what differs.
  Sql(
      absl::StrCat("UPDATE inodes SET btime_s = NULL, btime_ns = NULL, "
                   "backing_ino = backing_ino + 1 WHERE id = ",
                   kRootInode));
  EXPECT_THAT(Check(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                HasSubstr("birth time unknown")));
}

TEST_F(RootCheckTest, ARefusalNamesTheBirthTimesItKnows) {
  ASSERT_THAT(root_.btime, Optional(_)) << "the source reports no birth time";
  Sql(
      absl::StrCat("UPDATE inodes SET backing_ino = backing_ino + 1 "
                   "WHERE id = ",
                   kRootInode));
  EXPECT_THAT(Check(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                Not(HasSubstr("birth time unknown"))));
}

// An attribute of the root's row that is out of range does not keep the cache
// from being mounted: the check reads only the identity, and InitRoot then
// records the attributes anew.
TEST_F(RootCheckTest, ARootAttributeOutOfRangeIsRecordedAnew) {
  constexpr int64_t kNoUid = int64_t{UINT32_MAX} + 1;
  Sql(absl::StrCat("UPDATE inodes SET uid = ", kNoUid,
                   " WHERE id = ", kRootInode));
  ASSERT_THAT(GetAttr(ctx_, kRootInode),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Check(), IsOk());
  ASSERT_THAT(InitRoot(ctx_, request_, std::move(fd_)), IsOk());
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

TEST_F(RootCheckTest, ARootRowThatCannotBeQueriedIsAnError) {
  Sql("ALTER TABLE inodes DROP COLUMN ctime_ns;");
  EXPECT_THAT(Check(), StatusIs(absl::StatusCode::kInternal,
                                HasSubstr("no such column: ctime_ns")));
}

// The names that a recovery forgets are read before it forgets any.
TEST_F(BackingTest, StartRunNeedsTheNamesThatItForgets) {
  ASSERT_THAT(db_.Exec("ALTER TABLE dentries RENAME TO moved"), IsOk());
  EXPECT_THAT(StartRun(ctx_, request_, "boot-1", kMountId),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("no such table: dentries")));
  ASSERT_THAT(db_.Exec("ALTER TABLE moved RENAME TO dentries"), IsOk());
  EXPECT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
}

TEST_F(BackingTest, StartRunRecoversTheDirtySetAfterAnUncleanShutdown) {
  AssertMayWaitForDisk();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_OK_AND_ASSIGN(InodeId inner, Id("inner", dir));
  ASSERT_OK_AND_ASSIGN(InodeId hl1, Id("hl1"));
  auto valid = [&](InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    return attr.ok() && attr->valid;
  };

  // A fresh cache: nothing to recover, and the run is now marked running.
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot-1"))));
  EXPECT_THAT(GetMountId(db_), IsOkAndHolds(Optional(kMountId)));
  EXPECT_FALSE(ctx_.dirty.any);
  EXPECT_TRUE(valid(file));

  // A mutation's phase 1 and phase 3 both committed, then the daemon (or
  // the machine) died before any sync point.
  ASSERT_THAT(BeginRemove(ctx_, dir, "inner", inner), IsOk());
  ASSERT_THAT(RefreshAttrs(ctx_, request_, dir), IsOk());
  ASSERT_THAT(RefreshAttrs(ctx_, request_, inner), IsOk());
  ASSERT_THAT(SetNegative(ctx_, dir, "inner"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());
  ASSERT_TRUE(valid(dir));
  ASSERT_TRUE(valid(inner));

  {
    absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
    EXPECT_CALL(log, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, _,
                         testing::AllOf(HasSubstr("recovered 2 dirty"),
                                        HasSubstr("machine rebooted"))));
    log.StartCapturingLogs();
    ASSERT_THAT(StartRun(ctx_, request_, "boot-2", kMountId), IsOk());
  }
  // Exactly the dirty entries are unknown; everything else stays warm.
  EXPECT_FALSE(valid(dir));
  EXPECT_FALSE(valid(inner));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(CachedLookup(ctx_, dir, "inner"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_TRUE(valid(file));
  EXPECT_TRUE(valid(hl1));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "file"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  // The dirty entries stay dirty until Startup has probed their rows (step
  // 12.6b): StartRun returns them for that.
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(testing::UnorderedElementsAre(dir, inner)));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot-2"))));

  // And the truth is re-read from the backing filesystem: inner still
  // exists there (the phase 2 unlink never ran in this test).
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, dir, "inner"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

// docs/design.md "Logging": a start says how the last run ended and what
// recovery did, a sync point says what it cleared, and a clean shutdown
// says so, all at INFO and once.
TEST_F(BackingTest, TheLifecycleIsLoggedAtInfo) {
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(_, _, _)).Times(AnyNumber());
  EXPECT_CALL(log, Log(absl::LogSeverity::kInfo, _,
                       HasSubstr("recovery: the last run ended")))
      .Times(1);
  EXPECT_CALL(
      log, Log(absl::LogSeverity::kInfo, _, HasSubstr("sync point: cleared ")))
      .Times(1);
  EXPECT_CALL(log,
              Log(absl::LogSeverity::kInfo, _, HasSubstr("shutdown: clean")))
      .Times(1);
  log.StartCapturingLogs();
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  ASSERT_THAT(SyncBacking(ctx_, request_), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
}

// From now on each write of `db`'s to a file of its fails: to the database's
// (SQLITE_FCNTL_FILE_POINTER) or to the log's (SQLITE_FCNTL_JOURNAL_POINTER).
void FailWritesTo(sqlite3::Connection &db, int which_file) {
  sqlite3_file *absl_nullable file = nullptr;
  ASSERT_EQ(sqlite3_file_control(db.Get(), "main", which_file,
                                 static_cast<void *>(&file)),
            SQLITE_OK);
  // The file uses it until the connection's close.
  static sqlite3_io_methods failing;
  failing = *file->pMethods;
  failing.xWrite = [](sqlite3_file *absl_nonnull, const void *absl_nonnull, int,
                      sqlite3_int64) { return SQLITE_IOERR_WRITE; };
  file->pMethods = &failing;
}

TEST_F(BackingTest, FinishRunMarksACleanShutdown) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());

  // A writable open still outstanding: its entry stays dirty, so the
  // shutdown is not clean.
  absl::flat_hash_set<int64_t> open_for_write = {file};
  ctx_.open_for_write = &open_for_write;
  EXPECT_THAT(FinishRun(ctx_), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));

  open_for_write.clear();
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  // The stop makes no sync: the row stays, for the next start to carry.
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(file)));
  ctx_.open_for_write = nullptr;

  // The next start, on the same boot and mount, carries it and warns of
  // nothing.
  {
    absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
    EXPECT_CALL(log, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, _,
                         HasSubstr("did not shut down cleanly")))
        .Times(0);
    log.StartCapturingLogs();
    ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  }

  // Nor is a stop clean whose flag cannot be written.
  ASSERT_NO_FATAL_FAILURE(FailWritesTo(db_, SQLITE_FCNTL_JOURNAL_POINTER));
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// A run that died may have been told of a failed write and not have marked it,
// so what it wrote needs as much as a failed file; after a clean stop, no more
// than before.
TEST_F(BackingTest, AWrittenFileOfARunThatDiedNeedsWhatAFailedOneDoes) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  InodeId ids[] = {file};
  for (bool died : {false, true}) {
    ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
    ASSERT_THAT(MarkDirty(ctx_, ids, DirtyNeeds::kWritten), IsOk());
    if (!died) {
      ASSERT_THAT(FinishRun(ctx_), IsOk());
    }
    ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
    ASSERT_OK_AND_ASSIGN(sqlite3::Statement * row,
                         db_.Prepared("SELECT needs FROM dirty"));
    ASSERT_THAT(row->Step(), IsOkAndHolds(true));
    EXPECT_EQ(static_cast<DirtyNeeds>(row->Column<int64_t>(0)),
              died ? DirtyNeeds::kFailed : DirtyNeeds::kWritten);
    ASSERT_THAT(row->Step(), IsOkAndHolds(false));
  }
}

// The stop makes no checkpoint: the clean flag's commit puts every commit
// before it on the disk, and the next start reads them in the log. So a stop is
// clean too while an administrator's sqlite3 session reads the cache, and when
// SQLite's own checkpoint, at the close of the last connection, fails.
// No proof: none was tried, as the log is SQLite's, and so is what reads it.
TEST_F(BackingTest, TheNextStartReadsTheLogThatAStopLeft) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  for (bool is_read : {true, false}) {
    SCOPED_TRACE(is_read);
    ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
    ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());
    std::optional<sqlite3::Connection> reader;
    if (is_read) {
      ASSERT_OK_AND_ASSIGN(reader,
                           sqlite3::ConnectionFactory{.path = DbPath()}.Open());
      ASSERT_THAT(reader->Exec("BEGIN"), IsOk());
      ASSERT_THAT(reader->Exec("SELECT count(*) FROM sqlite_master"), IsOk());
    }
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    if (!is_read) {
      ASSERT_NO_FATAL_FAILURE(FailWritesTo(db_, SQLITE_FCNTL_FILE_POINTER));
    }
    EXPECT_THAT(db_.Close(), IsOk());
    ASSERT_OK_AND_ASSIGN(
        struct stat log,
        BackingFstatat(DirFd::kCwd, absl::StrCat(DbPath(), "-wal"), 0));
    EXPECT_GT(log.st_size, 0);

    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = DbPath()}.Open());
    EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
    EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(file)));
  }
}

// --- A backing ext4 that stopped on an error --------------------------------

// The source on an ext4 of its own: the test's second disk (dcfs/BUILD.bazel,
// backing_test's `disks`), mounted errors=remount-ro, which a test may stop
// the way ext4 stops on an error it meets, leaving TEST_TMPDIR's disk alone.
class StoppedExt4Test : public BackingTest {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_point_,
                         syscalls::mkdtemp("/tmp/stopped_ext4_XXXXXX"));
    // commit=2147483: the journal commits when asked, not by its timer;
    // no_prefetch_block_bitmaps: no background reads after the mount, so
    // that the disk's counts do not depend on how long the test ran
    // (bedrock's testutil.c, cmd_mount_long_commit, has the bounds).
    ASSERT_THAT(BackingMount("/dev/vdc", mount_point_, "ext4", 0,
                             "errors=remount-ro,commit=2147483,"
                             "no_prefetch_block_bitmaps"),
                IsOk());
    mounted_ = true;
    BackingTest::SetUp();
  }

  void TearDown() override {
    BackingTest::TearDown();
    // The source's mount fd holds the superblock: closed first, so that the
    // unmount ends it and a later mount of the disk gets a new one.
    mounts_ = MountFds();
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  std::string SourceParent(std::string_view /*tmpdir*/) const override {
    return mount_point_;
  }

  // ext4_error, what ext4 calls on an error it meets (a failed metadata
  // write, a corrupt block), through its sysfs trigger (fs/ext4/sysfs.c:118
  // trigger_test_error, Linux v7.3-rc7). Under errors=remount-ro it stops the
  // filesystem: Linux 6.12 sets the shutdown flag FS_IOC_SHUTDOWN sets, not
  // SB_RDONLY (fs/ext4/super.c:703-704 at v6.12), 6.15 and later its
  // emergency_ro flag (fs/ext4/super.c:748).
  static void Stop() {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor trigger,
        BackingOpenat(DirFd::kCwd, "/sys/fs/ext4/vdc/trigger_fs_error",
                      O_WRONLY));
    constexpr std::string_view kMessage = "backing_test: stop";
    ASSERT_THAT(BackingWrite(trigger, kMessage.data(), kMessage.size()),
                IsOkAndHolds(kMessage.size()));
  }

  std::string mount_point_;
  bool mounted_ = false;
};

// A sync point over a stopped ext4 keeps the dirty set: what the dirty rows
// stand for may never reach the disk, and the remount that makes the
// filesystem usable again takes it back. Linux 6.12's ext4 answers syncfs
// with success once stopped (fs/ext4/super.c:6303-6304 at v6.12; 6.13 made
// it fail), so that success says nothing. The stop looks at nothing of the
// backing and is clean; the start after the remount, over another instance
// of the filesystem (a new unique mount id), recovers the rows
// (known_bugs/start_trusts_new_instance).
TEST_F(StoppedExt4Test, ASyncPointKeepsTheDirtySetAndTheRemountRecoversIt) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());
  WriteFixtureFile(Path("file"), "changed");  // In the page cache only.
  ASSERT_NO_FATAL_FAILURE(Stop());

  EXPECT_THAT(SyncBacking(ctx_, request_), Not(IsOk()));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(file)));
  EXPECT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  EXPECT_THAT(StartRun(ctx_, request_, "boot-1", kMountId + 1),
              IsOkAndHolds(Field(&RowsToRecover::mutated, ElementsAre(file))));
}

// A failed sync point forgets which dirty rows are durable, as a successful
// one does (formal/dcfs_sync.tla's S2: SyncKeepsDurable is FALSE, failed
// steps or not). Context::dirty.durable is memory, not the table: kept
// across failures, it grows by every inode a phase 1 marks for as long as
// the backing cannot be synced, with no bound (row F150).
TEST_F(StoppedExt4Test, AFailedSyncPointEmptiesTheKnownDurableRows) {
  AssertMayWaitForDisk();
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(StartRun(ctx_, request_, "boot-1", kMountId), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, file), IsOk());
  ASSERT_THAT(ctx_.dirty.durable, Contains(testing::Key(file)));
  ASSERT_NO_FATAL_FAILURE(Stop());

  ASSERT_THAT(SyncBacking(ctx_, request_), Not(IsOk()));
  EXPECT_THAT(ctx_.dirty.durable, testing::IsEmpty());
}

// --- The clone of SOURCE (CloneSource) -------------------------------------

// What a caller's place is: its mount namespace's /proc inode, its root's
// device and inode, and its working directory.
struct Place {
  ino_t ns = 0;
  dev_t root_dev = 0;
  ino_t root_ino = 0;
  std::string cwd;
  friend bool operator==(const Place &, const Place &) = default;
};
absl::StatusOr<Place> Here() {
  ASSIGN_OR_RETURN(struct stat ns,
                   BackingFstatat(DirFd::kCwd, "/proc/thread-self/ns/mnt"));
  ASSIGN_OR_RETURN(struct stat root, BackingFstatat(DirFd::kCwd, "/"));
  ASSIGN_OR_RETURN(std::string cwd, syscalls::getcwd());
  return Place{.ns = ns.st_ino,
               .root_dev = root.st_dev,
               .root_ino = root.st_ino,
               .cwd = std::move(cwd)};
}

// A write the filesystem takes a part of is answered with that part, as a
// write(2) of it is: the bytes are in the file, and a caller told of an error
// would write them again. Real, on a tmpfs with room for some of the pages.
TEST_F(BackingTest, AWriteOfWhichAPartFitsIsAShortWrite) {
  AssertMayWaitForDisk();
  constexpr size_t kPageBytes = 4096;
  constexpr size_t kFits = 3 * kPageBytes;
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("small"), 0755), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", Path("small"), "tmpfs", 0,
                           absl::StrCat("size=", kFits).c_str()),
              IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("small"), 0), IsOk());
  };
  std::string data(2 * kFits, 'a');
  Credentials root{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, Path("small/file"), O_CREAT | O_RDWR, 0600));
    EXPECT_THAT(WriteFile(none_, root, file, data, 0, FileIo::kBuffered),
                IsOkAndHolds(kFits));
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file));
    EXPECT_EQ(st.st_size, kFits);
    EXPECT_EQ(StatusToErrno(
                  WriteFile(none_, root, file, data, kFits, FileIo::kBuffered)
                      .status()),
              ENOSPC);
    // The same of a mapping's pages is the error (FileIo).
    ASSERT_THAT(BackingFtruncate(file, 0), IsOk());
    EXPECT_EQ(
        StatusToErrno(
            WriteFile(none_, root, file, data, 0, FileIo::kWriteback).status()),
        ENOSPC);
    ASSERT_THAT(BackingFtruncate(file, 0), IsOk());
    data.resize(kFits);
    EXPECT_THAT(WriteFile(none_, root, file, data, 0, FileIo::kWriteback),
                IsOkAndHolds(kFits));
  }
}

// The clone shows the directory a mount below the source covers, not the
// mount: its own file and not the mount's, on the source's filesystem.
TEST_F(BackingTest, TheCloneServesTheDirectoryAMountBelowCovers) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("mp"), 0755), IsOk());
  WriteFixtureFile(Path("mp/covered"), "covered");
  ASSERT_THAT(BackingMount("tmpfs", Path("mp"), "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("mp"), 0), IsOk());
  };
  WriteFixtureFile(Path("mp/on_tmpfs"), "on tmpfs");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));

  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneSource(source));
  EXPECT_THAT(BackingFstatat(clone, "mp/covered"), IsOk());
  EXPECT_THAT(BackingFstatat(clone, "mp/on_tmpfs"),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(struct stat at_source, BackingFstat(source));
  ASSERT_OK_AND_ASSIGN(struct stat mp, BackingFstatat(clone, "mp"));
  EXPECT_EQ(mp.st_dev, at_source.st_dev);
}

// CloneSource entered a mount namespace of its own and came back: the
// caller's namespace (its /proc inode), root and working directory are the
// ones it had (formal/ident.tla, HostMountsKept).
TEST_F(BackingTest, TheCallerKeepsItsMountNamespace) {
  ASSERT_OK_AND_ASSIGN(Place before, Here());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(CloneSource(source), IsOk());
  EXPECT_THAT(Here(), IsOkAndHolds(before));
}

// SOURCE covered by a mount after dcfs opened it: its path now names the
// mount's root, another directory, so the clone is refused rather than made
// of what covers it.
TEST_F(BackingTest, ACloneOfACoveredSourceIsRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("covered"), 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, Path("covered"), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingMount("tmpfs", Path("covered"), "tmpfs", 0, nullptr),
              IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("covered"), 0), IsOk());
  };
  EXPECT_THAT(CloneSource(source),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("not the directory")));
}

class BindOverTheSourceTest
    : public BackingTest,
      public testing::WithParamInterface<bedrock::NamedInput<uint64_t>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(BindOverTheSourceTest, ACloneIsRefused) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingMount(source_.c_str(), source_, nullptr, MS_BIND, nullptr),
              IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
  };
  ASSERT_THAT(BackingMount(nullptr, source_, nullptr,
                           MS_REMOUNT | MS_BIND | GetParam().input, nullptr),
              IsOk());
  EXPECT_THAT(CloneSource(source),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("another mount of SOURCE")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, BindOverTheSourceTest,
    testing::Values(
        // SOURCE bound read-only over itself after dcfs opened it: the path
        // names the same directory on another mount, whose flags the clone
        // would take; it is refused, naming the flags.
        bedrock::NamedInput<uint64_t>{
            "ACloneOfAReadOnlyBindOverTheSourceIsRefused", MS_RDONLY},
        // The same with a nosymfollow bind (MS_NOSYMFOLLOW, which statvfs shows
        // as ST_NOSYMFOLLOW: fs/statfs.c:flags_by_mnt, Linux v6.18): every
        // per-mount flag tells the mounts apart, not only some.
        bedrock::NamedInput<uint64_t>{
            "ACloneOfANosymfollowBindOverTheSourceIsRefused", MS_NOSYMFOLLOW}),
    bedrock::CaseName());

// A known race, pinned (russ, 2026-12-15: "Just let the race exist, but add a
// test to show that the race is present"): an idmapped bind of SOURCE over
// itself, made after dcfs opened it, has the held mount's device, inode and
// f_flag (an idmap is no statvfs flag: fs/statfs.c:flags_by_mnt), so the
// clone is made of it and shows its mapped owners, which the held mount does
// not. The bind is an idmapped detached clone moved over SOURCE, as the
// kernel allows (fs/namespace.c:build_mount_idmapped, can_idmap_mount, Linux
// v6.18; ext4 has FS_ALLOW_IDMAP). A fix that closes the race fails this.
TEST_F(BackingTest, ACloneOfAnIdmappedBindOverTheSourceIsAccepted) {
  constexpr uid_t kRootOutside = 1000;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(kRootOutside));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor bind,
      syscalls::open_tree(DirFd::kCwd, source_, OPEN_TREE_CLONE));
  ASSERT_THAT(IdmapDetachedMount(bind, userns), IsOk());
  ASSERT_THAT(syscalls::move_mount(bind, "", DirFd::kCwd, source_,
                                   MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
  };
  // The open bind is a reference to the mount, which umount2 counts.
  ASSERT_THAT(syscalls::close(std::move(bind)), IsOk());

  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneSource(source));
  ASSERT_OK_AND_ASSIGN(struct stat held, BackingFstatat(source, "file"));
  ASSERT_OK_AND_ASSIGN(struct stat served, BackingFstatat(clone, "file"));
  EXPECT_EQ(held.st_uid, 0);
  EXPECT_EQ(served.st_uid, kRootOutside);
  EXPECT_EQ(served.st_gid, kRootOutside);
}

// SOURCE removed after dcfs opened it: its path ("... (deleted)") names
// nothing, the open's ENOENT.
TEST_F(BackingTest, ACloneOfARemovedSourceFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("gone"), 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, Path("gone"), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Path("gone"), AT_REMOVEDIR), IsOk());
  EXPECT_THAT(CloneSource(source), StatusIs(absl::StatusCode::kNotFound));
}

// Audit F7: after a failed create-family op, re-resolving its one name
// (DirCacheFS::ReresolveAfterFailure: LookupOrPopulate) must probe just
// that name, not relist the whole directory. A sibling whose attributes
// are unknown shows whether it was re-probed.
TEST_F(BackingTest, ReresolvingOneUnknownNameProbesOnlyThatName) {
  AssertMayWaitForDisk();
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, file), IsOk());
  // Phase 1 of `mkdir dir` (which will fail: EEXIST).
  ASSERT_THAT(BeginCreate(ctx_, kRootInode, "dir"), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "dir"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(Id("dir"), IsOkAndHolds(dir));
  ASSERT_OK_AND_ASSIGN(CachedAttr file_attr, GetAttr(ctx_, file));
  EXPECT_FALSE(file_attr.valid) << "the sibling was re-probed";
  // And a name that turns out not to exist is resolved absent.
  ASSERT_THAT(BeginCreate(ctx_, kRootInode, "nothere"), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode, "nothere"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  ASSERT_OK_AND_ASSIGN(file_attr, GetAttr(ctx_, file));
  EXPECT_FALSE(file_attr.valid) << "the sibling was re-probed";
}

// Audit F6: a directory whose own dentry is unknown (a rename's phase 1,
// an invalidation of its parent, crash recovery) still has a parent: it is
// resolved from the backing filesystem ("..") instead of reported missing
// (the FUSE layer used to answer ENOENT for "..", breaking readdir and NFS
// reconnection of that directory).
TEST_F(BackingTest, ParentOfAnUnknownDentryIsResolvedFromTheBacking) {
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("dir/sub"), 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("dir"));
  ASSERT_OK_AND_ASSIGN(InodeId sub, Id("sub", dir));
  EXPECT_THAT(ParentOf(ctx_, request_, sub, std::nullopt), IsOkAndHolds(dir));

  // The dentries unknown: resolved to the same rows.
  const std::string dir_name[] = {"dir"};
  const std::string sub_name[] = {"sub"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, dir_name), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, dir, sub_name), IsOk());
  EXPECT_THAT(ParentOf(ctx_, request_, dir, std::nullopt),
              IsOkAndHolds(kRootInode));
  EXPECT_THAT(ParentOf(ctx_, request_, sub, std::nullopt), IsOkAndHolds(dir));

  // The parent's row itself gone (its children's dentries with it): a new
  // row for the same backing directory, under the same nodeid.
  ASSERT_THAT(InvalidateInode(ctx_, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId parent,
                       ParentOf(ctx_, request_, sub, std::nullopt));
  EXPECT_EQ(parent, dir);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, parent));
  EXPECT_TRUE(S_ISDIR(attr.st.st_mode));
  EXPECT_EQ(attr.backing_ino, StatPath(Path("dir")).stx_ino);
  EXPECT_THAT(ParentOf(ctx_, request_, sub, std::nullopt),
              IsOkAndHolds(parent));
}

// --- Taking on the caller's identity (step 4.7) ------------------------------

// Modes of parent directories: everyone may create in it, and with the setgid
// or the sticky bit; its owner alone may; its group may too.
constexpr mode_t kForAll = 0777;
constexpr mode_t kSetgidForAll = 02777;
constexpr mode_t kStickyForAll = 01777;
constexpr mode_t kOwnerWrites = 0755;
constexpr mode_t kGroupWrites = 0770;
// A group that is not the callers' own.
constexpr gid_t kSharedGroup = 2000;

// A parent directory for the credential tests: `mode`, owned by root and
// group `gid`, opened as the create-family functions expect.
FileDescriptor MakeParent(const std::string &path, mode_t mode, gid_t gid) {
  EXPECT_THAT(BackingMkdirat(DirFd::kCwd, path, 0), IsOk());
  EXPECT_THAT(BackingFchownat(DirFd::kCwd, path, 0, gid, 0), IsOk());
  EXPECT_THAT(BackingFchmodat(DirFd::kCwd, path, mode, 0), IsOk());
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
  EXPECT_THAT(fd, IsOk());
  return fd.ok() ? *std::move(fd) : FileDescriptor();
}

// The thread is root again after every switch: fsuid/fsgid 0 and the
// supplementary groups it started with.
void ExpectRootAgain(const std::vector<gid_t> &groups) {
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(syscalls::fsgid(), 0u);
  EXPECT_THAT(GetGroups(), IsOkAndHolds(groups));
}

TEST_F(BackingTest, CreateFamilyRunsAsTheCaller) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  FileDescriptor parent = MakeParent(Path("pub"), kForAll, 0);
  const Credentials alice{
      .uid = 1000, .gid = 1000, .groups = {1000}, .capabilities = {}};

  ASSERT_THAT(MkdirAt(ctx_, request_, none_, alice, parent, "d", 0755), IsOk());
  ASSERT_THAT(
      MknodAt(ctx_, request_, none_, alice, parent, "p", S_IFIFO | 0644, 0),
      IsOk());
  ASSERT_THAT(SymlinkAt(ctx_, request_, none_, alice, parent, "l", "d"),
              IsOk());
  ASSERT_THAT(
      CreateAt(ctx_, request_, none_, alice, parent, "f", O_WRONLY, 0644),
      IsOk());
  for (const char *name : {"d", "p", "l", "f"}) {
    struct statx stx = StatPath(Path(absl::StrCat("pub/", name)));
    EXPECT_EQ(stx.stx_uid, 1000u) << name;
    EXPECT_EQ(stx.stx_gid, 1000u) << name;
  }
  ExpectRootAgain(groups);
}

TEST_F(BackingTest, CallerGetsNoFilesystemCapabilities) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  // Root's 0755 directory: root may create in it, the caller may not (no
  // CAP_DAC_OVERRIDE while fsuid is not 0).
  FileDescriptor parent = MakeParent(Path("rootonly"), kOwnerWrites, 0);
  const Credentials alice{
      .uid = 1000, .gid = 1000, .groups = {}, .capabilities = {}};
  EXPECT_EQ(ErrnoOf(MkdirAt(ctx_, request_, none_, alice, parent, "d", 0755)),
            EACCES);
  EXPECT_EQ(ErrnoOf(CreateAt(ctx_, request_, none_, alice, parent, "f",
                             O_WRONLY, 0644)
                        .status()),
            EACCES);
  ExpectRootAgain(groups);
  // ... and root is root again: the same mkdir now succeeds.
  const Credentials root{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  EXPECT_THAT(MkdirAt(ctx_, request_, none_, root, parent, "d", 0755), IsOk());
}

// Of a file that is there, the caller's own permissions count, and of anything
// else nothing is opened.
TEST_F(BackingTest, OpenFileAtOpensARegularFileAsTheCaller) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  constexpr uid_t kAlice = 1000;
  constexpr uid_t kBob = 1001;
  FileDescriptor parent = MakeParent(Path("pub"), kForAll, 0);
  Credentials alice{
      .uid = kAlice, .gid = kAlice, .groups = {}, .capabilities = {}};
  Credentials bob{.uid = kBob, .gid = kBob, .groups = {}, .capabilities = {}};
  ASSERT_THAT(
      CreateAt(ctx_, request_, none_, alice, parent, "f", O_WRONLY, 0600),
      IsOk());
  ASSERT_THAT(
      MknodAt(ctx_, request_, none_, alice, parent, "p", S_IFIFO | 0666, 0),
      IsOk());
  ASSERT_THAT(SymlinkAt(ctx_, request_, none_, alice, parent, "l", "f"),
              IsOk());
  auto open = [&](const Credentials &caller, std::string_view name) {
    return ErrnoOf(OpenFileAt(ctx_, request_, none_, caller, parent, name,
                              O_WRONLY,
                              /*kill_suidgid=*/false)
                       .status());
  };

  EXPECT_THAT(OpenFileAt(ctx_, request_, none_, alice, parent, "f", O_WRONLY,
                         /*kill_suidgid=*/false),
              IsOk());
  EXPECT_EQ(open(bob, "f"), EACCES);
  EXPECT_EQ(open(alice, "p"), EEXIST);
  EXPECT_EQ(open(alice, "l"), EEXIST);
  EXPECT_EQ(open(alice, "none"), ENOENT);
  ExpectRootAgain(groups);
}

// An open that empties a file takes setuid and setgid from it where the kernel
// says that the caller lacks CAP_FSETID, and leaves them where it does not say
// so: of root, which has the daemon's capabilities, and of another caller that
// /proc shows with that one.
// No proof: none was tried, as the claim is what the kernel does to the file.
// That a CREATE passes the kernel's word on is proved
// (make_open_file_that_fails, tools/parser_proof).
TEST_F(BackingTest, OpenFileAtTakesSetidBitsIfTheKernelSaysSo) {
  constexpr uid_t kAlice = 1000;
  constexpr mode_t kSetid = S_ISUID | S_ISGID;
  constexpr mode_t kProgram = 0755;
  FileDescriptor parent = MakeParent(Path("pub"), kForAll, 0);
  Credentials root{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  Credentials alice{
      .uid = kAlice, .gid = kAlice, .groups = {}, .capabilities = {}};
  alice.capabilities.Add(CAP_FSETID);
  for (const Credentials &caller : {root, alice}) {
    for (bool kill : {false, true}) {
      std::string name =
          absl::StrCat(kill ? "killed" : "kept", "_of_", caller.uid);
      SCOPED_TRACE(name);
      std::string file = Path(absl::StrCat("pub/", name));
      ASSERT_THAT(
          CreateAt(ctx_, request_, none_, caller, parent, name, O_WRONLY, 0600),
          IsOk());
      ASSERT_THAT(BackingFchmodat(DirFd::kCwd, file, kSetid | kProgram, 0),
                  IsOk());
      EXPECT_THAT(OpenFileAt(ctx_, request_, none_, caller, parent, name,
                             O_WRONLY | O_TRUNC, kill),
                  IsOk());
      ASSERT_OK_AND_ASSIGN(struct statx stx,
                           BackingStatx(DirFd::kCwd, file, 0, STATX_MODE));
      EXPECT_EQ(stx.stx_mode & ALLPERMS, kill ? kProgram : kSetid | kProgram);
    }
  }
}

TEST_F(BackingTest, CallerSupplementaryGroupsApply) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  FileDescriptor parent = MakeParent(Path("grp"), kGroupWrites, kSharedGroup);
  const Credentials member{.uid = 1000,
                           .gid = 1000,
                           .groups = {1000, kSharedGroup},
                           .capabilities = {}};
  const Credentials outsider{
      .uid = 1000, .gid = 1000, .groups = {1000}, .capabilities = {}};
  EXPECT_THAT(MkdirAt(ctx_, request_, none_, member, parent, "in", 0755),
              IsOk());
  EXPECT_EQ(
      ErrnoOf(MkdirAt(ctx_, request_, none_, outsider, parent, "out", 0755)),
      EACCES);
  ExpectRootAgain(groups);
}

TEST_F(BackingTest, SetgidParentGroupIsInherited) {
  FileDescriptor parent = MakeParent(Path("sgid"), kSetgidForAll, kSharedGroup);
  const Credentials alice{
      .uid = 1000, .gid = 1000, .groups = {1000}, .capabilities = {}};
  ASSERT_THAT(MkdirAt(ctx_, request_, none_, alice, parent, "d", 0755), IsOk());
  struct statx stx = StatPath(Path("sgid/d"));
  EXPECT_EQ(stx.stx_uid, 1000u);
  EXPECT_EQ(stx.stx_gid, kSharedGroup);
  EXPECT_EQ(stx.stx_mode & 07777, 02755);
}

TEST_F(BackingTest, CallerIdentityThatDoesNotTakeIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  FileDescriptor parent = MakeParent(Path("pub"), kForAll, 0);
  // -1 is what a request would carry for an id with no mapping; it is the
  // query form of setfsuid/setfsgid, not an id, so the wrapper refuses it
  // (EINVAL) before the kernel silently ignores it.
  const Credentials bad_uid{.uid = static_cast<uid_t>(-1),
                            .gid = 1000,
                            .groups = {},
                            .capabilities = {}};
  const Credentials bad_gid{.uid = 1000,
                            .gid = static_cast<gid_t>(-1),
                            .groups = {},
                            .capabilities = {}};
  EXPECT_EQ(ErrnoOf(MkdirAt(ctx_, request_, none_, bad_uid, parent, "d", 0755)),
            EINVAL);
  ExpectRootAgain(groups);
  EXPECT_EQ(ErrnoOf(MkdirAt(ctx_, request_, none_, bad_gid, parent, "d", 0755)),
            EINVAL);
  ExpectRootAgain(groups);
  EXPECT_FALSE(BackingFstatat(DirFd::kCwd, Path("pub/d")).ok());
}

TEST_F(BackingTest, UnlinkAndRenameHonorTheStickyBit) {
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, GetGroups());
  FileDescriptor sticky = MakeParent(Path("sticky"), kStickyForAll, 0);
  const Credentials alice{
      .uid = 1000, .gid = 1000, .groups = {}, .capabilities = {}};
  const Credentials bob{
      .uid = 1001, .gid = 1001, .groups = {}, .capabilities = {}};
  ASSERT_THAT(
      CreateAt(ctx_, request_, none_, bob, sticky, "bf", O_WRONLY, 0644),
      IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId dir, Id("sticky"));

  BackingCallNames calls;
  ctx_.events = &calls;
  EXPECT_EQ(ErrnoOf(UnlinkAt(ctx_, request_, none_, alice, dir, "bf", 0)),
            EPERM);
  EXPECT_THAT(calls.names, Contains("unlinkat"))
      << "a refused unlink still announces its syscall";
  EXPECT_EQ(ErrnoOf(RenameAt(ctx_, request_, none_, alice, dir, "bf", dir,
                             "stolen", 0)),
            EPERM);
  EXPECT_THAT(calls.names, Contains("renameat2"));
  EXPECT_THAT(RenameAt(ctx_, request_, none_, bob, dir, "bf", dir, "bf2", 0),
              IsOk());
  calls.names.clear();
  EXPECT_THAT(UnlinkAt(ctx_, request_, none_, bob, dir, "bf2", 0), IsOk());
  EXPECT_THAT(calls.names, Contains("unlinkat"));
  ctx_.events = &NoProtocolEvents();
  ExpectRootAgain(groups);
}

// The raw setgroups system call changes only the calling thread's groups
// (glibc's setgroups() would change every thread's), and setfsuid/setfsgid
// report the previous value, with -1 reading the current one back.
TEST(BackingCredentialsTest, SetgroupsIsPerThread) {
  absl::StatusOr<std::vector<gid_t>> original = GetGroups();
  ASSERT_THAT(original, IsOk());
  std::vector<gid_t> in_thread;
  std::vector<gid_t> in_main_meanwhile;
  std::thread([&] {
    const gid_t groups[] = {4242, 4243};
    ASSERT_THAT(syscalls::setgroups(groups), IsOk());
    absl::StatusOr<std::vector<gid_t>> mine = GetGroups();
    ASSERT_THAT(mine, IsOk());
    in_thread = *mine;
    // Read the main thread's groups from here, while this thread still
    // has its own: /proc/self/task/<main tid>/status is not this thread's.
    std::string status_path =
        absl::StrCat("/proc/self/task/", syscalls::getpid(), "/status");
    ASSERT_OK_AND_ASSIGN(std::string status_text,
                         ReadFileToString(status_path));
    for (std::string_view line : absl::StrSplit(status_text, '\n')) {
      if (!absl::ConsumePrefix(&line, "Groups:")) continue;
      for (std::string_view word :
           absl::StrSplit(line, ' ', absl::SkipWhitespace())) {
        uint32_t g = 0;
        ASSERT_TRUE(absl::SimpleAtoi(word, &g)) << word;
        in_main_meanwhile.push_back(static_cast<gid_t>(g));
      }
    }
  }).join();
  EXPECT_EQ(in_thread, (std::vector<gid_t>{4242, 4243}));
  std::vector<gid_t> sorted_original = *original;
  absl::c_sort(sorted_original);
  absl::c_sort(in_main_meanwhile);
  EXPECT_EQ(in_main_meanwhile, sorted_original);
  EXPECT_THAT(GetGroups(), absl_testing::IsOkAndHolds(*original));
}

// A name over the limit of every file system: NAME_MAX is 255.
constexpr size_t kOverNameMax = 256;

// A mount whose backing reports a short f_namelen (step 12.24): a name up to
// that is answered from a complete listing; a longer one always goes to the
// backing.
class NameLimitTest : public BackingTest {
 protected:
  static constexpr int64_t kNameLimit = 16;
  static constexpr size_t kOverTheLimit = 17;

  void SetUp() override {
    g_fake_namelen = kNameLimit;
    ASSERT_NO_FATAL_FAILURE(BackingTest::SetUp());
    WriteFixtureFile(Path(std::string(kOverTheLimit, 'e')), "long");
  }
  void TearDown() override {
    BackingTest::TearDown();
    g_fake_namelen.reset();
  }
};

TEST_F(NameLimitTest, NamesWithinTheLimitAreAnsweredFromTheCache) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  uint64_t before = ctx_.backing_calls;
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode,
                               std::string(kNameLimit, 'm')),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_EQ(ctx_.backing_calls, before);
}

TEST_F(NameLimitTest, LongerNamesGoToTheBackingEveryTime) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  for (int i = 0; i < 2; ++i) {
    // Present in the listing, yet not answered from the cache.
    uint64_t before = ctx_.backing_calls;
    EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode,
                                 std::string(kOverTheLimit, 'e')),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
    EXPECT_GT(ctx_.backing_calls, before) << "lookup " << i;
    // Over the real limit too: the backing's ENAMETOOLONG, never recorded.
    before = ctx_.backing_calls;
    absl::StatusOr<LookupResult> result = LookupOrPopulate(
        ctx_, request_, kRootInode, std::string(kOverNameMax, 'x'));
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(ErrnoOf(result.status()), ENAMETOOLONG) << result.status();
    EXPECT_GT(ctx_.backing_calls, before) << "lookup " << i;
  }
}

TEST_F(NameLimitTest, ALongNameInAnIncompleteDirectoryIsResolvedAlone) {
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  EXPECT_THAT(LookupOrPopulate(ctx_, request_, kRootInode,
                               std::string(kOverTheLimit, 'm')),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  // Nothing listed the directory.
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

// pjdfstest chmod/02.t: the backing's own answer for a name past its limit,
// from a complete listing.
TEST_F(BackingTest, NameBeyondTheBackingsLimitGetsItsEnametoolong) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  absl::StatusOr<LookupResult> result = LookupOrPopulate(
      ctx_, request_, kRootInode, std::string(kOverNameMax, 'x'));
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(ErrnoOf(result.status()), ENAMETOOLONG) << result.status();
}

// The startup's refusal of a /proc that is not procfs (a tmpfs mounted over
// it, say): dcfs would read no caller's credentials there.
TEST(ProcDirTest, OpenRefusesAProcThatIsNotProcfs) {
  g_fake_f_type = TMPFS_MAGIC;
  absl::StatusOr<ProcDir> opened = ProcDir::Open();
  g_fake_f_type.reset();
  EXPECT_THAT(opened, StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("/proc is not procfs")));
}

// Nor where the kernel does not say what it is, or self/status opens and
// cannot be read: the errno is kept.
TEST(ProcDirTest, OpenRefusesAProcItCannotAskAbout) {
  g_fail_fstatfs = true;
  absl::StatusOr<ProcDir> unasked = ProcDir::Open();
  g_fail_fstatfs = false;
  EXPECT_EQ(ErrnoOf(unasked.status()), EBADF) << unasked.status();
  g_fail_read = true;
  absl::StatusOr<ProcDir> unread = ProcDir::Open();
  g_fail_read = false;
  EXPECT_THAT(unread, StatusIs(absl::StatusCode::kFailedPrecondition,
                               AllOf(HasSubstr("/proc/self/status"),
                                     HasSubstr("EIO"))));
}

// What ProcDir::Open makes of a self/status that says `contents`.
absl::StatusOr<ProcDir> OpenWithStatus(std::string_view contents) {
  g_fake_contents = contents;
  absl::StatusOr<ProcDir> opened = ProcDir::Open();
  g_fake_contents.reset();
  return opened;
}

// The NSpid line decides: one that is no pids, or that shows another process
// alone, refuses the start; none, of a kernel without pid namespaces, does not.
TEST(ProcDirTest, OpenGoesByThePidsOfItsOwnStatus) {
  EXPECT_THAT(OpenWithStatus("NSpid:\tthree\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("an NSpid line that is not pids")));
  EXPECT_THAT(
      OpenWithStatus(absl::StrCat("NSpid:\t", syscalls::getpid() + 1, "\n")),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("not this pid namespace's")));
  EXPECT_THAT(OpenWithStatus("Name:\tdcfs\n"), IsOk());
}

// A stat file without a task's flags is not taken for a program's, nor an empty
// syscall file for a call's.
TEST(ProcDirTest, ACallIsReadOnlyFromFilesThatShowOne) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  for (std::string_view stat : {"7", "7 (a) S 1 1 1 0 -1 0"}) {
    // The next file read is empty.
    g_fake_contents = stat;
    absl::StatusOr<bool> chown = proc.IsInAChownOfNobodyNew(syscalls::getpid());
    g_fake_contents.reset();
    EXPECT_THAT(chown, StatusIs(absl::StatusCode::kInvalidArgument)) << stat;
  }
}

// How a child that ran ProcDir::Open exits (RefusalExit): 0 for the refusal
// Open owes, or what else it got.
constexpr int kRefused = 0;
constexpr int kOpened = 1;
constexpr int kOtherCode = 2;
constexpr int kOtherMessage = 3;
constexpr int kSetupFailed = 4;
// A grandchild's verdict was not kRefused, or it could not be waited for (its
// wait status is not passed on).
constexpr int kInnerNotRefused = 5;

// The wait status of a child that exited with `code`: the exit status is the
// status's second byte (glibc's bits/waitstatus.h, __WEXITSTATUS).
constexpr int ExitedWith(int code) {
  constexpr int kExitStatusShift = 8;
  return code << kExitStatusShift;
}

// kRefused if `opened` is FAILED_PRECONDITION naming `path` and the errno
// `error` (by name: the payload ErrnoToStatus gives a status, which the
// refusal's message keeps); otherwise what it is instead.
int RefusalExit(const absl::StatusOr<ProcDir> &opened, std::string_view path,
                int error) {
  if (opened.ok()) return kOpened;
  if (!absl::IsFailedPrecondition(opened.status())) return kOtherCode;
  std::string whole = absl::StrCat(opened.status());
  if (!absl::StrContains(whole, path) ||
      !absl::StrContains(whole, ErrnoToErrorName(error))) {
    return kOtherMessage;
  }
  return kRefused;
}

// The wait status of a child that runs `in_child` and exits with what it
// returns.
absl::StatusOr<int> WaitStatusOfChild(absl::FunctionRef<int()> in_child) {
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(in_child());
  int wait_status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status());
  return wait_status;
}

// A daemon with no descriptor left (here a descriptor limit of 0, so that
// the open of /proc fails with EMFILE) refuses to start, the errno kept.
TEST(ProcDirTest, OpenRefusesAProcItCannotOpen) {
  EXPECT_THAT(
      WaitStatusOfChild([] {
        if (!syscalls::setrlimit(RLIMIT_NOFILE, {.rlim_cur = 0, .rlim_max = 0})
                 .ok()) {
          return kSetupFailed;
        }
        return RefusalExit(ProcDir::Open(), "/proc", EMFILE);
      }),
      IsOkAndHolds(kRefused));
}

// A /proc of a pid namespace the daemon has no pid in has no self for it
// (fs/proc/self.c:proc_self_get_link (Linux v7.3-rc7)): dcfs could not tell a
// caller's user namespace from its own, and refuses to start. The child
// mounts the procfs of a pid namespace of its own over /proc, in a mount
// namespace of its own, from that namespace's first process; the mount
// outlives it.
TEST(ProcDirTest, OpenRefusesAProcWithoutItsOwnUserNamespace) {
  EXPECT_THAT(
      WaitStatusOfChild([] {
        if (!syscalls::unshare(CLONE_NEWPID | CLONE_NEWNS).ok() ||
            !BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)
                 .ok()) {
          return kSetupFailed;
        }
        absl::StatusOr<int> mounted = WaitStatusOfChild([] {
          return BackingMount("proc", "/proc", "proc", 0, nullptr).ok()
                     ? 0
                     : kSetupFailed;
        });
        if (!mounted.ok() || *mounted != 0) return kSetupFailed;
        return RefusalExit(ProcDir::Open(), "/proc/self/ns/user", ENOENT);
      }),
      IsOkAndHolds(kRefused));
}

// kRefused if `opened` is the refusal of a /proc of another pid namespace:
// FAILED_PRECONDITION saying so; otherwise what it is instead.
int OtherPidNamespaceRefusalExit(const absl::StatusOr<ProcDir> &opened) {
  if (opened.ok()) return kOpened;
  if (!absl::IsFailedPrecondition(opened.status())) return kOtherCode;
  if (!absl::StrContains(absl::StrCat(opened.status()),
                         "not this pid namespace's")) {
    return kOtherMessage;
  }
  return kRefused;
}

// A daemon in a pid namespace whose /proc is another's, here the outer one
// still mounted, refuses to start: FUSE sends a caller's pid in the daemon's
// namespace, and /proc would name another process by it (russ, 2026-12-11:
// "Refuse to start unless /proc/self is the daemon's own pid."). Open runs in
// the first process of a pid namespace the child unshares.
TEST(ProcDirTest, OpenRefusesAProcOfAnotherPidNamespace) {
  EXPECT_THAT(WaitStatusOfChild([] {
                if (!syscalls::unshare(CLONE_NEWPID).ok()) return kSetupFailed;
                absl::StatusOr<int> inner = WaitStatusOfChild([] {
                  return OtherPidNamespaceRefusalExit(ProcDir::Open());
                });
                // Only an exit with 0 leaves a wait status of 0.
                return inner.ok() && *inner == 0 ? kRefused : kInnerNotRefused;
              }),
              IsOkAndHolds(kRefused));
}

// The wait status of a child made by clone3(2) at pid `pid` both in this
// process's pid namespace and in its parent's, which runs `in_child` and
// exits with what it returns. EEXIST if either number is taken
// (kernel/pid.c:alloc_pid (Linux v7.3-rc7)). This process must be
// single-threaded (syscalls::clone3).
absl::StatusOr<int> WaitStatusOfChildAt(pid_t pid,
                                        absl::FunctionRef<int()> in_child) {
  std::array<pid_t, 2> both = {pid, pid};
  ASSIGN_OR_RETURN(pid_t child, syscalls::clone3(both));
  if (child == 0) syscalls::_exit(in_child());
  int wait_status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status());
  return wait_status;
}

// The same with a /proc of an ancestor pid namespace whose pid for the
// daemon is, by chance, the same number as its pid in its own: /proc/self is
// then that number, as getpid() is, but the /proc still names other
// processes by the daemon's callers' pids (each level's number is allocated
// on its own, kernel/pid.c:alloc_pid (Linux v7.3-rc7)). The chance is made
// here: the namespace's first process makes a process at one pid in both
// namespaces, the highest the outer namespace's pid_max allows that neither
// has taken (a new namespace's pid_max is PID_MAX_LIMIT, above the outer's
// default: kernel/pid_namespace.c:create_pid_namespace (Linux v7.3-rc7)).
TEST(ProcDirTest, OpenRefusesAProcOfAnAncestorPidNamespaceAtTheSamePid) {
  EXPECT_THAT(
      WaitStatusOfChild([] {
        absl::StatusOr<std::string> max_text =
            ReadFileToString("/proc/sys/kernel/pid_max");
        pid_t max = 0;
        if (!max_text.ok() ||
            !absl::SimpleAtoi(absl::StripAsciiWhitespace(*max_text), &max) ||
            !syscalls::unshare(CLONE_NEWPID).ok()) {
          return kSetupFailed;
        }
        absl::StatusOr<int> first = WaitStatusOfChild([max] {
          // Down from the highest, past the pids either namespace has taken.
          for (pid_t pid = max - 1; pid > 1; --pid) {
            absl::StatusOr<int> made = WaitStatusOfChildAt(pid, [] {
              return OtherPidNamespaceRefusalExit(ProcDir::Open());
            });
            if (StatusToErrno(made.status()) == EEXIST) continue;
            // Any other error of clone3 (EPERM, EINVAL, ENOSYS) is the setup's.
            if (made.ok()) return *made == 0 ? kRefused : kInnerNotRefused;
            return kSetupFailed;
          }
          return kSetupFailed;  // no pid both namespaces had free
        });
        if (!first.ok() || *first == ExitedWith(kSetupFailed)) {
          return kSetupFailed;
        }
        return *first == 0 ? kRefused : kInnerNotRefused;
      }),
      IsOkAndHolds(kRefused));
}

// A /proc whose self/status cannot be read refuses the start too. The open of
// self/status is the first after the open of /proc, so some descriptor limit
// lets the one and not the other: the limits are tried upward until the open
// of /proc succeeds.
TEST(ProcDirTest, OpenRefusesAProcWhoseSelfStatusItCannotRead) {
  EXPECT_THAT(
      WaitStatusOfChild([] {
        // A limit that cannot be read is 0: no limit is tried.
        struct rlimit was =
            syscalls::getrlimit(RLIMIT_NOFILE).value_or(rlimit{});
        for (rlim_t limit = 1; limit < was.rlim_cur; ++limit) {
          if (!syscalls::setrlimit(
                   RLIMIT_NOFILE, {.rlim_cur = limit, .rlim_max = was.rlim_max})
                   .ok()) {
            return kSetupFailed;
          }
          absl::StatusOr<ProcDir> opened = ProcDir::Open();
          if (absl::StrContains(absl::StrCat(opened.status()),
                                "cannot open /proc,")) {
            continue;
          }
          return RefusalExit(opened, "/proc/self/status", EMFILE);
        }
        return kSetupFailed;
      }),
      IsOkAndHolds(kRefused));
}

// This process, as an opened ProcDir reads it: the test runs as root in the
// init user namespace, which maps every id. That the reads go through the
// descriptor, not a path, is caller_capabilities_test's WithProcCovered
// cases'.
TEST(ProcDirTest, ReadsThisProcess) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  pid_t me = syscalls::getpid();
  ASSERT_OK_AND_ASSIGN(ProcCredentials mine, proc.ReadCredentials(me));
  EXPECT_EQ(mine.fsuid, 0u);
  EXPECT_THAT(proc.SharesMyUserNamespace(me), IsOkAndHolds(true));
  EXPECT_THAT(proc.MapsUid(me, 0), IsOkAndHolds(true));
  EXPECT_THAT(proc.MapsGid(me, 2000), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(proc.fd()));
  EXPECT_EQ(fs.f_type, PROC_SUPER_MAGIC);
}

// The kernel's two settings, which it starts with at 65534
// (include/linux/highuid.h:DEFAULT_OVERFLOWUID (Linux v7.3-rc7)): either id
// alone looks unmapped.
TEST(ProcDirTest, AnIdLooksUnmappedByTheKernelsSettings) {
  constexpr uid_t kOverflow = 65534;
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_OK_AND_ASSIGN(OverflowIds shown, proc.ReadOverflowIds());
  EXPECT_TRUE(shown.MayBeOf(kOverflow, 0));
  EXPECT_TRUE(shown.MayBeOf(0, kOverflow));
  EXPECT_FALSE(shown.MayBeOf(0, 0));
}

// A ProcDir nothing opened reads nothing, as an unreadable /proc would.
TEST(ProcDirTest, ADefaultProcDirReadsNothing) {
  ProcDir none;
  pid_t me = syscalls::getpid();
  EXPECT_EQ(ErrnoOf(none.ReadCredentials(me).status()), EBADF);
  EXPECT_EQ(ErrnoOf(none.SharesMyUserNamespace(me).status()), EBADF);
  EXPECT_EQ(ErrnoOf(none.MapsUid(me, 0).status()), EBADF);
  EXPECT_EQ(ErrnoOf(none.MapsGid(me, 0).status()), EBADF);
}

// Without CAP_SYS_ADMIN (here as the overflow uid, "nobody", after
// setresuid dropped root's) the caller cannot enter a namespace of its own:
// unshare(2)'s EPERM, and the caller is where it was.
TEST_F(BackingTest, ACloneWithoutCapSysAdminFails) {
  constexpr uid_t kNobody = 65534;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(WaitStatusOfChild([&] {
                if (!syscalls::setresuid(kNobody, kNobody, kNobody).ok()) {
                  return kSetupFailed;
                }
                absl::StatusOr<FileDescriptor> clone = CloneSource(source);
                return StatusToErrno(clone.status()) == EPERM ? 0 : 1;
              }),
              IsOkAndHolds(0));
}

// dcfs chrooted at a directory that is no mount's root (russ, 2026-12-15:
// "Support it"): the clone is made from the new namespace's real root, where
// "/" is a mount's root (fs/namespace.c:do_change_type needs one, Linux
// v6.18), and it serves SOURCE; the caller is back in its namespace, at the
// root and in the working directory it had.
TEST_F(BackingTest, ACloneUnderARootThatIsNoMountServesTheSource) {
  for (std::string_view dir : {"root", "root/proc", "root/sub"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path(dir), 0755), IsOk());
  }
  ASSERT_THAT(BackingMount("proc", Path("root/proc"), "proc", 0, nullptr),
              IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("root/proc"), 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(WaitStatusOfChild([&] {
                if (!syscalls::chroot(Path("root")).ok() ||
                    !syscalls::chdir("/sub").ok()) {
                  return kSetupFailed;
                }
                absl::StatusOr<Place> before = Here();
                if (!before.ok() || before->cwd != "/sub") return kSetupFailed;
                absl::StatusOr<FileDescriptor> clone = CloneSource(source);
                if (!clone.ok() || !BackingFstatat(*clone, "file").ok()) {
                  return 1;
                }
                absl::StatusOr<Place> after = Here();
                return after.ok() && *after == *before ? 0 : 2;
              }),
              IsOkAndHolds(0));
}

// /proc mounted only in the chroot, not at the real root of the caller's
// namespace (the child's own copy, with the real root's /proc unmounted):
// SOURCE's link is read through the /proc fd directory opened from the
// chroot, so the clone is made and serves SOURCE.
TEST_F(BackingTest, ACloneWithProcOnlyInTheChrootServesTheSource) {
  for (std::string_view dir : {"root", "root/proc"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path(dir), 0755), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(
      WaitStatusOfChild([&] {
        if (!syscalls::unshare(CLONE_NEWNS).ok() ||
            !BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)
                 .ok() ||
            !BackingMount("proc", Path("root/proc"), "proc", 0, nullptr).ok() ||
            !BackingUmount2("/proc", MNT_DETACH).ok() ||
            !syscalls::chroot(Path("root")).ok() ||
            !syscalls::chdir("/").ok()) {
          return kSetupFailed;
        }
        absl::StatusOr<FileDescriptor> clone = CloneSource(source);
        return clone.ok() && BackingFstatat(*clone, "file").ok() ? 0 : 1;
      }),
      IsOkAndHolds(0));
}

// --- WritebackWatch: the kernel's writeback settings (row F1062) ----------

// Saves the three sysctls before a test and puts them back after it, so
// that the guest's quiet kernel (test/qemu/README.md, "A quiet kernel")
// outlives the test's writes.
class WritebackWatchTest : public ::testing::Test {
 protected:
  static constexpr std::string_view kPeriod =
      "/proc/sys/vm/dirty_writeback_centisecs";
  static constexpr std::string_view kExpiry =
      "/proc/sys/vm/dirty_expire_centisecs";
  static constexpr std::string_view kAtimeExpiry =
      "/proc/sys/vm/dirtytime_expire_seconds";

  void SetUp() override {
    for (std::string_view path : {kPeriod, kExpiry, kAtimeExpiry}) {
      ASSERT_OK_AND_ASSIGN(std::string value, ReadFileToString(path));
      saved_.emplace_back(path, std::move(value));
    }
  }
  void TearDown() override {
    for (const auto &[path, value] : saved_) {
      EXPECT_THAT(WriteStringToFile(path, value), IsOk()) << path;
    }
  }

  std::vector<std::pair<std::string_view, std::string>> saved_;
};

// At its start dcfs takes the three values as the kernel has them, each
// converted exactly: centiseconds and seconds.
TEST_F(WritebackWatchTest, ReadsTheKernelsSettings) {
  ASSERT_THAT(WriteStringToFile(kPeriod, "250"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "1234"), IsOk());
  ASSERT_THAT(WriteStringToFile(kAtimeExpiry, "600"), IsOk());
  WritebackSettings settings;
  ASSERT_OK_AND_ASSIGN(WritebackWatch watch, WritebackWatch::Open(settings));
  EXPECT_EQ(settings.period, absl::Milliseconds(2500));
  EXPECT_EQ(settings.expiry, absl::Milliseconds(12340));
  EXPECT_EQ(settings.atime_expiry, absl::Seconds(600));
}

// The values whose meaning is not a plain duration: a period of 0, the
// kernel's periodic writeback off (none for dcfs either); an expiry of 0,
// every row due at once (the dirtytime expiry too: fs/fs-writeback.c:
// queue_io expires every lazytime inode then, Linux v7.3-rc7); and a
// negative period, which proc_dointvec stores in the kernel's unsigned int
// as its unsigned value.
TEST_F(WritebackWatchTest, ReadsZeroAndANegativePeriodAsTheKernelDoes) {
  ASSERT_THAT(WriteStringToFile(kPeriod, "0"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "0"), IsOk());
  ASSERT_THAT(WriteStringToFile(kAtimeExpiry, "0"), IsOk());
  WritebackSettings settings;
  ASSERT_OK_AND_ASSIGN(WritebackWatch watch, WritebackWatch::Open(settings));
  EXPECT_EQ(settings.period, absl::ZeroDuration());
  EXPECT_EQ(settings.expiry, absl::ZeroDuration());
  EXPECT_EQ(settings.atime_expiry, absl::ZeroDuration());

  ASSERT_THAT(WriteStringToFile(kPeriod, "-1"), IsOk());
  EXPECT_THAT(watch.OnChanges(), IsOk());
  EXPECT_EQ(settings.period, absl::Milliseconds(int64_t{4294967295} * 10));
}

// A write through the /proc dcfs opened queues an event on the watch by the
// time it returns (fs/read_write.c:vfs_write, fsnotify_modify), so
// OnChanges, which reads without waiting, finds it and reads the value
// again; a setting nobody wrote keeps its value.
TEST_F(WritebackWatchTest, FollowsAWriteThroughItsProc) {
  ASSERT_THAT(WriteStringToFile(kPeriod, "500"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "3000"), IsOk());
  WritebackSettings settings;
  ASSERT_OK_AND_ASSIGN(WritebackWatch watch, WritebackWatch::Open(settings));
  ASSERT_THAT(watch.OnChanges(), IsOk());  // Nothing queued.
  ASSERT_EQ(settings.period, absl::Seconds(5));

  ASSERT_THAT(WriteStringToFile(kExpiry, "100"), IsOk());
  EXPECT_THAT(watch.OnChanges(), IsOk());
  EXPECT_EQ(settings.expiry, absl::Seconds(1));
  EXPECT_EQ(settings.period, absl::Seconds(5));

  ASSERT_THAT(WriteStringToFile(kPeriod, "0"), IsOk());
  ASSERT_THAT(WriteStringToFile(kAtimeExpiry, "7"), IsOk());
  EXPECT_THAT(watch.OnChanges(), IsOk());
  EXPECT_EQ(settings.period, absl::ZeroDuration());
  EXPECT_EQ(settings.atime_expiry, absl::Seconds(7));
}

// A setting OnChanges cannot read again keeps its last value, and OnChanges
// says why (main.cc logs it): the sync points follow the kernel less closely
// then, which costs spin-ups, not correctness. Likewise when the watch's
// events cannot be read.
TEST_F(WritebackWatchTest, AFailedReadKeepsTheLastValue) {
  ASSERT_THAT(WriteStringToFile(kExpiry, "3000"), IsOk());
  WritebackSettings settings;
  ASSERT_OK_AND_ASSIGN(WritebackWatch watch, WritebackWatch::Open(settings));
  ASSERT_THAT(WriteStringToFile(kExpiry, "100"), IsOk());
  g_fail_pread = true;
  absl::Status reread = watch.OnChanges();
  g_fail_pread = false;
  EXPECT_THAT(GetErrnoFromStatus(reread), IsOkAndHolds(EIO));
  EXPECT_EQ(settings.expiry, absl::Seconds(30)) << "the setting's re-read";

  ASSERT_THAT(WriteStringToFile(kExpiry, "200"), IsOk());
  g_fail_read = true;
  absl::Status events = watch.OnChanges();
  g_fail_read = false;
  EXPECT_THAT(GetErrnoFromStatus(events), IsOkAndHolds(EIO));
  EXPECT_EQ(settings.expiry, absl::Seconds(30)) << "the events' read";
}

// The kernel may drop the cached dentries of /proc/sys between two writes;
// a new dentry would make a new inode (fs/proc/proc_sysctl.c:
// proc_sys_lookup, proc_sys_make_inode), which the watch is not on. The
// watch holds each file open, so its dentry stays in use and is not
// dropped (fs/dcache.c:dentry_lru_isolate): the write after the drop
// reaches the watched inode.
TEST_F(WritebackWatchTest, FollowsAWriteAfterTheKernelDropsItsDentries) {
  WritebackSettings settings;
  ASSERT_OK_AND_ASSIGN(WritebackWatch watch, WritebackWatch::Open(settings));
  // Documentation/admin-guide/sysctl/vm.rst, drop_caches: 2 frees
  // reclaimable slab objects, dentries and inodes among them.
  ASSERT_THAT(WriteStringToFile("/proc/sys/vm/drop_caches", "2"), IsOk());
  ASSERT_THAT(WriteStringToFile(kExpiry, "4200"), IsOk());
  EXPECT_THAT(watch.OnChanges(), IsOk());
  EXPECT_EQ(settings.expiry, absl::Seconds(42));
}

// A descriptor that cannot be duplicated is an error, not a close that went
// well.
TEST(FlushFdTest, TellsTheErrorOfTheDup) {
  AssertMayWaitForDisk();
  EXPECT_EQ(StatusToErrno(FlushFd(FileDescriptor())), EBADF);
}

// No proof: tried crux-llvm of RecordNamedRemoved, which stats and lists
// xattrs on a backing descriptor and then writes SQLite; crux-llvm has no
// stand-in for those syscalls or the cache database.
TEST_F(BackingTest, ANamedRemovedFilesXattrsAskTheFill) {
  AssertMayWaitForDisk();
  if (!xattrs_supported_) GTEST_SKIP() << "no user xattrs here";
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, Path("file"), O_RDONLY));
  constexpr InodeId kNamed = 777;
  InodeId ids[] = {kNamed};
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginMutation(ctx_, ids, [] {
                         return absl::OkStatus();
                       }));
  ASSERT_THAT(RecordNamedRemoved(ctx_, request_,
                                 AnswerMark(ctx_.answers, kNamed), kNamed,
                                 /*fuse_gen=*/1, fd, ReinstatedHold::kNone),
              IsOk());
  EXPECT_TRUE(mutation.Owns(kNamed));
  EXPECT_THAT(ListXattrs(ctx_, kNamed), IsOkAndHolds(Eq(std::nullopt)));
}

}  // namespace
}  // namespace dcfs
