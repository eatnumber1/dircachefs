// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Case-insensitive (chattr +F) and encrypted (fscrypt) directories of an ext4
// (docs/plan/phases/16-reject-casefold-and-encrypted-dirs.md). The names in one
// are not always the bytes that a listing gave, so a cache of them would answer
// wrong (guest/kernel_facts_unkept_names_test.cc). dcfs serves none: below
// SOURCE each is an empty stub, and none can be SOURCE (WhyNamesCannotBeKept in
// dcfs/backing.h).
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_BIND)
#include <sys/wait.h>

#include <cerrno>
#include <cstdint>
#include <memory>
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
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/file_handle.h"
#include "dcfs/subvolume.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/unkept_names.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

// fsck(8)'s exit statuses.
constexpr int kNoErrors = 0;
constexpr int kCorrected = 1;

absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

absl::StatusOr<struct stat> StatOf(std::string_view path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}
int StatErrno(std::string_view path) {
  return StatusToErrno(StatOf(path).status());
}

enum class Kind : uint8_t { kCaseInsensitive, kEncrypted };

// What dcfs calls one.
std::string_view Why(Kind kind) {
  return kind == Kind::kCaseInsensitive ? "case-insensitive" : "encrypted";
}

class RefusedDirectoriesTest : public ::testing::TestWithParam<Kind> {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(root_), IsOk());
    ASSERT_THAT(Mkdir(src_), IsOk());
    ASSERT_THAT(Mkdir(mnt_), IsOk());
    ASSERT_THAT(Mkdir(Src("d")), IsOk());
    ASSERT_THAT(Mkdir(Src("plain")), IsOk());
    ASSERT_THAT(WriteFile(Src("plain/Name"), "plain"), IsOk());
  }
  void TearDown() override {
    if (dcfs_ != nullptr) EXPECT_THAT(dcfs_->Unmount(), IsOk());
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(src_, "/", name);
  }
  std::string Mnt(std::string_view name) const {
    return absl::StrCat(mnt_, "/", name);
  }

  // Has SOURCE's `d` be one, with a file in it.
  absl::Status MakeOne() {
    RETURN_IF_ERROR(GetParam() == Kind::kCaseInsensitive ? FoldCase(Src("d"))
                                                         : Encrypt(Src("d")));
    return WriteFile(Src("d/Name"), "inside");
  }

  absl::Status Start(std::vector<std::string> flags = {}) {
    ASSIGN_OR_RETURN(dcfs_, StartDcfsMount({.source = src_,
                                            .mountpoint = mnt_,
                                            .cache_db = cache_,
                                            .flags = std::move(flags)}));
    return absl::OkStatus();
  }
  absl::Status Stop() {
    absl::Status stopped = dcfs_->Unmount();
    dcfs_ = nullptr;
    return stopped;
  }

  absl::Status StopAndDeleteCache() {
    RETURN_IF_ERROR(Stop());
    for (std::string_view suffix : {"", "-wal", "-shm"}) {
      absl::Status gone = syscalls::unlink(absl::StrCat(cache_, suffix));
      if (!gone.ok() && StatusToErrno(gone) != ENOENT) return gone;
    }
    return absl::OkStatus();
  }

  // The exit status of fsck.dcfs in this mode.
  absl::StatusOr<int> Fsck(std::string_view mode) const {
    std::vector<std::string> argv = {"fsck.dcfs",
                                     "--with-source",
                                     std::string(mode),
                                     "-o",
                                     absl::StrCat("cache_db=", cache_),
                                     src_};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(kDcfsBinary, argv, Capture::kOutput));
    if (!WIFEXITED(run.wait_status)) {
      return InternalErrorBuilder() << run.output;
    }
    return WEXITSTATUS(run.wait_status);
  }

  // Expects that `d` is served as the stub that stands for SOURCE's.
  void ExpectAStub() const {
    ASSERT_OK_AND_ASSIGN(struct stat backing, StatOf(Src("d")));
    ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Mnt("d")));
    EXPECT_THAT(stub.st_ino, Ge(kPlaceholderNodeidBase));
    EXPECT_EQ(stub.st_mode, backing.st_mode);
    EXPECT_EQ(stub.st_uid, backing.st_uid);
    EXPECT_EQ(stub.st_mtim.tv_sec, backing.st_mtim.tv_sec);
    EXPECT_EQ(StatErrno(Mnt("d/Name")), ENOTSUP);
    EXPECT_EQ(StatErrno(Mnt("d/NAME")), ENOTSUP);
    EXPECT_EQ(StatusToErrno(ListDirectory(Mnt("d")).status()), ENOTSUP);
  }

  std::string root_ = absl::StrCat(
      TestTmp(), "/", Why(GetParam()), "-",
      ::testing::UnitTest::GetInstance()->current_test_info()->line());
  std::string src_ = root_ + "/src";
  std::string mnt_ = root_ + "/mnt";
  std::string cache_ = root_ + "/cache.db";
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RefusedDirectoriesTest, OneBelowSourceIsAnEmptyStub) {
  ASSERT_THAT(MakeOne(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  // Found by its name first, and then by the listing.
  ExpectAStub();
  EXPECT_THAT(ListDirectory(mnt_),
              IsOkAndHolds(UnorderedElementsAre("d", "plain")));
  ExpectAStub();
  EXPECT_THAT(dcfs_->Log(),
              IsOkAndHolds(HasSubstr(absl::StrCat(
                  "directory d under inode 1 is ", Why(GetParam()), ": "))));
  EXPECT_NE(StatusToErrno(WriteFile(Mnt("d/NAME"), "written")), 0);
  EXPECT_THAT(ReadFileToString(Src("d/Name")), IsOkAndHolds("inside"));
  // The directory beside it is as any other.
  EXPECT_THAT(ListDirectory(Mnt("plain")), IsOkAndHolds(ElementsAre("Name")));

  ASSERT_THAT(Stop(), IsOk());
  EXPECT_THAT(Fsck("-n"), IsOkAndHolds(kNoErrors));
  ASSERT_THAT(Start(), IsOk());
  ExpectAStub();
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RefusedDirectoriesTest, OneCannotBeSource) {
  ASSERT_THAT(MakeOne(), IsOk());
  src_ = Src("d");
  EXPECT_THAT(
      Start(),
      StatusIs(testing::_, HasSubstr(absl::StrCat("the source directory is ",
                                                  Why(GetParam())))));
}

// Whoever wants one served binds it over its name, which may be one of
// mountpoints=.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RefusedDirectoriesTest, OneCanBeBoundOverItsName) {
  ASSERT_THAT(MakeOne(), IsOk());
  for (bool is_mountpoint : {false, true}) {
    SCOPED_TRACE(is_mountpoint);
    std::vector<std::string> flags;
    if (is_mountpoint) flags.emplace_back("mountpoints=d");
    ASSERT_THAT(Start(flags), IsOk());
    if (is_mountpoint) {
      EXPECT_THAT(ListDirectory(Mnt("d")), IsOkAndHolds(IsEmpty()));
    }
    ASSERT_THAT(
        BackingMount(Src("d").c_str(), Mnt("d"), nullptr, MS_BIND, nullptr),
        IsOk());
    EXPECT_THAT(ReadFileToString(Mnt("d/Name")), IsOkAndHolds("inside"));
    ASSERT_THAT(BackingUmount2(Mnt("d"), 0), IsOk());
    ASSERT_THAT(Stop(), IsOk());
  }
}

// A cache that has the directory as any other: one that an older dcfs made, or
// of before the directory became one, behind dcfs. fsck.dcfs mends it.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RefusedDirectoriesTest, OneThatTheCacheHasAsAnyOtherIsNotListed) {
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(StatOf(Mnt("d")), IsOk());
  ASSERT_THAT(Stop(), IsOk());
  ASSERT_THAT(MakeOne(), IsOk());

  ASSERT_THAT(Start(), IsOk());
  EXPECT_EQ(StatusToErrno(ListDirectory(Mnt("d")).status()), ENOTSUP);
  EXPECT_EQ(StatErrno(Mnt("d/Name")), ENOTSUP);
  ASSERT_THAT(Stop(), IsOk());

  EXPECT_THAT(Fsck("-y"), IsOkAndHolds(kCorrected));
  EXPECT_THAT(Fsck("-n"), IsOkAndHolds(kNoErrors));
  ASSERT_THAT(Start(), IsOk());
  ExpectAStub();
}

// A handle that an NFS client has of before, once the cache is deleted: of the
// directory, and of a directory that is in it now, whose way up leads there.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RefusedDirectoriesTest, NoHandleLeadsIntoOne) {
  auto open = [&](const FileHandle &handle) -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor mount, OpenDirectory(mnt_));
    return handle.OpenOn(mount, O_RDONLY | O_DIRECTORY).status();
  };
  auto handle_of = [&](std::string_view name) -> absl::StatusOr<FileHandle> {
    ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, Mnt(name),
                                                      O_PATH | O_DIRECTORY));
    return FileHandle::FromFd(fd);
  };
  ASSERT_THAT(Mkdir(Src("d/inner")), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle outer, handle_of("d"));
  ASSERT_OK_AND_ASSIGN(FileHandle inner, handle_of("d/inner"));
  ASSERT_THAT(StopAndDeleteCache(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(open(outer), IsOk());
  ASSERT_THAT(open(inner), IsOk());
  ASSERT_THAT(StopAndDeleteCache(), IsOk());

  // Only an empty directory becomes one, and a plain one can be moved into a
  // case-insensitive one alone.
  ASSERT_THAT(syscalls::rename(Src("d/inner"), Src("inner")), IsOk());
  ASSERT_THAT(MakeOne(), IsOk());
  bool moves_in = GetParam() == Kind::kCaseInsensitive;
  if (moves_in) {
    ASSERT_THAT(syscalls::rename(Src("inner"), Src("d/inner")), IsOk());
  }
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(open(outer), Not(IsOk()));
  if (moves_in) EXPECT_THAT(open(inner), Not(IsOk()));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Kinds, RefusedDirectoriesTest,
                         ::testing::Values(Kind::kCaseInsensitive,
                                           Kind::kEncrypted),
                         [](const auto &kind) {
                           return std::string(kind.param ==
                                                      Kind::kCaseInsensitive
                                                  ? "CaseInsensitive"
                                                  : "Encrypted");
                         });

}  // namespace
}  // namespace dcfs
