// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// XFS shows root each of an object's two ACLs under two names, system.* and
// trusted.SGI_* (kernel_facts_xfs_acl_test.cc): whichever of them a change
// goes to, and whatever else changes an ACL, dcfs shows both as XFS does (row
// F3223). Each case is done natively and through dcfs, which has everything in
// its cache before the change.
#include <linux/posix_acl.h>
#include <sys/types.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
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
using ::testing::HasSubstr;

constexpr std::string_view kAccess = "system.posix_acl_access";
constexpr std::string_view kDefault = "system.posix_acl_default";
constexpr std::string_view kSgiAccess = "trusted.SGI_ACL_FILE";
constexpr std::string_view kSgiDefault = "trusted.SGI_ACL_DEFAULT";

constexpr mode_t kSetuidMode = 06750;
constexpr mode_t kChangedMode = 0710;
constexpr mode_t kLastMode = 0700;

enum class Change {
  kChmod,
  kChown,
  kCreateBelow,  // a file and a directory in it
  kSetXattr,
  kCopyXattr,  // set to what a file has whose ACL names another user
  kRemoveXattr,
};

struct ChangeCase {
  std::string_view name;
  Change change = Change::kChmod;
  std::string_view on;  // the directory, or what is in it
  std::string_view xattr = {};
  std::vector<uint8_t> value = {};

  friend void PrintTo(const ChangeCase &changed,
                      std::ostream *absl_nonnull out) {
    *out << changed.name;
  }
};

constexpr std::string_view kDir;
constexpr std::string_view kFile = "/f";

class XfsAclNamesTest : public ::testing::TestWithParam<ChangeCase> {
 protected:
  void SetUp() override {
    for (const std::string &dir : {source_, native_, mnt_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
  }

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

  // Makes the directory `dir`, with both ACLs, and a setuid file in it with an
  // access ACL.
  static absl::Status Make(const std::string &dir) {
    RETURN_IF_ERROR(Mkdir(dir));
    std::string file = absl::StrCat(dir, "/f");
    RETURN_IF_ERROR(WriteFile(file));
    for (const std::string &path : {dir, file}) {
      RETURN_IF_ERROR(BackingSetxattr(path, kAccess, SearchedBy(kAliceUid), 0));
    }
    // For a chown to change.
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, file, kSetuidMode, 0));
    return BackingSetxattr(dir, kDefault, SearchedBy(kAliceUid), 0);
  }

  // `another`: an ACL as XFS has it on the disk.
  static absl::Status Do(const ChangeCase &changed, const std::string &dir,
                         const std::vector<uint8_t> &another) {
    std::string path = absl::StrCat(dir, changed.on);
    switch (changed.change) {
      case Change::kChmod:
        return BackingFchmodat(DirFd::kCwd, path, kChangedMode, 0);
      case Change::kChown:
        return BackingFchownat(DirFd::kCwd, path, kBobUid, kBobGid, 0);
      case Change::kCreateBelow:
        RETURN_IF_ERROR(WriteFile(absl::StrCat(path, "/new")));
        return Mkdir(absl::StrCat(path, "/newdir"));
      case Change::kSetXattr:
        return BackingSetxattr(path, changed.xattr, changed.value, 0);
      case Change::kCopyXattr:
        return BackingSetxattr(path, changed.xattr, another, 0);
      case Change::kRemoveXattr:
        return BackingRemovexattr(path, changed.xattr);
    }
  }

  // What `dir` and all that is in it show.
  static absl::StatusOr<std::string> Shown(const std::string &dir) {
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    std::ranges::sort(names);
    ASSIGN_OR_RETURN(std::string shown, ShownXattrs(dir));
    for (const std::string &name : names) {
      ASSIGN_OR_RETURN(std::string of_name,
                       ShownXattrs(absl::StrCat(dir, "/", name)));
      absl::StrAppend(&shown, name, ": ", of_name);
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
TEST_P(XfsAclNamesTest, BothNamesAreAsNatively) {
  // Another ACL as it is on the disk.
  std::string other = absl::StrCat(native_, "/other");
  ASSERT_THAT(WriteFile(other), IsOk());
  ASSERT_THAT(BackingSetxattr(other, kAccess, SearchedBy(kBobUid), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> sgi, XattrOf(other, kSgiAccess));

  std::string natively = absl::StrCat(native_, "/d");
  std::string through_dcfs = absl::StrCat(mnt_, "/d");
  // Before dcfs starts, so that the case's change is the only one it makes.
  for (const std::string &dir : {natively, absl::StrCat(source_, "/d")}) {
    ASSERT_THAT(Make(dir), IsOk());
  }
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string before, Shown(natively));
  EXPECT_THAT(before, HasSubstr(kSgiAccess));
  EXPECT_THAT(before, HasSubstr(kSgiDefault));
  ASSERT_THAT(Shown(through_dcfs), IsOkAndHolds(before));

  for (const std::string &dir : {natively, through_dcfs}) {
    ASSERT_THAT(Do(GetParam(), dir, sgi), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string after, Shown(natively));
  EXPECT_NE(after, before) << "the case changes nothing";
  EXPECT_THAT(Shown(through_dcfs), IsOkAndHolds(after));

  // What the cache alone says, and what is read again after a crash.
  ASSERT_THAT(dcfs_->Unmount(), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  EXPECT_THAT(Shown(through_dcfs), IsOkAndHolds(after));
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, natively, kLastMode, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, through_dcfs, kLastMode, 0), IsOk());
  ASSERT_THAT(dcfs_->Crash(), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_OK_AND_ASSIGN(after, Shown(natively));
  EXPECT_THAT(Shown(through_dcfs), IsOkAndHolds(after));
}

std::vector<ChangeCase> Cases() {
  auto set = [](std::string_view name, std::string_view on,
                std::string_view xattr, std::vector<uint8_t> value) {
    return ChangeCase{.name = name,
                      .change = Change::kSetXattr,
                      .on = on,
                      .xattr = xattr,
                      .value = std::move(value)};
  };
  auto change = [](std::string_view name, Change how, std::string_view on,
                   std::string_view xattr = {}) {
    return ChangeCase{.name = name, .change = how, .on = on, .xattr = xattr};
  };
  // What a mode of 0750 says, which leaves no ACL.
  std::vector<uint8_t> as_the_mode = PosixAcl(
      {{.tag = ACL_USER_OBJ, .perm = ACL_READ | ACL_WRITE | ACL_EXECUTE},
       {.tag = ACL_GROUP_OBJ, .perm = ACL_READ | ACL_EXECUTE},
       {.tag = ACL_OTHER, .perm = 0}});
  // One entry of a tag that there is not: XFS takes it, and
  // system.posix_acl_access then cannot be read.
  constexpr uint8_t kNoTag = 3;
  std::vector<uint8_t> no_acl = {0, 0, 0, 1, 0, 0, 0, kNoTag,
                                 0, 0, 0, 0, 0, 0, 0, 0};
  return {
      change("Chmod", Change::kChmod, kFile),
      change("ChmodOfTheDirectory", Change::kChmod, kDir),
      change("ChownOfASetuidFile", Change::kChown, kFile),
      change("CreateBelowADefault", Change::kCreateBelow, kDir),
      set("SetAccess", kFile, kAccess, SearchedBy(kBobUid)),
      set("SetAccessThatTheModeSays", kFile, kAccess, as_the_mode),
      set("SetDefault", kDir, kDefault, SearchedBy(kBobUid)),
      set("SetSgiAccessThatIsNoAcl", kFile, kSgiAccess, no_acl),
      change("SetSgiAccess", Change::kCopyXattr, kFile, kSgiAccess),
      change("SetSgiDefault", Change::kCopyXattr, kDir, kSgiDefault),
      change("RemoveAccess", Change::kRemoveXattr, kFile, kAccess),
      change("RemoveDefault", Change::kRemoveXattr, kDir, kDefault),
      change("RemoveSgiAccess", Change::kRemoveXattr, kFile, kSgiAccess),
      change("RemoveSgiDefault", Change::kRemoveXattr, kDir, kSgiDefault),
  };
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Changes, XfsAclNamesTest, ::testing::ValuesIn(Cases()),
                         [](const auto &changed) {
                           return std::string(changed.param.name);
                         });

}  // namespace
}  // namespace dcfs
