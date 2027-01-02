// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// PendingDeletes by itself: which deletes are tried again, and what ends that.
// What makes them, and the delete itself, are dir_cache_fs_test.cc's.
#include "dcfs/pending_deletes.h"

#include <fcntl.h>
#include <sys/types.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/open_files.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr InodeId kFile = 20;
constexpr InodeId kOther = 21;
constexpr mode_t kFileMode = 0600;

FileDescriptor Opened(const std::string &path, int flags) {
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, path, flags | O_CLOEXEC, kFileMode);
  CHECK_OK(opened);
  return *std::move(opened);
}
FileDescriptor FileWithNoName() {
  return Opened(::testing::TempDir(), O_TMPFILE | O_RDWR);
}
FileDescriptor FileWithAName() {
  return Opened(absl::StrCat(::testing::TempDir(), "/named"), O_CREAT | O_RDWR);
}

class PendingDeletesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    ASSERT_THAT(Migrate(db_, RootIdentity{.backing_ino = 1,
                                          .backing_gen = 0,
                                          .btime = std::nullopt}),
                IsOk());
    for (InodeId id : {kFile, kOther}) {
      ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO inodes (id, backing_ino, "
                                        "backing_gen, fuse_gen) VALUES (",
                                        id, ", ", id, ", 0, 1)")),
                  IsOk());
    }
  }

  // The deletes that a retry makes, in their order. One that works is dropped,
  // as DirCacheFS does; `refuses` ones do not, and leave the descriptor.
  std::vector<InodeId> Retry(bool refuses = false,
                             std::optional<InodeId> open = std::nullopt) {
    std::vector<InodeId> tried;
    had_descriptor_.clear();
    deletes_.Retry(
        request_, [&](InodeId id) { return id == open; },
        PendingDeletes::Retire([&](InodeId id, HeldFd &held) -> absl::Status {
          tried.push_back(id);
          had_descriptor_.push_back(held != nullptr);
          if (refuses) {
            return bedrock::InternalErrorBuilder() << "refused";
          }
          held = HeldFd();
          deletes_.Drop(id);
          return absl::OkStatus();
        }));
    return tried;
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What a test passes to the functions that it calls itself.
  OwnRequest request_;
  PendingDeletes deletes_{ctx_};
  // Whether each delete of the last Retry had the object's descriptor.
  std::vector<bool> had_descriptor_;
};

TEST_F(PendingDeletesTest, ARefusedDeleteIsTriedUntilItWorks) {
  deletes_.NoteRefused(kOther, HeldFd());
  deletes_.NoteRefused(kFile, HeldFd(FileWithNoName()));
  EXPECT_THAT(Retry(/*refuses=*/true), ElementsAre(kFile, kOther));
  EXPECT_THAT(Retry(), ElementsAre(kFile, kOther));
  EXPECT_THAT(had_descriptor_, ElementsAre(true, false));
  EXPECT_THAT(Retry(), IsEmpty());
}

TEST_F(PendingDeletesTest, OneThatIsDroppedIsNotTriedAgain) {
  deletes_.NoteRefused(kFile, HeldFd(FileWithNoName()));
  deletes_.Drop(kFile);
  EXPECT_THAT(Retry(), IsEmpty());
}

// Only the descriptors go with the kernel's last FORGET.
TEST_F(PendingDeletesTest, ARefusedDeleteOutlivesTheNodeid) {
  deletes_.NoteRefused(kFile, HeldFd(FileWithNoName()));
  deletes_.NoteUnread(kOther, FileWithNoName());
  deletes_.Forgotten(kFile);
  deletes_.Forgotten(kOther);
  EXPECT_THAT(Retry(), ElementsAre(kFile));
  EXPECT_THAT(had_descriptor_, ElementsAre(false));
}

TEST_F(PendingDeletesTest, TheRowOfALaterObjectIsNotDeleted) {
  deletes_.NoteRefused(kFile, HeldFd());
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET fuse_gen = 2 WHERE id = ", kFile)),
              IsOk());
  EXPECT_THAT(Retry(), IsEmpty());
}

TEST_F(PendingDeletesTest, AnObjectWithANameAgainKeepsItsRow) {
  deletes_.NoteRefused(kFile, HeldFd(FileWithAName()));
  EXPECT_THAT(Retry(), IsEmpty());
  // A directory's count is not of its names.
  deletes_.NoteRefused(kFile,
                       HeldFd(Opened(::testing::TempDir(), O_DIRECTORY)));
  EXPECT_THAT(Retry(), ElementsAre(kFile));
}

TEST_F(PendingDeletesTest, OneThatCannotBeReadWaits) {
  deletes_.NoteRefused(kFile, HeldFd(FileDescriptor()));
  deletes_.NoteUnread(kOther, FileDescriptor());
  EXPECT_THAT(Retry(), IsEmpty());
  // Both are still there.
  deletes_.Forgotten(kFile);
  EXPECT_THAT(Retry(), ElementsAre(kFile));
  deletes_.NoteUnread(kOther, FileWithNoName());
  EXPECT_THAT(Retry(), ElementsAre(kOther));
}

TEST_F(PendingDeletesTest, AnUnreadObjectIsDeletedOnlyIfItHasNoName) {
  deletes_.NoteUnread(kFile, FileWithNoName());
  deletes_.NoteUnread(kOther, FileWithAName());
  EXPECT_THAT(Retry(), ElementsAre(kFile));
  EXPECT_THAT(had_descriptor_, ElementsAre(true));
  EXPECT_THAT(Retry(), IsEmpty());
}

TEST_F(PendingDeletesTest, TheLastReleaseSeesToAnUnreadObjectThatIsOpen) {
  deletes_.NoteUnread(kFile, FileWithNoName());
  EXPECT_THAT(Retry(/*refuses=*/false, /*open=*/kFile), IsEmpty());
  EXPECT_THAT(Retry(), IsEmpty());
}

}  // namespace
}  // namespace dcfs
