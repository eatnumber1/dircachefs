// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// btrfs keeps an inode's compression as the xattr btrfs.compression, which a
// change of the inode's flags sets or removes
// (kernel_facts_btrfs_property_test.cc): dcfs shows it as btrfs does after each
// way it changes (row F3224). Each case is done natively and through dcfs,
// which has everything in its cache before the change.
#include <asm-generic/int-ll64.h>
#include <fcntl.h>
#include <linux/fs.h>

#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FS_IOC_SETFLAGS)
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr std::string_view kCompression = "btrfs.compression";

struct ChangeCase {
  std::string_view name;
  std::string_view before = {};   // the property before, if any
  std::optional<int> flags = {};  // FS_IOC_SETFLAGS
  __u32 xflags = 0;               // FS_IOC_FSSETXATTR, without `flags`
  std::optional<std::string_view> property = {};  // set; "" removes it

  friend void PrintTo(const ChangeCase &changed,
                      std::ostream *absl_nonnull out) {
    *out << changed.name;
  }
};

class BtrfsCompressionTest : public ::testing::TestWithParam<ChangeCase> {
 protected:
  void TearDown() override {
    if (dcfs_ != nullptr) EXPECT_THAT(dcfs_->Unmount(), IsOk());
    for (const std::string &path : {source_, native_, mnt_, cache_db_}) {
      RemoveAll(path);
    }
  }

  absl::Status StartDcfs() {
    ASSIGN_OR_RETURN(dcfs_, StartDcfsMount({.source = source_,
                                            .mountpoint = mnt_,
                                            .cache_db = cache_db_}));
    return absl::OkStatus();
  }

  static absl::Status Do(const ChangeCase &changed, const std::string &path) {
    if (changed.property.has_value()) {
      if (changed.property->empty()) {
        return BackingRemovexattr(path, kCompression);
      }
      return BackingSetxattr(path, kCompression, BlobOf(*changed.property), 0);
    }
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    if (changed.flags.has_value()) {
      int flags = *changed.flags;
      return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
    }
    struct fsxattr attributes = {};
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attributes).status());
    attributes.fsx_xflags = changed.xflags;
    return BackingIoctl<FS_IOC_FSSETXATTR>(fd, &attributes).status();
  }

  // What the file and the directory in `dir` show, and what is made now in the
  // directory, as `made`: it inherits the property.
  static absl::StatusOr<std::string> Shown(const std::string &dir,
                                           std::string_view made) {
    std::string file = absl::StrCat(dir, "/d/", made);
    std::string directory = absl::StrCat(file, "dir");
    RETURN_IF_ERROR(WriteFile(file));
    RETURN_IF_ERROR(Mkdir(directory));
    std::string shown;
    for (const std::string &path :
         {absl::StrCat(dir, "/f"), absl::StrCat(dir, "/d"), file, directory}) {
      ASSIGN_OR_RETURN(std::string xattrs, ShownXattrs(path));
      ASSIGN_OR_RETURN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
      int flags = 0;
      RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
      absl::StrAppend(&shown, xattrs, "flags ", flags, "\n");
    }
    return shown;
  }

  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string native_ = absl::StrCat(TestTmp(), "/native");
  std::string mnt_ = absl::StrCat(TestTmp(), "/served");
  std::string cache_db_ = absl::StrCat(TestTmp(), "/cache.db");
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(BtrfsCompressionTest, IsAsNatively) {
  ASSERT_THAT(Mkdir(mnt_), IsOk());
  // Before dcfs starts, so that the case's change is the only one it makes.
  for (const std::string &dir : {native_, source_}) {
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(dir, "/d")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/f")), IsOk());
    if (GetParam().before.empty()) continue;
    for (std::string_view name : {"/f", "/d"}) {
      ASSERT_THAT(BackingSetxattr(absl::StrCat(dir, name), kCompression,
                                  BlobOf(GetParam().before), 0),
                  IsOk());
    }
  }
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string before, Shown(native_, "before"));
  ASSERT_THAT(Shown(mnt_, "before"), IsOkAndHolds(before));

  for (const std::string &dir : {native_, mnt_}) {
    for (std::string_view name : {"/f", "/d"}) {
      ASSERT_THAT(Do(GetParam(), absl::StrCat(dir, name)), IsOk());
    }
  }
  ASSERT_OK_AND_ASSIGN(std::string after, Shown(native_, "after"));
  EXPECT_NE(after, before) << "the case changes nothing";
  EXPECT_THAT(Shown(mnt_, "after"), IsOkAndHolds(after));
}

constexpr ChangeCase kCases[] = {
    {.name = "SetFlagCompressed", .flags = FS_COMPR_FL},
    {.name = "SetFlagNotCompressed", .before = "zstd", .flags = FS_NOCOMP_FL},
    {.name = "ClearFlags", .before = "zstd", .flags = 0},
    {.name = "SetAnotherFlag",
     .before = "zstd",
     .flags = FS_COMPR_FL | FS_NOATIME_FL},
    {.name = "SetXflags", .before = "zstd", .xflags = FS_XFLAG_NOATIME},
    {.name = "SetProperty", .before = "zstd", .property = "lzo"},
    {.name = "SetPropertyNone", .before = "zstd", .property = "none"},
    {.name = "RemoveProperty", .before = "zstd", .property = ""},
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Changes, BtrfsCompressionTest,
                         ::testing::ValuesIn(kCases), [](const auto &changed) {
                           return std::string(changed.param.name);
                         });

}  // namespace
}  // namespace dcfs
