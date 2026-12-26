// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/cache_fs_regime.h"

#include <linux/magic.h>

#include <string>
#include <string_view>

#include "absl/base/log_severity.h"
#include "absl/log/scoped_mock_log.h"
#include "bedrock/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kDb[] = "/var/lib/dcfs/cache.db";

TEST(CacheFsRegimeWarningsTest, XfsBtrfsAndTmpfsAreInside) {
  EXPECT_THAT(CacheFsRegimeWarnings({.type = XFS_SUPER_MAGIC}, kDb), IsEmpty());
  EXPECT_THAT(CacheFsRegimeWarnings({.type = BTRFS_SUPER_MAGIC}, kDb),
              IsEmpty());
  EXPECT_THAT(CacheFsRegimeWarnings({.type = TMPFS_MAGIC}, kDb), IsEmpty());
}

TEST(CacheFsRegimeWarningsTest, Ext4WithAnOrderingJournalIsInside) {
  for (std::string_view options :
       {"rw\nerrors=continue\ndata=ordered\n", "rw\ndata=journal\n"}) {
    EXPECT_THAT(CacheFsRegimeWarnings({.type = EXT4_SUPER_MAGIC,
                                       .ext4_options = std::string(options)},
                                      kDb),
                IsEmpty())
        << options;
  }
}

TEST(CacheFsRegimeWarningsTest, Ext4WritebackWarns) {
  EXPECT_THAT(CacheFsRegimeWarnings(
                  {.type = EXT4_SUPER_MAGIC,
                   .ext4_options = "rw\nerrors=continue\ndata=writeback\n"},
                  kDb),
              ElementsAre(AllOf(
                  HasSubstr("cache.db"), HasSubstr("data=writeback"),
                  HasSubstr("torn or stale"), HasSubstr("data=ordered"))));
}

// An ext4 with no journal shows no data= line at all.
TEST(CacheFsRegimeWarningsTest, Ext4WithoutAJournalWarns) {
  EXPECT_THAT(
      CacheFsRegimeWarnings({.type = EXT4_SUPER_MAGIC,
                             .ext4_options = "rw\nerrors=continue\nbarrier\n"},
                            kDb),
      ElementsAre(AllOf(HasSubstr("no journal"), HasSubstr("torn or stale"))));
  EXPECT_THAT(CacheFsRegimeWarnings(
                  {.type = EXT4_SUPER_MAGIC, .ext4_options = ""}, kDb),
              ElementsAre(HasSubstr("no journal")));
}

// The word only counts as a whole line.
TEST(CacheFsRegimeWarningsTest, AnOptionContainingTheWordIsNotTheMode) {
  EXPECT_THAT(CacheFsRegimeWarnings({.type = EXT4_SUPER_MAGIC,
                                     .ext4_options = "rw\nxdata=ordered\n"},
                                    kDb),
              ElementsAre(HasSubstr("no journal")));
}

TEST(CacheFsRegimeWarningsTest, AnyOtherFilesystemWarnsByName) {
  EXPECT_THAT(CacheFsRegimeWarnings({.type = FUSE_SUPER_MAGIC}, kDb),
              ElementsAre(AllOf(
                  HasSubstr("cache.db"), HasSubstr("filesystem of type fuse"),
                  HasSubstr("does not cover"), HasSubstr("torn or stale"))));
  EXPECT_THAT(CacheFsRegimeWarnings({.type = NFS_SUPER_MAGIC}, kDb),
              ElementsAre(HasSubstr("type nfs")));
}

TEST(CacheFsRegimeWarningsTest, AnUnknownTypeIsNamedInHex) {
  EXPECT_THAT(CacheFsRegimeWarnings({.type = 0x2FC12FC1}, kDb),
              ElementsAre(HasSubstr("type 0x2fc12fc1")));
  EXPECT_EQ(FilesystemTypeName(0x1234), "0x1234");
}

TEST(Ext4DeviceNameTest, ASlashInADiskNameIsABang) {
  EXPECT_EQ(Ext4DeviceName("cciss/c0d0p1"), "cciss!c0d0p1");
  EXPECT_EQ(Ext4DeviceName("nvme0n1p2"), "nvme0n1p2");
  EXPECT_EQ(Ext4DeviceName("dm-0"), "dm-0");
}

// A check that cannot run says so and does not stop the start.
TEST(WarnIfOutsideCrashContractTest, AFilesystemThatCannotBeReadIsReported) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, testing::_,
                       AllOf(HasSubstr("could not tell whether"),
                             HasSubstr("/no/such/cache.db"))));
  log.StartCapturingLogs();
  FileDescriptor closed;
  WarnIfOutsideCrashContract(closed, "/no/such/cache.db");
}

}  // namespace
}  // namespace dcfs
