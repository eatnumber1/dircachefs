// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How dcfs syncs a filesystem that promises no more than the manual pages do
// (SyncScheme::kEachObject): here an ext4 without a journal, whose changes no
// later one proves (formal/limitations/writeback_no_journal.cfg), and whose
// directories are written as a file's data is. What is done in which order is
// dcfs/dir_cache_fs_sync_test.cc's (SyncPointTest); this is that such a disk
// gets it: a power cut after a sync point takes nothing that the point has
// cleared, and a directory whose block could not be written is not forgotten.

#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";

class GenericSyncTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    // (commit is for a journal: none here, and the flusher is off.)
    ASSERT_THAT(Mount("ext4", ""), IsOk());
    cache_ = absl::StrCat(mount_point_, "-cache");
    ASSERT_THAT(Mkdir(cache_), IsOk());
  }
  absl::Status StartDaemon() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = mount_point_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = cache_ + "/dcfs.db"}));
    return absl::OkStatus();
  }
  // A periodic sync point, whole.
  static absl::Status Point() {
    return RunCommand({std::string(kTestutil), "sync-point", std::string(kMnt),
                       "--", "/bin/true"});
  }
  static std::string In(std::string_view name) {
    return absl::StrCat(kMnt, "/", name);
  }
  // A crash of the daemon and a start: its log says how many rows it recovered.
  absl::StatusOr<std::string> CrashAndStart() {
    RETURN_IF_ERROR(mount_->Crash());
    RETURN_IF_ERROR(StartDaemon());
    return mount_->Log();
  }

  std::string cache_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
};

TEST_F(GenericSyncTest, WhatAPointHasClearedIsOnTheDisk) {
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(Mkdir(In("d")), IsOk());
  ASSERT_THAT(Mkdir(In("d/in")), IsOk());
  ASSERT_THAT(WriteFile(In("d/f"), "stored"), IsOk());
  ASSERT_THAT(Point(), IsOk());
  // The power goes: nothing written after the point reaches the disk.
  ASSERT_THAT(DropWrites(), IsOk());
  // No row is left, with no later change to prove anything.
  EXPECT_THAT(CrashAndStart(), IsOkAndHolds(HasSubstr("recovered 0 dirty")));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount("ext4", ""), IsOk());
  EXPECT_THAT(ListDirectory(absl::StrCat(mount_point_, "/d")),
              IsOkAndHolds(UnorderedElementsAre("in", "f")));
  EXPECT_THAT(ListDirectory(absl::StrCat(mount_point_, "/d/in")),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ReadFileToString(absl::StrCat(mount_point_, "/d/f")),
              IsOkAndHolds("stored"));
  ASSERT_THAT(Unmount(), IsOk());
}

TEST_F(GenericSyncTest, ADirectoryThatCouldNotBeWrittenIsNotForgotten) {
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(Mkdir(In("other")), IsOk());
  ASSERT_THAT(Point(), IsOk());
  ASSERT_THAT(Mkdir(In("other/lost")), IsOk());
  ASSERT_THAT(FailWrites(), IsOk());
  ASSERT_THAT(Point(), IsOk());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(HasSubstr("could not be written")));
  // The disk works again, and an fsync of `other` would say so: its row, and
  // that of what it holds, stay all the same.
  // (A point does nothing without a change since the last one.)
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mkdir(In("synced")), IsOk());
  ASSERT_THAT(Point(), IsOk());
  EXPECT_THAT(CrashAndStart(), IsOkAndHolds(HasSubstr("recovered 2 dirty")));
  // A daemon that dies may have been told of one and not have marked it: what
  // was dirty then is in doubt, and stays through the next points.
  ASSERT_THAT(Mkdir(In("last")), IsOk());
  EXPECT_THAT(CrashAndStart(), IsOkAndHolds(HasSubstr("recovered 4 dirty")));
  ASSERT_THAT(Mkdir(In("later")), IsOk());
  ASSERT_THAT(Point(), IsOk());
  // (`later` too: the root, which holds its name, is in doubt.)
  EXPECT_THAT(CrashAndStart(), IsOkAndHolds(HasSubstr("recovered 5 dirty")));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
