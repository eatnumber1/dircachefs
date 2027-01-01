// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_BACKING_FIXTURE_H_
#define DCFS_TESTONLY_BACKING_FIXTURE_H_

// The fixture of the backing layer's tests (//dcfs:backing_test,
// //dcfs:backing_version_gate_test): a source directory on the test's disk,
// registered as the root by InitRoot, over a cache database, with the
// helpers that build and read the source tree.

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdlib>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {

// The modes of the files and directories the fixture creates.
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0644;

// stat(2) of `path`, the link itself if it is one; zeroed (and the test
// failed) if it cannot.
inline struct statx StatPath(const std::string &path) {
  absl::StatusOr<struct statx> stx = BackingStatx(
      DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME);
  EXPECT_THAT(stx, ::absl_testing::IsOk()) << path;
  struct statx none = {};
  return stx.ok() ? *stx : none;
}

// setxattr(2) of a string value on `path`.
inline absl::Status SetUserXattr(const std::string &path, std::string_view name,
                                 std::string_view value) {
  return BackingSetxattr(path, name, BlobOf(value), 0);
}

inline void WriteFixtureFile(const std::string &path,
                             std::string_view contents) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, path,
                                     O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  EXPECT_THAT(BackingWrite(fd, contents.data(), contents.size()),
              ::absl_testing::IsOkAndHolds(contents.size()));
}

// Records the names of the backing calls that are announced
// (ProtocolEvents::BackingCall), for the invariant checks and the fault
// sweep, which depend on every backing syscall being announced.
class BackingCallNames final : public ProtocolEvents {
 public:
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation site) override;
  std::vector<std::string> names;
};

class BackingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
    if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
    ASSERT_OK_AND_ASSIGN(source_, MakeSource(SourceParent(*tmpdir)));
    ASSERT_OK_AND_ASSIGN(cache_dir_, MakeTempDirectory(*tmpdir, "cache_"));

    // The source tree every test starts from.
    WriteFixtureFile(Path("file"), "hello");
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("dir"), kDirMode),
                ::absl_testing::IsOk());
    WriteFixtureFile(Path("dir/inner"), "inner");
    ASSERT_THAT(BackingSymlinkat("file", DirFd::kCwd, Path("link")),
                ::absl_testing::IsOk());
    ASSERT_THAT(
        BackingMknodat(DirFd::kCwd, Path("fifo"), S_IFIFO | kFileMode, 0),
        ::absl_testing::IsOk());
    WriteFixtureFile(Path("hl1"), "linked");
    ASSERT_THAT(
        BackingLinkat(DirFd::kCwd, Path("hl1"), DirFd::kCwd, Path("hl2"), 0),
        ::absl_testing::IsOk());
    xattrs_supported_ = SetUserXattr(Path("file"), "user.test", "value").ok();

    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = DbPath()}.Open());
    // A real (non-O_PATH) fd: InitRoot registers it as the source
    // filesystem's mount fd, and open_by_handle_at's mount fd argument
    // refuses an O_PATH one (fs/fhandle.c:170-179, get_path_anchor, whose
    // CLASS(fd) is fdget, which refuses FMODE_PATH files: fs/file.c:1208;
    // Linux v7.3-rc7).
    ASSERT_OK_AND_ASSIGN(FileDescriptor owned, OpenSource());
    ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, owned));
    ASSERT_THAT(Migrate(db_, root), ::absl_testing::IsOk());
    // (Which moves the access times: no test here looks at them.)
    ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime, OpenSource());
    mounts_.SetNoAtime(std::move(no_atime), /*id_map=*/"");
    ASSERT_THAT(InitRoot(ctx_, request_, std::move(owned)),
                ::absl_testing::IsOk());
  }

  void TearDown() override;

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  // Where SetUp makes the source directory: the test's disk, `tmpdir`
  // (TEST_TMPDIR), unless a test needs a filesystem of its own.
  virtual std::string SourceParent(std::string_view tmpdir) const {
    return std::string(tmpdir);
  }

  // Makes the source directory in `parent`: a new one of its own, unless a
  // test needs it to be something else (a subvolume's root).
  virtual absl::StatusOr<std::string> MakeSource(std::string_view parent) {
    return syscalls::mkdtemp(absl::StrCat(parent, "/backing_XXXXXX"));
  }

  // The source directory InitRoot is given: opened by its path, unless a
  // test reads it through a clone as main.cc does.
  virtual absl::StatusOr<FileDescriptor> OpenSource() const {
    return BackingOpenat(DirFd::kCwd, source_, O_RDONLY | O_DIRECTORY);
  }

  std::string DbPath() const {
    return absl::StrCat(cache_dir_, "/cache.sqlite");
  }

  // Removes all permissions from everything in the source tree (children
  // before their directories, the source itself last), so that any backing
  // access from here on fails with EACCES for this unprivileged test.
  void Lock() {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(source_));
    absl::c_reverse(paths);
    paths.push_back(source_);
    for (const std::string &path : paths) {
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, path,
                                                          AT_SYMLINK_NOFOLLOW));
      if (S_ISLNK(st.st_mode)) continue;
      locked_.emplace_back(path, st.st_mode & kPermissionBits);
      ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, 0, 0),
                  ::absl_testing::IsOk());
    }
  }

  void Unlock() {
    for (auto &it : std::views::reverse(locked_)) {
      BackingFchmodat(DirFd::kCwd, it.first, it.second, 0).IgnoreError();
    }
    locked_.clear();
  }

  absl::StatusOr<InodeId> Id(std::string_view name, InodeId dir = kRootInode) {
    absl::StatusOr<LookupResult> result =
        LookupOrPopulate(ctx_, request_, dir, name);
    if (!result.ok()) return result.status();
    if (result->kind != LookupResult::Kind::kFound) {
      return absl::NotFoundError(absl::StrCat(name, " not found"));
    }
    return result->id;
  }

  // Deletes `name` and creates a new file there. Returns whether the new
  // file got the old inode number back (ext4 usually reuses it at once).
  bool Recreate(std::string_view name) {
    struct statx before = StatPath(Path(name));
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, Path(name), 0),
                ::absl_testing::IsOk());
    WriteFixtureFile(Path(name), "recreated");
    struct statx after = StatPath(Path(name));
    return before.stx_ino == after.stx_ino;
  }

  std::string source_;
  std::string cache_dir_;
  // The source's mount fd, which mounts_ owns.
  const FileDescriptor &SourceFd() const { return **mounts_.Get(); }

  bool xattrs_supported_ = false;
  std::vector<std::pair<std::string, mode_t>> locked_;
  sqlite3::Connection db_;
  MountFds mounts_;
  // Fixed seed: generations are random, but tests should be reproducible.
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What a test passes to the functions that it calls itself.
  OwnRequest request_;
  // The same for those that change SOURCE: a change of no object that the cache
  // knows.
  Mutation none_ = BeginGuardsOnly(ctx_, {});

 private:
  // The permission, setuid, setgid and sticky bits of st_mode.
  static constexpr mode_t kPermissionBits = 07777;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_BACKING_FIXTURE_H_
