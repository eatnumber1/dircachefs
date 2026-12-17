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

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <ranges>
#include <span>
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
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {

// The modes of the files and directories the fixture creates.
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0644;

// stat(2) of `path`, the link itself if it is one; zeroed (and the test
// failed) if it cannot.
inline struct statx StatPath(const std::string &path) {
  absl::StatusOr<struct statx> stx = backing::BackingStatx(
      DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME);
  EXPECT_THAT(stx, ::absl_testing::IsOk()) << path;
  return stx.ok() ? *stx : (struct statx){};
}

// setxattr(2) of a string value on `path`.
inline absl::Status SetUserXattr(const std::string &path, std::string_view name,
                                 std::string_view value) {
  return backing::BackingSetxattr(
      path, name,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(value.data()),
                               value.size()),
      0);
}

inline void WriteFixtureFile(const std::string &path,
                             std::string_view contents) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                             kFileMode));
  EXPECT_THAT(backing::BackingWrite(fd, contents.data(), contents.size()),
              ::absl_testing::IsOkAndHolds(contents.size()));
}

// Records the names of the backing calls that are announced
// (ProtocolEvents::BackingCall), for the invariant checks and the fault
// sweep, which depend on every backing syscall being announced.
class BackingCallNames final : public ProtocolEvents {
 public:
  void BackingCall(Context &, std::string_view what,
                   absl::SourceLocation) override {
    names.emplace_back(what);
  }
  std::vector<std::string> names;
};

class BackingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    ASSERT_OK_AND_ASSIGN(source_, MakeSource(SourceParent(tmpdir)));

    // The source tree every test starts from.
    WriteFixtureFile(Path("file"), "hello");
    ASSERT_THAT(backing::BackingMkdirat(DirFd::Cwd(), Path("dir"), kDirMode),
                ::absl_testing::IsOk());
    WriteFixtureFile(Path("dir/inner"), "inner");
    ASSERT_THAT(backing::BackingSymlinkat("file", DirFd::Cwd(), Path("link")),
                ::absl_testing::IsOk());
    ASSERT_THAT(backing::BackingMknodat(DirFd::Cwd(), Path("fifo"),
                                        S_IFIFO | kFileMode, 0),
                ::absl_testing::IsOk());
    WriteFixtureFile(Path("hl1"), "linked");
    ASSERT_THAT(backing::BackingLinkat(DirFd::Cwd(), Path("hl1"), DirFd::Cwd(),
                                       Path("hl2"), 0),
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
    ASSERT_OK_AND_ASSIGN(RootIdentity root, backing::ProbeRoot(ctx_, owned));
    ASSERT_THAT(Migrate(db_, root), ::absl_testing::IsOk());
    ASSERT_THAT(backing::InitRoot(ctx_, std::move(owned)),
                ::absl_testing::IsOk());
    source_device_ = root.device_id;  // The fd is now owned by mounts_.
  }

  void TearDown() override {
    Unlock();
    if (!source_.empty()) RemoveAll(source_);
  }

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
    return backing::BackingOpenat(DirFd::Cwd(), source_,
                                  O_RDONLY | O_DIRECTORY);
  }

  // The cache database: in memory, unless a test needs a file (a second
  // connection, a WAL checkpoint).
  virtual std::string DbPath() const { return ":memory:"; }

  // Removes all permissions from everything in the source tree (children
  // before their directories, the source itself last), so that any backing
  // access from here on fails with EACCES for this unprivileged test.
  void Lock() {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(source_));
    absl::c_reverse(paths);
    paths.push_back(source_);
    for (const std::string &path : paths) {
      ASSERT_OK_AND_ASSIGN(
          struct stat st,
          backing::BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW));
      if (S_ISLNK(st.st_mode)) continue;
      locked_.emplace_back(path, st.st_mode & kPermissionBits);
      ASSERT_THAT(backing::BackingFchmodat(DirFd::Cwd(), path, 0, 0),
                  ::absl_testing::IsOk());
    }
  }

  void Unlock() {
    for (auto &it : std::views::reverse(locked_)) {
      backing::BackingFchmodat(DirFd::Cwd(), it.first, it.second, 0)
          .IgnoreError();
    }
    locked_.clear();
  }

  absl::StatusOr<InodeId> Id(std::string_view name, InodeId dir = kRootInode) {
    absl::StatusOr<LookupResult> result =
        backing::LookupOrPopulate(ctx_, dir, name);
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
    EXPECT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), Path(name), 0),
                ::absl_testing::IsOk());
    WriteFixtureFile(Path(name), "recreated");
    struct statx after = StatPath(Path(name));
    return before.stx_ino == after.stx_ino;
  }

  std::string source_;
  // The source's mount fd, which mounts_ owns.
  const FileDescriptor &SourceFd() const {
    return **mounts_.Get(source_device_);
  }

  DeviceId source_device_;
  bool xattrs_supported_ = false;
  std::vector<std::pair<std::string, mode_t>> locked_;
  sqlite3::Connection db_;
  MountFds mounts_;
  // Fixed seed: generations are random, but tests should be reproducible.
  absl::BitGen bitgen_{std::seed_seq{kSeedFirst, kSeedSecond}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};

 private:
  // The permission, setuid, setgid and sticky bits of st_mode.
  static constexpr mode_t kPermissionBits = 07777;
  static constexpr unsigned kSeedFirst = 4;
  static constexpr unsigned kSeedSecond = 10;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_BACKING_FIXTURE_H_
