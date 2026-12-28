// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An xattr call that fails gives the same error through dcfs as on the backing
// filesystem (row F70): of a name that the filesystem has no handler for, of a
// bare prefix, of an ACL where the mount has none, and of a name that the
// object merely lacks. fs/xattr.c:xattr_resolve_name (Linux v6.18) decides the
// first two, from memory.
#include <fcntl.h>

#include <array>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;

constexpr std::string_view kMnt = "/mnt";

// A filesystem to serve, mounted with `options`.
struct Source {
  std::string name;  // of the test case
  std::string device;
  std::string type;
  std::string options = {};
  bool acls = true;

  friend void PrintTo(const Source &source, std::ostream *absl_nonnull out) {
    *out << source.name;
  }
};

// The names asked for: some that no filesystem has a handler for, some that
// one of them alone has, the bare prefixes, and some that nothing has set.
constexpr auto kNames = std::to_array<std::string_view>(
    {"foo.bar", "foo", "foo.", "system.nonsense", "system.",
     "btrfs.compression", "btrfs.nonsense", "btrfs.", "gnu.translator", "gnu.",
     "user.none", "user.", "trusted.none", "trusted.", "security.none",
     "security.capability", "security.", "system.posix_acl_access",
     "system.posix_acl_default"});

using XattrCall =
    absl::FunctionRef<absl::Status(const std::string &, std::string_view)>;

class XattrErrorsTest : public ::testing::TestWithParam<Source> {
 protected:
  // Two trees with the same objects: one asked natively, one through dcfs.
  void SetUp() override {
    const Source &source = GetParam();
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(BackingMount(source.device.c_str(), source_,
                             source.type.c_str(), 0, source.options.c_str()),
                IsOk());
    mounted_ = true;
    // A test finds none of the objects that the one before it left.
    static int tests = 0;
    std::string tree = absl::StrCat("t", ++tests);
    native_ = absl::StrCat(source_, "/", tree, ".native");
    std::string backing = absl::StrCat(source_, "/", tree, ".served");
    served_ = absl::StrCat(kMnt, "/", tree, ".served");
    for (const std::string &root : {native_, backing}) {
      ASSERT_THAT(Mkdir(root), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(root, "/f")), IsOk());
      ASSERT_THAT(Mkdir(absl::StrCat(root, "/d")), IsOk());
      ASSERT_THAT(BackingSymlinkat("f", DirFd::kCwd, absl::StrCat(root, "/l")),
                  IsOk());
    }
    ASSERT_OK_AND_ASSIGN(
        dcfs_,
        StartDcfsMount({.source = source_,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat("/cache/", tree, ".db")}));
  }

  void TearDown() override {
    if (dcfs_ != nullptr) EXPECT_THAT(dcfs_->Unmount(), IsOk());
    if (mounted_) EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, source_, AT_REMOVEDIR), IsOk());
  }

  // Where `call` of an object and a name gives one error natively and another
  // through dcfs, one line each. `call` is given a path of the object itself, a
  // symlink's too.
  std::vector<std::string> Differences(XattrCall call) const {
    std::vector<std::string> differences;
    for (std::string_view object : {"f", "d", "l"}) {
      for (std::string_view name : kNames) {
        std::string native = Outcome(native_, object, name, call);
        std::string served = Outcome(served_, object, name, call);
        if (native == served) continue;
        differences.push_back(absl::StrCat(object, " ", name, ": ", native,
                                           " natively, ", served,
                                           " through dcfs"));
      }
    }
    return differences;
  }

  static std::string Outcome(std::string_view root, std::string_view object,
                             std::string_view name, XattrCall call) {
    absl::StatusOr<FileDescriptor> fd = BackingOpenat(
        DirFd::kCwd, absl::StrCat(root, "/", object), O_PATH | O_NOFOLLOW);
    int error =
        StatusToErrno(fd.ok() ? call(ProcFdPath(*fd), name) : fd.status());
    return error == 0 ? "ok" : ErrnoToErrorName(error);
  }

  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string native_;
  std::string served_;
  bool mounted_ = false;
  std::unique_ptr<DaemonMount> absl_nullable dcfs_;
};

absl::Status Get(const std::string &path, std::string_view name) {
  return XattrOf(path, name).status();
}
absl::Status Set(const std::string &path, std::string_view name) {
  return BackingSetxattr(path, name, SearchedBy(kAliceUid), 0);
}
absl::Status Remove(const std::string &path, std::string_view name) {
  return BackingRemovexattr(path, name);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, AGetxattrFailsAsNatively) {
  // The native answers differ from each other.
  EXPECT_EQ(Outcome(native_, "f", "foo.bar", Get), "EOPNOTSUPP");
  EXPECT_EQ(Outcome(native_, "f", "trusted.", Get), "EINVAL");
  EXPECT_EQ(Outcome(native_, "f", "trusted.none", Get), "ENODATA");
  EXPECT_THAT(Differences(Get), IsEmpty());
  EXPECT_THAT(Differences(Get), IsEmpty()) << "once the cache knows";
}

// Where the mount has no ACLs, a change of one is EOPNOTSUPP natively before
// anything else. The kernel marks each FUSE mount as one with ACLs
// (fs/fuse/inode.c:fuse_fill_super_common, SB_POSIXACL), so there it first
// checks the object's type and owner (fs/posix_acl.c:set_posix_acl), and dcfs
// is not asked: docs/limitations.md. All else is the same.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ARemovexattrFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_default: EOPNOTSUPP natively, ok through dcfs"};
  }
  EXPECT_THAT(Differences(Remove), ElementsAreArray(decided_by_the_kernel));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ASetxattrFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_default: EOPNOTSUPP natively, EACCES through dcfs"};
  }
  EXPECT_THAT(Differences(Set), ElementsAreArray(decided_by_the_kernel));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ASetxattrOfOneWhoIsNotTheOwnerFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_access: EOPNOTSUPP natively, EPERM through dcfs",
        "f system.posix_acl_default: EOPNOTSUPP natively, EACCES through dcfs",
        "d system.posix_acl_access: EOPNOTSUPP natively, EPERM through dcfs",
        "d system.posix_acl_default: EOPNOTSUPP natively, EPERM through dcfs"};
  }
  Identity bob = {.uid = kBobUid, .gid = kBobGid, .groups = {}};
  EXPECT_THAT(InChild(
                  [&]() -> absl::StatusOr<std::string> {
                    return absl::StrJoin(Differences(Set), "\n");
                  },
                  bob),
              IsOkAndHolds(absl::StrJoin(decided_by_the_kernel, "\n")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Sources, XattrErrorsTest,
    ::testing::Values(
        Source{.name = "ext4", .device = "/dev/dcfs-scsi/sdc", .type = "ext4"},
        Source{.name = "xfs", .device = "/dev/dcfs-scsi/sdd", .type = "xfs"},
        Source{
            .name = "btrfs", .device = "/dev/dcfs-scsi/sde", .type = "btrfs"},
        Source{.name = "btrfs_noacl",
               .device = "/dev/dcfs-scsi/sde",
               .type = "btrfs",
               .options = "noacl",
               .acls = false},
        Source{.name = "tmpfs", .device = "tmpfs", .type = "tmpfs"}),
    [](const ::testing::TestParamInfo<Source> &source) {
      return source.param.name;
    });

}  // namespace
}  // namespace dcfs
