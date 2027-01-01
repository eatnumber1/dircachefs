// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an ext4 whose journal aborted while idle answers to the changes a sync
// step can use as its proof
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md, K3): a directory's
// fsync finds nothing to commit and returns 0
// (fs/jbd2/journal.c:__jbd2_journal_force_commit), and the abort is found by
// the next call that starts a handle (fs/ext4/ext4_jbd2.c:
// __ext4_journal_start_sb, ext4_journal_check_start), which fails with EROFS.
// Which calls start one and return its error, and which mark the inode dirty
// and ignore a refused start (fs/ext4/inode.c:ext4_dirty_inode), is read here
// for each kind of change, on a fresh abort each (the first handle latches the
// state: ext4_abort sets the emergency state, fs/ext4/super.c:
// ext4_handle_error), under the default errors= and under errors=continue,
// where only jbd2's own flag refuses a handle. Citations are Linux v6.18.
//
// vdc is the test's own ext4, under a device-mapper device (FailingDiskTest).
// The kernel's writeback is stopped for the whole guest (guest/init), and the
// mount's commit interval is 25 days, so the one commit is the one the test's
// syncfs asks for, and it fails.

#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)

#include <cstddef>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing_filesystem.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

// 0xEF53, little-endian, at s_magic: 56 bytes into the superblock, which
// starts 1024 bytes in.
constexpr off_t kExt4SuperblockOffset = 1024;
constexpr off_t kExt4MagicOffset = kExt4SuperblockOffset + 56;
constexpr std::string_view kExt4Magic("\x53\xEF", 2);
// commit=2147483: no timer commits within a test (the largest whole number of
// seconds ext4 takes). noinit_itable: no thread whose handle would find the
// abort.
constexpr std::string_view kOptions = "commit=2147483,noinit_itable";
// chosen: a file of one block, so that a truncate to 100 changes the size and
// a truncate to this does not.
constexpr off_t kBlock = 4096;
constexpr std::string_view kXattr = "trusted.k";

// What a kind of change works on: the directory made for it, and a descriptor
// the prepare opened before the abort (a first open of a file on a mount may
// itself start a handle, fs/ext4/file.c:ext4_sample_last_mounted).
struct Scene {
  std::string base;
  FileDescriptor fd;

  std::string In(std::string_view name) const {
    return absl::StrCat(base, "/", name);
  }
};

struct Kind {
  std::string_view name;
  // Makes what the change needs; committed before the abort.
  absl::Status (*absl_nonnull prepare)(Scene &);
  // The change.
  absl::Status (*absl_nonnull change)(Scene &);
  // Whether ext4_dirty_inode ends the change, which ignores a refused start.
  bool swallowed = false;
  // Whether the change is a write to a file's pages. Measured, not
  // explained: its first call fails here. Likely path, Linux v6.18:
  // ext4_write_checks's file_modified dirties the inode (fs/ext4/file.c),
  // ext4_dirty_inode's refused handle sets the emergency state and is
  // ignored (fs/ext4/ext4_jbd2.c:ext4_journal_check_start), and
  // ext4_da_write_begin then refuses. A lazytime trial still refused, so it
  // is not established: the design must not rest on it.
  bool is_write = false;
};

// What the root's fsync, the first change and the second answer, for `kind`:
// the fsync 0; the first a handle that did not start, which ext4 told the
// caller of (EROFS), or ext4_dirty_inode's ignored (0), or a write that found
// the stop its own time update made (what a stopped ext4 answers); the second
// what a stopped ext4 answers, EROFS (the emergency state) from Linux 6.15,
// EIO (the shutdown flag) before (AnswersAfterTheAbortOn in
// kernel_facts_test.cc has the same regimes).
std::string Expected(const Kind &kind, bool emergency_read_only) {
  std::string_view stopped = emergency_read_only ? "EROFS" : "EIO";
  std::string_view first = "EROFS";
  if (kind.swallowed) first = "ok";
  if (kind.is_write) first = stopped;
  return absl::StrCat("fsync of the root: ok, first: ", first,
                      ", second: ", stopped);
}

absl::Status Nothing(Scene &) { return absl::OkStatus(); }

absl::Status MakeFile(Scene &scene) {
  return WriteFile(scene.In("f"), std::string(kBlock, 'x'));
}

absl::Status MakeFileWithXattr(Scene &scene) {
  RETURN_IF_ERROR(MakeFile(scene));
  return BackingSetxattr(scene.In("f"), kXattr, BlobOf("v"), 0);
}

// A file open for writing whose modification time is long past, so that a
// write has a time to update whatever the clock's granularity (a write that
// finds the time unchanged dirties no inode).
absl::Status MakeFileAndOpenIt(Scene &scene) {
  RETURN_IF_ERROR(MakeFile(scene));
  constexpr time_t kLongAgo = 1000;
  struct timespec then[2] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                             {.tv_sec = kLongAgo, .tv_nsec = 0}};
  RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, scene.In("f"), then, 0));
  ASSIGN_OR_RETURN(scene.fd,
                   BackingOpenat(DirFd::kCwd, scene.In("f"), O_WRONLY));
  return absl::OkStatus();
}

constexpr mode_t kFileMode = 0644;
constexpr mode_t kOwnerOnly = 0600;
// chosen: a size other than kBlock.
constexpr off_t kSmaller = 100;

absl::Status Create(Scene &s) { return WriteFile(s.In("new")); }
absl::Status MakeDirectory(Scene &s) { return Mkdir(s.In("new")); }
absl::Status MakeSymlink(Scene &s) {
  return BackingSymlinkat("target", DirFd::kCwd, s.In("new"));
}
absl::Status MakeNode(Scene &s) {
  return BackingMknodat(DirFd::kCwd, s.In("new"), S_IFIFO | kFileMode, 0);
}
absl::Status Link(Scene &s) {
  return BackingLinkat(DirFd::kCwd, s.In("f"), DirFd::kCwd, s.In("new"), 0);
}
absl::Status Unlink(Scene &s) {
  return BackingUnlinkat(DirFd::kCwd, s.In("f"), 0);
}
absl::Status MakeDirectoryToRemove(Scene &s) { return Mkdir(s.In("d")); }
absl::Status Rmdir(Scene &s) {
  return BackingUnlinkat(DirFd::kCwd, s.In("d"), AT_REMOVEDIR);
}
absl::Status Rename(Scene &s) {
  return BackingRenameat2(DirFd::kCwd, s.In("f"), DirFd::kCwd, s.In("new"), 0);
}
absl::Status SetANewXattr(Scene &s) {
  return BackingSetxattr(s.In("f"), "trusted.new", BlobOf("v"), 0);
}
absl::Status SetTheSameXattr(Scene &s) {
  return BackingSetxattr(s.In("f"), kXattr, BlobOf("v"), 0);
}
absl::Status ReplaceAnXattrThatIsNotThere(Scene &s) {
  return BackingSetxattr(s.In("f"), "trusted.none", BlobOf("v"), XATTR_REPLACE);
}
absl::Status TruncateToAnotherSize(Scene &s) {
  return BackingTruncate(s.In("f"), kSmaller);
}
absl::Status TruncateToTheSameSize(Scene &s) {
  return BackingTruncate(s.In("f"), kBlock);
}
absl::Status Chmod(Scene &s) {
  return BackingFchmodat(DirFd::kCwd, s.In("f"), kOwnerOnly, 0);
}
absl::Status ChownToTheSameIds(Scene &s) {
  return BackingFchownat(DirFd::kCwd, s.In("f"), 0, 0, 0);
}
absl::Status SetTimesToNow(Scene &s) {
  struct timespec now[2] = {{.tv_sec = 0, .tv_nsec = UTIME_NOW},
                            {.tv_sec = 0, .tv_nsec = UTIME_NOW}};
  return BackingUtimensat(DirFd::kCwd, s.In("f"), now, 0);
}
absl::Status WriteInPlace(Scene &s) {
  return BackingPwrite(s.fd, "y", 1, 0).status();
}
absl::Status WriteAppending(Scene &s) {
  return BackingPwrite(s.fd, "y", 1, kBlock).status();
}

const std::vector<Kind> &Kinds() {
  static const absl::NoDestructor<std::vector<Kind>> kKinds(std::vector<Kind>{
      {.name = "create", .prepare = Nothing, .change = Create},
      {.name = "mkdir", .prepare = Nothing, .change = MakeDirectory},
      {.name = "symlink", .prepare = Nothing, .change = MakeSymlink},
      {.name = "mknod", .prepare = Nothing, .change = MakeNode},
      {.name = "link", .prepare = MakeFile, .change = Link},
      {.name = "unlink", .prepare = MakeFile, .change = Unlink},
      {.name = "rmdir", .prepare = MakeDirectoryToRemove, .change = Rmdir},
      {.name = "rename", .prepare = MakeFile, .change = Rename},
      {.name = "setxattr, a new name",
       .prepare = MakeFile,
       .change = SetANewXattr},
      {.name = "setxattr, the same value",
       .prepare = MakeFileWithXattr,
       .change = SetTheSameXattr},
      // (On a filesystem that works it changes nothing: ENODATA.)
      {.name = "setxattr, in place of none",
       .prepare = MakeFile,
       .change = ReplaceAnXattrThatIsNotThere},
      {.name = "truncate, a new size",
       .prepare = MakeFile,
       .change = TruncateToAnotherSize},
      {.name = "truncate, the same size",
       .prepare = MakeFile,
       .change = TruncateToTheSameSize},
      {.name = "buffered write, in place",
       .prepare = MakeFileAndOpenIt,
       .change = WriteInPlace,
       .is_write = true},
      {.name = "buffered write, appending",
       .prepare = MakeFileAndOpenIt,
       .change = WriteAppending,
       .is_write = true},
      // These end in mark_inode_dirty, which ext4_dirty_inode answers with no
      // error when its handle does not start.
      {.name = "chmod",
       .prepare = MakeFile,
       .change = Chmod,
       .swallowed = true},
      {.name = "chown, the same ids",
       .prepare = MakeFile,
       .change = ChownToTheSameIds,
       .swallowed = true},
      {.name = "utimensat",
       .prepare = MakeFile,
       .change = SetTimesToNow,
       .swallowed = true},
  });
  return *kKinds;
}

class Ext4AbortFactsTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    ASSERT_OK_AND_ASSIGN(FileDescriptor vdc,
                         BackingOpenat(DirFd::kCwd, "/dev/vdc", O_RDONLY));
    std::string magic(kExt4Magic.size(), '\0');
    ASSERT_OK_AND_ASSIGN(size_t n, BackingPread(vdc, magic.data(), magic.size(),
                                                kExt4MagicOffset));
    ASSERT_EQ(n, magic.size());
    ASSERT_EQ(magic, kExt4Magic);
  }

  // What `kind`'s change answers as the first call after the abort, then the
  // directory's fsync before it, then the change once more, on an ext4 mounted
  // with `options`, as "fsync of the root: ok, first: X, second: Y".
  std::string AnswersAfterTheAbort(const Kind &kind, std::string_view options,
                                   std::string_view tag) {
    std::string answers;
    EXPECT_THAT(Mount("ext4", options), IsOk());
    {
      Scene scene;
      scene.base = absl::StrCat(mount_point_, "/", tag);
      absl::StatusOr<FileDescriptor> root =
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
      EXPECT_THAT(root, IsOk());
      if (!root.ok()) return absl::StrCat("root: ", Result(root.status()));
      EXPECT_THAT(Mkdir(scene.base), IsOk());
      EXPECT_THAT(kind.prepare(scene), IsOk());
      // Whatever the mount wrote is committed: the lost change is all the next
      // commit holds.
      EXPECT_EQ(Result(BackingSyncfs(*root)), "ok");
      EXPECT_THAT(Mkdir(scene.In("lost")), IsOk());
      EXPECT_THAT(FailWrites(), IsOk());
      EXPECT_EQ(Result(BackingSyncfs(*root)), "EIO") << "the commit failed";
      EXPECT_THAT(Works(), IsOk());
      absl::StrAppend(&answers,
                      "fsync of the root: ", Result(BackingFsync(*root)));
      absl::StrAppend(&answers, ", first: ", Result(kind.change(scene)));
      absl::StrAppend(&answers, ", second: ", Result(kind.change(scene)));
    }
    EXPECT_THAT(Unmount(), IsOk());
    return answers;
  }
};

// Every kind but three fails on the first call. The proof list the design
// rests on is create, mkdir, symlink, mknod, link, unlink, rmdir, rename,
// setxattr and a truncate that changes the size: each returns its handle's
// start error (fs/ext4/ialloc.c, namei.c, xattr.c, inode.c). A same-size
// truncate (ext4_setattr calls ext4_truncate even if i_size is unchanged) and
// a buffered write are asserted as what this kernel does, NOT as proofs.
// chmod, a chown to the same ids and utimensat return 0 first and fail the
// second time (ext4_dirty_inode ignored the refused start). Likewise under
// errors=continue.
TEST_F(Ext4AbortFactsTest, OnlyThreeKindsOfChangeReturnZeroTheFirstTime) {
  ASSERT_OK_AND_ASSIGN(bool emergency_read_only, KernelIsAtLeast(6, 15));
  int index = 0;
  for (std::string_view errors : {"errors=remount-ro", "errors=continue"}) {
    std::string options = absl::StrCat(kOptions, ",", errors);
    for (const Kind &kind : Kinds()) {
      SCOPED_TRACE(absl::StrCat(errors, ", ", kind.name));
      EXPECT_EQ(AnswersAfterTheAbort(kind, options, absl::StrCat("k", index++)),
                Expected(kind, emergency_read_only));
    }
  }
}

// K4: a committed change whose block fails to reach its final place. The
// directory's fsync commits the change and writes no block of its own place
// (the buffers are written by sync_blockdev, which syncfs calls after the
// commit), so the writes that fail are the ones of the syncfs that follows.
TEST_F(Ext4AbortFactsTest, AFailedWriteToTheFinalPlaceIsSeenByTheNextChange) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  ASSERT_OK_AND_ASSIGN(bool emergency_read_only, KernelIsAtLeast(6, 15));
  std::string syncfs_after_the_stop = "ok";
  if (BackingFilesystemFor(EXT4_SUPER_MAGIC, uts.release)
          .syncfs_fails_when_stopped) {
    syncfs_after_the_stop = "EIO";
  }
  if (emergency_read_only) syncfs_after_the_stop = "EROFS";
  std::vector<std::string> steps;
  std::string lost = absl::StrCat(mount_point_, "/committed");
  std::string next = absl::StrCat(mount_point_, "/next");
  ASSERT_THAT(Mount("ext4", kOptions), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_THAT(Mkdir(lost), IsOk());
    auto step = [&](std::string_view what, const absl::Status &status) {
      steps.push_back(absl::StrCat(what, ": ", Result(status)));
    };
    step("fsync of the root", BackingFsync(root));
    ASSERT_THAT(FailWrites(), IsOk());
    step("syncfs, writing the block", BackingSyncfs(root));
    ASSERT_THAT(Works(), IsOk());
    step("fsync of the root", BackingFsync(root));
    step("syncfs", BackingSyncfs(root));
    step("syncfs again", BackingSyncfs(root));
    step("mkdir", Mkdir(next));
    step("chmod", BackingFchmodat(DirFd::kCwd, lost, kOwnerOnly, 0));
    step("syncfs after them", BackingSyncfs(root));
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount("ext4", kOptions), IsOk());
  steps.push_back(absl::StrCat("after a remount, the committed change: ",
                               Result(syscalls::stat(lost).status())));
  steps.push_back(absl::StrCat("after a remount, the mkdir that failed: ",
                               Result(syscalls::stat(next).status())));
  ASSERT_THAT(Unmount(), IsOk());
  // The fsync's commit is in the journal, and the block's failed write leaves
  // the journal alone: no handle is refused with EROFS for it, but the next
  // change that needs the same blocks fails with EIO, and the filesystem
  // stops soon after (syncfs: what a stopped ext4 answers on the kernel, as
  // AnswersAfterTheAbortOn in kernel_facts_test.cc has it). Of the syncfs after
  // the failed one, the first still reports an error and the second does not
  // (measured, not traced). The journal still holds the change, so a remount
  // finds it.
  EXPECT_THAT(
      steps,
      ElementsAre("fsync of the root: ok", "syncfs, writing the block: EIO",
                  "fsync of the root: ok", "syncfs: EIO", "syncfs again: ok",
                  "mkdir: EIO", "chmod: ok",
                  absl::StrCat("syncfs after them: ", syncfs_after_the_stop),
                  "after a remount, the committed change: ok",
                  "after a remount, the mkdir that failed: ENOENT"));
}

}  // namespace
}  // namespace dcfs
