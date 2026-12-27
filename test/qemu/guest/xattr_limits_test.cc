// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A native differential guest test for xattr value limits. dcfs must
// behave like the backing: impose no limit of its own and pass the backing's
// errno through unchanged (docs/plan/notes/contract-audit-2026-10-17.md).
#include <fcntl.h>
#include <linux/limits.h>
#include <linux/magic.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr mode_t kDirMode = 0755;
constexpr size_t kSmallValue = 1024;
constexpr size_t kOverExt4Value = 5000;
constexpr size_t kAlphabet = 26;
constexpr size_t kReadSlack = 1024;

std::vector<uint8_t> Bytes(std::string_view text) {
  return {text.begin(), text.end()};
}

std::string Pattern(size_t len, char start) {
  std::string s;
  s.reserve(len);
  for (size_t i = 0; i < len; ++i) {
    s.push_back(
        static_cast<char>(static_cast<unsigned char>(start) + (i % kAlphabet)));
  }
  return s;
}

void Touch(const std::string &path, const std::string &data = "") {
  ASSERT_THAT(WriteFile(path, data), IsOk());
}

void ExpectXattrEquals(const std::string &path, const std::string &name,
                       std::string_view expected) {
  std::vector<uint8_t> buf(expected.size() + kReadSlack);
  ASSERT_OK_AND_ASSIGN(size_t n,
                       BackingGetxattr(path, name, buf.data(), buf.size()));
  EXPECT_EQ(n, expected.size());
  EXPECT_EQ(std::string_view(reinterpret_cast<const char *>(buf.data()), n),
            expected);
}

class XattrLimitsTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    State().backing_dir =
        absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/backing");
    State().src =
        absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/src");
    State().mnt = "/mnt";  // guest/init made it, and /cache
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, State().backing_dir, kDirMode),
                IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, State().src, kDirMode), IsOk());

    ASSERT_OK_AND_ASSIGN(
        FileDescriptor src_fd,
        BackingOpenat(DirFd::kCwd, State().src, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(struct statfs stfs, BackingFstatfs(src_fd));
    fstype_ = static_cast<uint64_t>(stfs.f_type);
    // The expectations below are per backing: a run on any other
    // filesystem (a tmpfs temp dir) would assert nothing about limits.
    ASSERT_TRUE(fstype_ == XFS_SUPER_MAGIC || fstype_ == EXT4_SUPER_MAGIC)
        << "temp dir is on filesystem type " << fstype_;

    ASSERT_OK_AND_ASSIGN(State().mount,
                         StartDcfsMount({.source = State().src,
                                         .mountpoint = State().mnt,
                                         .cache_db = "/cache/dcfs.db"}));
  }

  static void TearDownTestSuite() {
    if (State().mount != nullptr) EXPECT_THAT(State().mount->Unmount(), IsOk());
    State().mount.reset();
  }

  // What SetUpTestSuite makes, for the tests of the suite.
  struct SuiteState {
    std::string backing_dir;
    std::string src;
    std::string mnt;
    std::unique_ptr<DaemonMount> absl_nullable mount;
  };
  static SuiteState &State() {
    static absl::NoDestructor<SuiteState> state;
    return *state;
  }
  static uint64_t fstype_;
};

uint64_t XattrLimitsTest::fstype_ = 0;

// Exactly 65536 bytes (XATTR_SIZE_MAX from <linux/limits.h>).
// XFS accepts 64 KiB; ext4 (without ea_inode) rejects with ENOSPC.
// dcfs must return the backing's answer (OK on xfs, ENOSPC on ext4),
// proving that dcfs imposes no lower limit and that its FUSE read buffer
// holds a 64 KiB SETXATTR request plus headers.
TEST_F(XattrLimitsTest, ExactMax64KiB) {
  std::string backing_file = absl::StrCat(State().backing_dir, "/f_exact");
  std::string dcfs_file = absl::StrCat(State().mnt, "/f_exact");
  Touch(backing_file);
  Touch(dcfs_file);

  std::string val = Pattern(XATTR_SIZE_MAX, 'a');
  absl::Status backing_status =
      BackingSetxattr(backing_file, "user.t", Bytes(val), 0);
  absl::Status dcfs_status =
      BackingSetxattr(dcfs_file, "user.t", Bytes(val), 0);

  EXPECT_EQ(StatusToErrno(backing_status), StatusToErrno(dcfs_status));
  if (fstype_ == XFS_SUPER_MAGIC) {
    EXPECT_THAT(backing_status, IsOk());
    EXPECT_THAT(dcfs_status, IsOk());
  } else if (fstype_ == EXT4_SUPER_MAGIC) {
    EXPECT_EQ(StatusToErrno(backing_status), ENOSPC);
    EXPECT_EQ(StatusToErrno(dcfs_status), ENOSPC);
  }

  if (!dcfs_status.ok()) {
    return;
  }
  ExpectXattrEquals(dcfs_file, "user.t", val);
}

// One byte over the VFS limit: 65537 bytes (XATTR_SIZE_MAX + 1).
// The VFS rejects this with E2BIG before any filesystem sees it.
TEST_F(XattrLimitsTest, OverVfsMax64KiBPlusOne) {
  std::string backing_file = absl::StrCat(State().backing_dir, "/f_over_vfs");
  std::string dcfs_file = absl::StrCat(State().mnt, "/f_over_vfs");
  Touch(backing_file);
  Touch(dcfs_file);

  std::string val = Pattern(XATTR_SIZE_MAX + 1, 'b');
  absl::Status backing_status =
      BackingSetxattr(backing_file, "user.t", Bytes(val), 0);
  absl::Status dcfs_status =
      BackingSetxattr(dcfs_file, "user.t", Bytes(val), 0);

  EXPECT_EQ(StatusToErrno(backing_status), StatusToErrno(dcfs_status));
  EXPECT_EQ(StatusToErrno(backing_status), E2BIG);
  EXPECT_EQ(StatusToErrno(dcfs_status), E2BIG);
}

// One byte under the VFS limit: 65535 bytes (XATTR_SIZE_MAX - 1).
// XFS accepts; ext4 (without ea_inode) rejects with ENOSPC.
TEST_F(XattrLimitsTest, UnderVfsMax64KiBMinusOne) {
  std::string backing_file = absl::StrCat(State().backing_dir, "/f_under_vfs");
  std::string dcfs_file = absl::StrCat(State().mnt, "/f_under_vfs");
  Touch(backing_file);
  Touch(dcfs_file);

  std::string val = Pattern(XATTR_SIZE_MAX - 1, 'c');
  absl::Status backing_status =
      BackingSetxattr(backing_file, "user.t", Bytes(val), 0);
  absl::Status dcfs_status =
      BackingSetxattr(dcfs_file, "user.t", Bytes(val), 0);

  EXPECT_EQ(StatusToErrno(backing_status), StatusToErrno(dcfs_status));
  if (fstype_ == XFS_SUPER_MAGIC) {
    EXPECT_THAT(backing_status, IsOk());
    EXPECT_THAT(dcfs_status, IsOk());
  } else if (fstype_ == EXT4_SUPER_MAGIC) {
    EXPECT_EQ(StatusToErrno(backing_status), ENOSPC);
    EXPECT_EQ(StatusToErrno(dcfs_status), ENOSPC);
  }

  if (!dcfs_status.ok()) {
    return;
  }
  ExpectXattrEquals(dcfs_file, "user.t", val);
}

// A value that fits in ext4's block-sized EA limit (1 KiB).
// Both XFS and ext4 accept; dcfs must match.
TEST_F(XattrLimitsTest, SmallValueUnderExt4Limit) {
  std::string backing_file = absl::StrCat(State().backing_dir, "/f_small");
  std::string dcfs_file = absl::StrCat(State().mnt, "/f_small");
  Touch(backing_file);
  Touch(dcfs_file);

  std::string val = Pattern(kSmallValue, 'd');
  absl::Status backing_status =
      BackingSetxattr(backing_file, "user.t", Bytes(val), 0);
  absl::Status dcfs_status =
      BackingSetxattr(dcfs_file, "user.t", Bytes(val), 0);

  EXPECT_EQ(StatusToErrno(backing_status), StatusToErrno(dcfs_status));
  EXPECT_THAT(backing_status, IsOk());
  EXPECT_THAT(dcfs_status, IsOk());

  ExpectXattrEquals(dcfs_file, "user.t", val);
}

// A 5000-byte value exceeds ext4's block-sized EA limit (~4 KiB without
// ea_inode), but is well within XFS's 64 KiB limit. ext4 returns ENOSPC; XFS
// accepts. dcfs must match the backing in both cases.
TEST_F(XattrLimitsTest, ValueOverExt4Limit) {
  std::string backing_file = absl::StrCat(State().backing_dir, "/f_over_ext4");
  std::string dcfs_file = absl::StrCat(State().mnt, "/f_over_ext4");
  Touch(backing_file);
  Touch(dcfs_file);

  std::string val = Pattern(kOverExt4Value, 'e');
  absl::Status backing_status =
      BackingSetxattr(backing_file, "user.t", Bytes(val), 0);
  absl::Status dcfs_status =
      BackingSetxattr(dcfs_file, "user.t", Bytes(val), 0);

  EXPECT_EQ(StatusToErrno(backing_status), StatusToErrno(dcfs_status));
  if (fstype_ == EXT4_SUPER_MAGIC) {
    EXPECT_EQ(StatusToErrno(backing_status), ENOSPC);
    EXPECT_EQ(StatusToErrno(dcfs_status), ENOSPC);
  } else if (fstype_ == XFS_SUPER_MAGIC) {
    EXPECT_THAT(backing_status, IsOk());
    EXPECT_THAT(dcfs_status, IsOk());
  }

  if (!dcfs_status.ok()) {
    return;
  }
  ExpectXattrEquals(dcfs_file, "user.t", val);
}

}  // namespace
}  // namespace dcfs
