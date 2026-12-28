// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// File handles, which an NFS server gives its clients: name_to_handle_at(2)
// and open_by_handle_at(2) through dcfs (docs/design.md, "Identity"). A handle
// outlives the daemon, as NFS servers restart under their clients, and the
// cache, and is ESTALE when its object is gone. The comments name the checks of
// the shell script this replaced.
#include <asm-generic/errno.h>
#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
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
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// A handle of the kernel's FUSE is the nodeid, eight bytes, and the
// generation (fs/fuse/inode.c:fuse_encode_fh, Linux v7.3-rc7).
constexpr size_t kGenerationAt = 8;
constexpr size_t kGenerationBytes = 4;
constexpr std::string_view kContents = "the file's contents";

uint64_t GenerationOf(const ExportedHandle &handle) {
  return handle.Field(kGenerationAt, kGenerationBytes);
}

class HandlesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(WriteFile(Src("file"), kContents), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = kMnt,
                                             .cache_db = cache_}));
    return absl::OkStatus();
  }

  absl::Status Stop() {
    RETURN_IF_ERROR(mount_->Unmount());
    mount_.reset();
    return absl::OkStatus();
  }

  // What the file that `handle` opens through the mount has in it.
  static absl::StatusOr<std::string> ReadBy(const ExportedHandle &handle) {
    ASSIGN_OR_RETURN(FileDescriptor mount,
                     BackingOpenat(DirFd::kCwd, kMnt, O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenByHandleAt(mount, handle.get(), O_RDONLY));
    return ReadAllFromBacking(file);
  }

  static int ErrorOf(const ExportedHandle &handle) {
    return StatusToErrno(ReadBy(handle).status());
  }

  static constexpr char kMnt[] = "/mnt";
  static constexpr char kFile[] = "/mnt/file";

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  std::string cache_ = absl::StrCat("/cache/", name_, ".db");
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// handle-basic-*.
TEST_F(HandlesTest, AHandleOpensItsFile) {
  ASSERT_OK_AND_ASSIGN(ExportedHandle file, ExportedHandle::Of(kFile));
  EXPECT_THAT(ReadBy(file), IsOkAndHolds(kContents));
  EXPECT_NE(GenerationOf(file), 0U);
  ASSERT_OK_AND_ASSIGN(ExportedHandle root, ExportedHandle::Of(kMnt));
  EXPECT_EQ(GenerationOf(root), 0U);
}

// doctored-gen-estale.
TEST_F(HandlesTest, AHandleOfAnotherGenerationIsStale) {
  ASSERT_OK_AND_ASSIGN(ExportedHandle file, ExportedHandle::Of(kFile));
  file.SetField(kGenerationAt, kGenerationBytes, GenerationOf(file) + 1);
  EXPECT_EQ(ErrorOf(file), ESTALE);
}

// handle-survives-restart-a, handle-stable-gen.
TEST_F(HandlesTest, AHandleSurvivesARestart) {
  ASSERT_OK_AND_ASSIGN(ExportedHandle before, ExportedHandle::Of(kFile));
  ASSERT_THAT(Stop(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(ReadBy(before), IsOkAndHolds(kContents));
  ASSERT_OK_AND_ASSIGN(ExportedHandle after, ExportedHandle::Of(kFile));
  EXPECT_EQ(GenerationOf(after), GenerationOf(before));
}

// recycled-inode-*: the file is removed behind dcfs, which is not told, and
// its inode number is most likely given to a new one. Whether it was or not,
// the old handle opens nothing: dcfs opens an object by the handle that the
// backing filesystem gave it. Nothing here has the file open, which would keep
// its inode.
TEST_F(HandlesTest, AHandleOfARecycledInodeIsStale) {
  constexpr int kNewFiles = 20;
  ASSERT_OK_AND_ASSIGN(ExportedHandle old, ExportedHandle::Of(kFile));
  ASSERT_THAT(ReadFileToString(kFile), IsOkAndHolds(kContents));
  ASSERT_OK_AND_ASSIGN(struct stat was,
                       BackingFstatat(DirFd::kCwd, Src("file"), 0));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Src("file"), 0), IsOk());
  bool reused = false;
  for (int i = 0; i < kNewFiles; ++i) {
    std::string path = Src(absl::StrCat("new", i));
    ASSERT_THAT(WriteFile(path, "another file"), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat is, BackingFstatat(DirFd::kCwd, path, 0));
    reused |= is.st_ino == was.st_ino;
  }
  RecordProperty("inode_reused", reused ? "yes" : "no");
  // An NFS server restarts while its backing filesystem changes.
  ASSERT_THAT(Stop(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(ListDirectory(kMnt), IsOk());
  EXPECT_EQ(ErrorOf(old), ESTALE) << "reused: " << reused;
}

// db-wipe-*: a new cache gives the file the same generation, the backing's.
TEST_F(HandlesTest, AHandleOfAWipedCacheOpensItsFile) {
  ASSERT_OK_AND_ASSIGN(ExportedHandle old, ExportedHandle::Of(kFile));
  ASSERT_THAT(Stop(), IsOk());
  for (std::string_view suffix : {"", "-wal", "-shm", "-journal"}) {
    RemoveAll(absl::StrCat(cache_, suffix));
  }
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(ReadBy(old), IsOkAndHolds(kContents));
  ASSERT_OK_AND_ASSIGN(ExportedHandle after, ExportedHandle::Of(kFile));
  EXPECT_EQ(GenerationOf(after), GenerationOf(old));
}

}  // namespace
}  // namespace dcfs
