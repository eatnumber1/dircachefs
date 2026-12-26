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

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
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

constexpr mode_t kModeBits = 07777;
// chosen: a mode and an owner that no default gives, so that a file made with
// nothing of its create-time metadata would show.
constexpr mode_t kFileMode = 0640;
constexpr mode_t kDirectoryMode = 0750;
constexpr mode_t kOpenDirectory = 0777;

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
    case S_IFREG:
    case S_IFDIR:
      return absl::StrFormat("%s mode %o owner %u:%u",
                             S_ISDIR(st->st_mode) ? "directory" : "file",
                             st->st_mode & kModeBits, st->st_uid, st->st_gid);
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

// A new regular file and a new directory, made with a mode and an owner, are
// there with them after a cut that follows their parent's fsync alone; the
// file made after the fsync is not.
TEST_F(SpecialObjectFactsTest, ANewFileAndDirectoryKeepTheirMetadataOverACut) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  std::string dir = absl::StrCat(mount_point_, "/metadata_dir");
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  {
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
    std::string file = absl::StrCat(dir, "/file");
    std::string sub = absl::StrCat(dir, "/sub");
    std::string late = absl::StrCat(dir, "/late");
    // Made by a user, so that the owner is part of the creation.
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), dir, kOpenDirectory, 0), IsOk());
    Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {}};
    ASSERT_THAT(InChild(
                    [&]() -> absl::StatusOr<std::string> {
                      RETURN_IF_ERROR(BackingOpenat(DirFd::Cwd(), file,
                                                    O_WRONLY | O_CREAT | O_EXCL,
                                                    kFileMode)
                                          .status());
                      RETURN_IF_ERROR(
                          BackingMkdirat(DirFd::Cwd(), sub, kDirectoryMode));
                      return std::string();
                    },
                    alice),
                IsOk());
    // And one whose owner is changed after its creation.
    ASSERT_THAT(BackingOpenat(DirFd::Cwd(), late, O_WRONLY | O_CREAT | O_EXCL,
                              kFileMode),
                IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), late, kAliceUid, kAliceGid, 0),
                IsOk());
    ASSERT_EQ(Result(BackingFsync(held)), "ok");
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/after")), IsOk());
    ASSERT_THAT(DropWrites(), IsOk());
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  std::vector<std::string> found;
  for (std::string_view name : {"file", "sub", "late", "after"}) {
    found.push_back(
        absl::StrCat(name, ": ", Described(absl::StrCat(dir, "/", name))));
  }
  ASSERT_THAT(Unmount(), IsOk());
  // The owner and the mode at the creation are there, and so is the owner a
  // later chown gave (on xfs the chown joins the checkpoint the directory's
  // fsync forces: not something to rest on).
  EXPECT_THAT(found, ElementsAre("file: file mode 640 owner 1000:1000",
                                 "sub: directory mode 750 owner 1000:1000",
                                 "late: file mode 640 owner 1000:1000",
                                 "after: ENOENT"));
}

// A change that takes an object from directory "a" to "b", synced by the fsync
// of one directory alone: what is in both after a power cut. A link made after
// that fsync is the control: it is not there, so the cut dropped something.
class MovedObjectFactsTest : public SpecialObjectFactsTest {
 protected:
  std::string At(std::string_view path) {
    return absl::StrCat(
        mount_point_, "/",
        testing::UnitTest::GetInstance()->current_test_info()->name(), cuts_,
        "/", path);
  }

  // Runs `change`, fsyncs `synced`, makes the control, cuts the power, and
  // appends each of `names` that is there.
  void Cut(absl::FunctionRef<absl::Status()> change, std::string_view synced,
           const std::vector<std::string> &names,
           std::vector<std::string> &found) {
    SCOPED_TRACE(synced);
    ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
    ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
    {
      for (std::string_view dir : {"", "a", "b", "a/sub"}) {
        ASSERT_THAT(Mkdir(At(dir)), IsOk());
      }
      ASSERT_THAT(WriteFile(At("a/f")), IsOk());
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
      ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
      ASSERT_THAT(change(), IsOk());
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor held,
          BackingOpenat(DirFd::Cwd(), At(synced), O_RDONLY | O_DIRECTORY));
      ASSERT_EQ(Result(BackingFsync(held)), "ok");
      ASSERT_THAT(BackingSymlinkat("later", DirFd::Cwd(), At("b/after")),
                  IsOk());
      ASSERT_THAT(DropWrites(), IsOk());
    }
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
    for (const std::string &name : names) {
      if (BackingFstatat(DirFd::Cwd(), At(name), AT_SYMLINK_NOFOLLOW).ok()) {
        found.push_back(name);
      }
    }
    EXPECT_EQ(Described(At("b/after")), "ENOENT");
    ASSERT_THAT(Unmount(), IsOk());
    ++cuts_;
  }
  absl::Status Move(std::string_view from, std::string_view to) {
    return BackingRenameat2(DirFd::Cwd(), At(from), DirFd::Cwd(), At(to), 0);
  }

 private:
  int cuts_ = 0;  // Each has directories of its own.
};

TEST_F(MovedObjectFactsTest, ALinksOwnDirectorysFsyncKeepsIt) {
  std::vector<std::string> found;
  ASSERT_NO_FATAL_FAILURE(Cut(
      [&] {
        return BackingLinkat(DirFd::Cwd(), At("a/f"), DirFd::Cwd(),
                             At("b/link"), 0);
      },
      "b", {"a/f", "b/link"}, found));
  EXPECT_THAT(found, ElementsAre("a/f", "b/link"));
}

// The fsync of either parent has the rename whole; but on btrfs the new one's
// alone leaves the old name too, where dcfs syncs by a commit of everything.
TEST_F(MovedObjectFactsTest, EitherDirectorysFsyncKeepsARename) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  for (std::string_view synced : {"b", "a"}) {
    std::vector<std::string> found;
    ASSERT_NO_FATAL_FAILURE(
        Cut([&] { return Move("a/f", "b/f"); }, synced, {"a/f", "b/f"}, found));
    std::vector<std::string> whole = {"b/f"};
    if (fs == "btrfs" && synced == "b") whole = {"a/f", "b/f"};
    EXPECT_EQ(found, whole) << synced;
  }
}

TEST_F(MovedObjectFactsTest, AMovedDirectorysOwnFsyncKeepsItsMove) {
  std::vector<std::string> found;
  ASSERT_NO_FATAL_FAILURE(Cut([&] { return Move("a/sub", "b/sub"); }, "b/sub",
                              {"a/sub", "b/sub"}, found));
  EXPECT_THAT(found, ElementsAre("b/sub"));
}

}  // namespace
}  // namespace dcfs
