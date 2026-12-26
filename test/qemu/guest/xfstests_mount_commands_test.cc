// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_mount_commands.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;

constexpr std::string_view kCache = "dcfs.cache_db=/cache/backing_test_fs.db";

XfstestsMountCommand Mount(const std::vector<std::string> &args) {
  return XfstestsMountCommandFor(args);
}

TEST(XfstestsMountCommandTest, ADcfsMountGetsACacheDatabaseOfItsSource) {
  for (std::string_view type : {"fuse", "fuse.dcfs", "dcfs"}) {
    XfstestsMountCommand command =
        Mount({"-t", std::string(type), "/backing/test/fs", "/mnt/test"});
    EXPECT_THAT(command.argv,
                ElementsAre("/bin/mount", "-t", "fuse.dcfs", "-o", kCache,
                            "/backing/test/fs", "/mnt/test"));
    EXPECT_EQ(command.times, "relatime,diratime");
  }
}

TEST(XfstestsMountCommandTest, KeepsTheOtherArgumentsAndTheOptionsOfDcfs) {
  EXPECT_THAT(Mount({"-v", "-o", "ro,allow_other", "/backing/test/fs",
                     "/mnt/test", "-o", "dcfs.sync_timer=0", "-t", "fuse"})
                  .argv,
              ElementsAre("/bin/mount", "-t", "fuse.dcfs", "-o",
                          absl::StrCat(
                              kCache, ",dcfs.ro,allow_other,dcfs.sync_timer=0"),
                          "-v", "/backing/test/fs", "/mnt/test"));
}

TEST(XfstestsMountCommandTest, NativeOptionsAreTheBackings) {
  XfstestsMountCommand command =
      Mount({"-t", "fuse.dcfs", "-o", "noatime,nodiratime", "-o",
             "lazytime,nosuid", "/backing/test/fs", "/mnt/test"});
  EXPECT_THAT(command.argv,
              ElementsAre("/bin/mount", "-t", "fuse.dcfs", "-o", kCache,
                          "/backing/test/fs", "/mnt/test"));
  EXPECT_EQ(command.times, "noatime,nodiratime,lazytime,nosuid");
  // The last of the access time options counts.
  EXPECT_EQ(Mount({"-t", "fuse.dcfs", "-o", "relatime,strictatime",
                   "/backing/test/fs", "/mnt/test"})
                .times,
            "strictatime,diratime");
}

TEST(XfstestsMountCommandTest, AnyOtherMountIsAsItWas) {
  for (const std::vector<std::string> &args :
       std::vector<std::vector<std::string>>{
           {},
           {"-t", "ext4", "-o", "ro,noatime", "/dev/vdb", "/mnt/scratch"},
           {"-t", "fuse.dcfs", "-o", "remount,ro", "/backing/test/fs",
            "/mnt/test"},
           {"-t", "fuse.dcfs", "/mnt/test"},
           {"--bind", "/a", "/b"},
           {"/a", "/b", "-o"},
           {"/a", "/b", "-t"}}) {
    XfstestsMountCommand command = Mount(args);
    std::vector<std::string> as_it_was = {"/bin/mount"};
    as_it_was.insert(as_it_was.end(), args.begin(), args.end());
    EXPECT_THAT(command.argv, ElementsAreArray(as_it_was));
    EXPECT_THAT(command.times, IsEmpty());
  }
}

constexpr std::string_view kMountinfo =
    "24 1 254:0 / / rw - ext4 /dev/vda rw\n"
    "30 24 254:16 / /backing/test rw shared:1 - ext4 /dev/vdb rw\n"
    "31 24 0:40 / /mnt/first rw - fuse.dcfs /backing/test/fs rw\n"
    "32 24 0:41 / /mnt/a\\040b rw shared:2 - fuse.dcfs /backing/test/fs rw\n"
    "33 24 0:42 / /mnt/other rw - fuse.dcfs /backing/test rw\n"
    "34 24 0:43 / /mnt/tmp rw - tmpfs /source rw\n";

TEST(XfstestsUmountCommandTest, TheSourceOfADcfsMountIsItsLastMountPoint) {
  EXPECT_THAT(
      XfstestsUmountCommand(std::vector<std::string>{"-l", "/backing/test/fs"},
                            kMountinfo),
      ElementsAre("/bin/umount", "-c", "-l", "/mnt/a b"));
}

TEST(XfstestsUmountCommandTest, AnyOtherArgumentIsAsItWas) {
  // The first is a mount point, though the source of a dcfs mount too.
  for (std::string_view arg :
       {"/backing/test", "/mnt/first", "/dev/vdb", "/source", "/backing"}) {
    EXPECT_THAT(XfstestsUmountCommand(
                    std::vector<std::string>{std::string(arg)}, kMountinfo),
                ElementsAre("/bin/umount", "-c", arg));
  }
}

}  // namespace
}  // namespace dcfs
