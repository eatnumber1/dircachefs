// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The objects no fsync of their own can make durable
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md, "Which objects cannot
// be fsynced"): a symbolic link, a FIFO, a socket and a device node. No
// descriptor of them reaches the filesystem's fsync (special_objects_fsync_test
// pins that, once), so their names and inodes are made durable by the fsync of
// their directory, which this pins with a power cut (dm-flakey's drop_writes)
// on each filesystem: the new objects are there after it, and an object made
// after the fsync is not (the control that shows the cut dropped what it
// should). Citations are Linux v6.18.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/special_objects.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

class SpecialObjectFactsTest : public FailingDiskTest {};

// What the object is, as the disk shows it after the cut: the type, the
// target of a symbolic link, the numbers of a device node.
std::string Described(const std::string &path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  if (!st.ok()) return Result(st.status());
  switch (st->st_mode & S_IFMT) {
    case S_IFLNK: {
      absl::StatusOr<std::string> target = syscalls::readlink(path);
      return target.ok() ? absl::StrCat("symlink to ", *target)
                         : Result(target.status());
    }
    case S_IFIFO:
      return "fifo";
    case S_IFSOCK:
      return "socket";
    case S_IFCHR:
      return absl::StrFormat("char device %u:%u", major(st->st_rdev),
                             minor(st->st_rdev));
    default:
      return absl::StrFormat("mode %o", st->st_mode);
  }
}

// A new symbolic link, FIFO, socket and device node in a directory, then the
// directory's fsync, and the disk drops every write after it: all four are
// there with their targets and numbers, and a symbolic link made after the
// fsync is not (it was never durable, so the cut dropped something).
TEST_F(SpecialObjectFactsTest,
       TheirDirectorysFsyncAloneKeepsThemOverAPowerCut) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  std::string dir = absl::StrCat(mount_point_, "/dir");
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  {
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
    // The directory itself is durable: only its entries are in question.
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
    for (const Special &special : Specials()) {
      ASSERT_THAT(special.make(absl::StrCat(dir, "/", special.name)), IsOk());
    }
    ASSERT_EQ(Result(BackingFsync(held)), "ok");
    ASSERT_THAT(
        BackingSymlinkat("later", DirFd::Cwd(), absl::StrCat(dir, "/after")),
        IsOk());
    ASSERT_THAT(DropWrites(), IsOk());
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  std::vector<std::string> found;
  for (std::string_view name :
       {"symlink", "fifo", "socket", "device node", "after"}) {
    found.push_back(
        absl::StrCat(name, ": ", Described(absl::StrCat(dir, "/", name))));
  }
  ASSERT_THAT(Unmount(), IsOk());
  EXPECT_THAT(found,
              ElementsAre("symlink: symlink to the-target", "fifo: fifo",
                          "socket: socket", "device node: char device 1:3",
                          "after: ENOENT"));
}

}  // namespace
}  // namespace dcfs
