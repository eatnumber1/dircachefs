// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a stat through dcfs shows after the changes formal/kcache.tla finds
// the kernel's attribute and dentry caches go stale across (formal/
// README.md, "The gaps, and the proposed fixes"): each must show what the
// backing has. dcfs's attribute and entry timeouts never end
// (dcfs/dir_cache_fs.cc:kKernelCacheTimeout), so anything the kernel cached
// before the change is still unexpired when the test looks: a stale field
// is served, not asked for. The daemon is //dcfs:main_static_hold
// (dcfs/testonly/hold_hooks.cc), whose backing calls fail on request for
// the error cases:
//  - a store through a writable MAP_SHARED mapping (map_store; the fix is
//    drop_at_open, dcfs's drop of the file's attributes at a writable open);
//  - a create whose backing syscall made the object and whose probe of it
//    failed (create_error and create_eexist; error_paths: an EEXIST reply,
//    and a drop of the parent's attributes);
//  - a SETATTR whose size step succeeded and whose next step failed
//    (setattr_error; error_paths: a drop of the file's attributes);
//  - a store through a mapping that outlived its open (map_store_after_close;
//    unknown_until_forget: a written file's attributes stay unknown, and
//    every reply of them carries a zero timeout, until the kernel's last
//    FORGET of it).
// The fourth gap, a GETATTR racing a change (getattr_race;
// drop_after_change), needs a GETATTR the kernel sends while dcfs serves the
// change, which a single serving thread never shows: dcfs/
// dir_cache_fs_test.cc's ExpectDrops checks each drop's place instead.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/stat.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

constexpr std::string_view kHoldDir = "/tmp/hold";
// chosen: the mode of a created test file.
constexpr mode_t kFileMode = 0644;

// chosen: a modification time well before the test runs, so that a change
// now moves it whatever the clock's granularity.
constexpr struct timespec kOldTime = {.tv_sec = 1000000, .tv_nsec = 0};

// A dcfs mount of a source of its own, `name`'s: the source's path and the
// mount's.
struct Served {
  std::string source;
  std::string mnt;
  std::unique_ptr<DaemonMount> mount = {};
};

// The source for `name`, made by `fill` (given the source's path), then
// served. The daemon inherits $DCFS_HOLD_DIR.
absl::StatusOr<Served> Serve(
    std::string_view name,
    absl::FunctionRef<absl::Status(const std::string &)> fill) {
  // Made by the first test of the run.
  if (absl::Status made = Mkdir(kHoldDir);
      !made.ok() && StatusToErrno(made) != EEXIST) {
    return made;
  }
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has no other thread
  if (::setenv("DCFS_HOLD_DIR", std::string(kHoldDir).c_str(), 1) != 0) {
    return ErrnoToStatus(errno, "setenv");
  }
  Served served{.source = absl::StrCat(TestTmp(), "/", name, "-src"),
                .mnt = absl::StrCat("/mnt/", name)};
  RETURN_IF_ERROR(Mkdir(served.source));
  RETURN_IF_ERROR(fill(served.source));
  RETURN_IF_ERROR(Mkdir(served.mnt));
  std::string cache = absl::StrCat("/tmp/", name, "-cache");
  RETURN_IF_ERROR(Mkdir(cache));
  ASSIGN_OR_RETURN(served.mount,
                   StartDcfsMount({.source = served.source,
                                   .mountpoint = served.mnt,
                                   .cache_db = absl::StrCat(cache, "/db")}));
  return served;
}

// Sets `path`'s modification time to kOldTime, on the backing.
absl::Status MakeOld(const std::string &path) {
  struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT}, kOldTime};
  return BackingUtimensat(DirFd::kCwd, path, times, 0);
}

absl::StatusOr<struct statx> Statx(const std::string &path, unsigned int mask) {
  return BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, mask);
}

// Arms (or disarms) one of hold_hooks.cc's failures.
absl::Status Arm(std::string_view leaf) {
  return WriteFile(absl::StrCat(kHoldDir, "/", leaf));
}
absl::Status Disarm(std::string_view leaf) {
  return BackingUnlinkat(DirFd::kCwd, absl::StrCat(kHoldDir, "/", leaf), 0);
}

// map_store: the attributes the kernel cached before a writable open stay
// unexpired through it, and a mapping's store marks only the access time
// (fs/fuse/passthrough.c:fuse_passthrough_mmap's fuse_file_accessed, Linux
// v7.3-rc7), so a statx that does not ask for the access time is served the
// old mtime unless the open dropped them.
TEST(KernelCacheTest, AStoreThroughAMappingShowsInTheNextStatx) {
  ASSERT_OK_AND_ASSIGN(
      Served served, Serve("map", [](const std::string &src) -> absl::Status {
        RETURN_IF_ERROR(WriteFile(absl::StrCat(src, "/f"), "data"));
        return MakeOld(absl::StrCat(src, "/f"));
      }));
  std::string file = absl::StrCat(served.mnt, "/f");
  std::string backing = absl::StrCat(served.source, "/f");
  // The kernel caches f's attributes.
  ASSERT_OK_AND_ASSIGN(struct statx before, Statx(file, STATX_MTIME));
  ASSERT_EQ(before.stx_mtime.tv_sec, kOldTime.tv_sec);
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, file, O_RDWR));
  constexpr size_t kLength = 4;
  ASSERT_OK_AND_ASSIGN(void *map,
                       syscalls::mmap(nullptr, kLength, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, fd, 0));
  static_cast<char *>(map)[0] = 'D';
  ASSERT_OK_AND_ASSIGN(struct statx stored, Statx(backing, STATX_MTIME));
  ASSERT_NE(stored.stx_mtime.tv_sec, kOldTime.tv_sec)
      << "the store moved the backing's mtime";

  ASSERT_OK_AND_ASSIGN(struct statx after, Statx(file, STATX_MTIME));

  EXPECT_EQ(after.stx_mtime.tv_sec, stored.stx_mtime.tv_sec);
  EXPECT_EQ(after.stx_mtime.tv_nsec, stored.stx_mtime.tv_nsec);
  ASSERT_THAT(syscalls::munmap(map, kLength), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());
  EXPECT_THAT(served.mount->Unmount(), IsOk())
      << served.mount->Log().value_or("");
}

// map_store_after_close: a passthrough mapping holds the backing file, not
// dcfs's (fs/backing-file.c:backing_file_mmap's vma_set_file, Linux v7.3-rc7
// and v6.12), so close(2) sends the last RELEASE while the mapping can still
// store, and the stores send nothing. A stat between the close and the store
// is what the kernel would serve afterwards, with the full timeout, unless
// dcfs's reply kept it asking.
TEST(KernelCacheTest, AStoreThroughAMappingAfterItsCloseShowsInTheNextStatx) {
  ASSERT_OK_AND_ASSIGN(
      Served served,
      Serve("closed", [](const std::string &src) -> absl::Status {
        RETURN_IF_ERROR(WriteFile(absl::StrCat(src, "/f"), "data"));
        return MakeOld(absl::StrCat(src, "/f"));
      }));
  std::string file = absl::StrCat(served.mnt, "/f");
  std::string backing = absl::StrCat(served.source, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, file, O_RDWR));
  constexpr size_t kLength = 4;
  ASSERT_OK_AND_ASSIGN(void *map,
                       syscalls::mmap(nullptr, kLength, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, fd, 0));
  ASSERT_THAT(fd.Close(), IsOk());
  // The kernel caches f's attributes, after the last RELEASE.
  ASSERT_OK_AND_ASSIGN(struct statx before,
                       Statx(file, STATX_MTIME | STATX_CTIME));
  ASSERT_EQ(before.stx_mtime.tv_sec, kOldTime.tv_sec);
  static_cast<char *>(map)[0] = 'D';
  ASSERT_OK_AND_ASSIGN(struct statx stored,
                       Statx(backing, STATX_MTIME | STATX_CTIME));
  ASSERT_NE(stored.stx_mtime.tv_sec, kOldTime.tv_sec)
      << "the store moved the backing's mtime";

  ASSERT_OK_AND_ASSIGN(struct statx after,
                       Statx(file, STATX_MTIME | STATX_CTIME));

  EXPECT_EQ(after.stx_mtime.tv_sec, stored.stx_mtime.tv_sec);
  EXPECT_EQ(after.stx_mtime.tv_nsec, stored.stx_mtime.tv_nsec);
  EXPECT_EQ(after.stx_ctime.tv_sec, stored.stx_ctime.tv_sec);
  EXPECT_EQ(after.stx_ctime.tv_nsec, stored.stx_ctime.tv_nsec);
  ASSERT_THAT(syscalls::munmap(map, kLength), IsOk());
  EXPECT_THAT(served.mount->Unmount(), IsOk())
      << served.mount->Log().value_or("");
}

// map_store_after_close's second form: the file opened again, here for
// reading (a writable open drops the kernel's attributes, drop_at_open), with
// the attributes the kernel cached after the first open's release, and a
// store through the first open's mapping: an fstat of the second open is
// served the old mtime unless dcfs's replies kept the kernel asking.
TEST(KernelCacheTest, AStoreThroughAnOutlivedMappingShowsInALaterOpensFstat) {
  ASSERT_OK_AND_ASSIGN(
      Served served,
      Serve("reopened", [](const std::string &src) -> absl::Status {
        RETURN_IF_ERROR(WriteFile(absl::StrCat(src, "/f"), "data"));
        return MakeOld(absl::StrCat(src, "/f"));
      }));
  std::string file = absl::StrCat(served.mnt, "/f");
  std::string backing = absl::StrCat(served.source, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       BackingOpenat(DirFd::kCwd, file, O_RDWR));
  constexpr size_t kLength = 4;
  ASSERT_OK_AND_ASSIGN(void *map,
                       syscalls::mmap(nullptr, kLength, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, writer, 0));
  ASSERT_THAT(writer.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx before, Statx(file, STATX_MTIME));
  ASSERT_EQ(before.stx_mtime.tv_sec, kOldTime.tv_sec);
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       BackingOpenat(DirFd::kCwd, file, O_RDONLY));
  static_cast<char *>(map)[0] = 'D';
  ASSERT_OK_AND_ASSIGN(struct statx stored, Statx(backing, STATX_MTIME));
  ASSERT_NE(stored.stx_mtime.tv_sec, kOldTime.tv_sec)
      << "the store moved the backing's mtime";

  ASSERT_OK_AND_ASSIGN(struct statx after,
                       BackingStatx(reader, "", AT_EMPTY_PATH, STATX_MTIME));

  EXPECT_EQ(after.stx_mtime.tv_sec, stored.stx_mtime.tv_sec);
  EXPECT_EQ(after.stx_mtime.tv_nsec, stored.stx_mtime.tv_nsec);
  ASSERT_THAT(reader.Close(), IsOk());
  ASSERT_THAT(syscalls::munmap(map, kLength), IsOk());
  EXPECT_THAT(served.mount->Unmount(), IsOk())
      << served.mount->Log().value_or("");
}

// create_error and create_eexist: the backing made d/new, and dcfs's probe
// of it failed (hold_hooks.cc's fail_probe_new). An error reply but EEXIST
// leaves the kernel's negative entry of the name (fs/fuse/dir.c:
// fuse_atomic_open drops it on EEXIST only, Linux v7.3-rc7), and none marks
// d's attributes, which the create changed.
TEST(KernelCacheTest, ACreateWhoseProbeFailedShowsTheNameAndItsParent) {
  ASSERT_OK_AND_ASSIGN(
      Served served,
      Serve("create", [](const std::string &src) -> absl::Status {
        RETURN_IF_ERROR(Mkdir(absl::StrCat(src, "/d")));
        return MakeOld(absl::StrCat(src, "/d"));
      }));
  std::string dir = absl::StrCat(served.mnt, "/d");
  std::string name = absl::StrCat(dir, "/new");
  // The kernel caches d's attributes and a negative entry of d/new.
  ASSERT_OK_AND_ASSIGN(struct statx before, Statx(dir, STATX_MTIME));
  ASSERT_EQ(before.stx_mtime.tv_sec, kOldTime.tv_sec);
  ASSERT_EQ(StatusToErrno(Statx(name, STATX_INO).status()), ENOENT);
  ASSERT_THAT(Arm("fail_probe_new"), IsOk());

  absl::StatusOr<FileDescriptor> created =
      BackingOpenat(DirFd::kCwd, name, O_CREAT | O_WRONLY, kFileMode);

  ASSERT_THAT(Disarm("fail_probe_new"), IsOk());
  EXPECT_EQ(StatusToErrno(created.status()), EEXIST) << created.status();
  ASSERT_OK_AND_ASSIGN(struct statx made,
                       Statx(absl::StrCat(served.source, "/d"), STATX_MTIME));
  ASSERT_THAT(Statx(absl::StrCat(served.source, "/d/new"), STATX_INO), IsOk())
      << "the backing made the object";
  EXPECT_THAT(Statx(name, STATX_INO), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx after, Statx(dir, STATX_MTIME));
  EXPECT_EQ(after.stx_mtime.tv_sec, made.stx_mtime.tv_sec);
  EXPECT_EQ(after.stx_mtime.tv_nsec, made.stx_mtime.tv_nsec);
  EXPECT_THAT(served.mount->Unmount(), IsOk())
      << served.mount->Log().value_or("");
}

// A symlink on the backing filesystem of a name that the kernel holds as
// absent: a create of the name follows it as the program does.
TEST(KernelCacheTest, ACreateOfANameThatIsASymlinkFollowsIt) {
  ASSERT_OK_AND_ASSIGN(Served served,
                       Serve("symlink", [](const std::string &src) {
                         return WriteFile(absl::StrCat(src, "/old"), "data");
                       }));
  for (std::string target : {"old", "new"}) {
    SCOPED_TRACE(target);
    std::string name = absl::StrCat("/to_", target);
    std::string through_dcfs = absl::StrCat(served.mnt, name);
    ASSERT_THAT(Statx(through_dcfs, STATX_INO),
                StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(BackingSymlinkat(target, DirFd::kCwd,
                                 absl::StrCat(served.source, name)),
                IsOk());

    absl::StatusOr<FileDescriptor> created = BackingOpenat(
        DirFd::kCwd, through_dcfs, O_CREAT | O_TRUNC | O_WRONLY, kFileMode);

    EXPECT_THAT(created, IsOk());
    for (const std::string &tree : {served.mnt, served.source}) {
      ASSERT_OK_AND_ASSIGN(
          struct statx made,
          Statx(absl::StrCat(tree, "/", target), STATX_TYPE | STATX_SIZE));
      EXPECT_TRUE(S_ISREG(made.stx_mode));
      EXPECT_EQ(made.stx_size, 0u);
    }
  }
  EXPECT_THAT(served.mount->Unmount(), IsOk());
}

// The same of a regular file: the program gets it, emptied if it asked so.
TEST(KernelCacheTest, ACreateOfANameThatIsAFileOpensIt) {
  ASSERT_OK_AND_ASSIGN(Served served, Serve("file", [](const std::string &) {
                         return absl::OkStatus();
                       }));
  struct Case {
    std::string name;
    int flags = 0;
    uint64_t size = 0;
  };
  for (const Case &c : {Case{.name = "/kept", .size = 4},
                        Case{.name = "/emptied", .flags = O_TRUNC}}) {
    SCOPED_TRACE(c.name);
    std::string through_dcfs = absl::StrCat(served.mnt, c.name);
    std::string behind = absl::StrCat(served.source, c.name);
    ASSERT_THAT(Statx(through_dcfs, STATX_INO),
                StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(WriteFile(behind, "data"), IsOk());

    EXPECT_THAT(BackingOpenat(DirFd::kCwd, through_dcfs,
                              O_CREAT | O_WRONLY | c.flags, kFileMode),
                IsOk());

    for (const std::string &path : {through_dcfs, behind}) {
      ASSERT_OK_AND_ASSIGN(struct statx opened, Statx(path, STATX_SIZE));
      EXPECT_EQ(opened.stx_size, c.size);
    }
  }
  EXPECT_THAT(served.mount->Unmount(), IsOk());
}

// The same of a FIFO: the program opens it, and dcfs, which serves the others
// too, does not wait for its other end.
TEST(KernelCacheTest, ACreateOfANameThatIsAFifoOpensIt) {
  ASSERT_OK_AND_ASSIGN(Served served, Serve("fifo", [](const std::string &) {
                         return absl::OkStatus();
                       }));
  std::string fifo = absl::StrCat(served.mnt, "/fifo");
  ASSERT_THAT(Statx(fifo, STATX_INO), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, absl::StrCat(served.source, "/fifo"),
                             S_IFIFO | kFileMode, 0),
              IsOk());

  // Does not wait itself (fs/pipe.c:fifo_open, Linux v7.3-rc7).
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor reader,
      BackingOpenat(DirFd::kCwd, fifo, O_CREAT | O_RDONLY | O_NONBLOCK,
                    kFileMode));

  ASSERT_OK_AND_ASSIGN(struct statx opened,
                       BackingStatx(reader, "", AT_EMPTY_PATH, STATX_TYPE));
  EXPECT_TRUE(S_ISFIFO(opened.stx_mode));
  ASSERT_THAT(reader.Close(), IsOk());
  EXPECT_THAT(served.mount->Unmount(), IsOk());
}

// setattr_error: a truncate by a caller without CAP_FSETID of a setuid file
// is one SETATTR of the size and the removal of setuid (fs/fuse/dir.c:
// fuse_do_setattr's FATTR_KILL_SUIDGID, Linux v7.3-rc7), which dcfs makes
// as two backing calls: the truncate, then the chmod, which fails here
// (hold_hooks.cc's fail_chmod). The kernel changes nothing it cached on an
// error reply but EINTR.
TEST(KernelCacheTest, ASetattrThatFailedAfterItsSizeShowsTheSize) {
  ASSERT_OK_AND_ASSIGN(
      Served served,
      Serve("setattr", [](const std::string &src) -> absl::Status {
        RETURN_IF_ERROR(WriteFile(absl::StrCat(src, "/f"), "data"));
        return BackingFchmodat(DirFd::kCwd, absl::StrCat(src, "/f"), 04755, 0);
      }));
  std::string file = absl::StrCat(served.mnt, "/f");
  // The kernel caches f's attributes.
  ASSERT_OK_AND_ASSIGN(struct statx before, Statx(file, STATX_SIZE));
  ASSERT_EQ(before.stx_size, 4u);
  ASSERT_THAT(Arm("fail_chmod"), IsOk());
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets caps, syscalls::capget());
  syscalls::CapabilitySets without = caps;
  without.effective.Remove(CAP_FSETID);
  ASSERT_THAT(syscalls::capset(without), IsOk());

  absl::Status truncated = BackingTruncate(file, 1);

  ASSERT_THAT(syscalls::capset(caps), IsOk());
  ASSERT_THAT(Disarm("fail_chmod"), IsOk());
  EXPECT_EQ(StatusToErrno(truncated), EIO) << truncated;
  ASSERT_OK_AND_ASSIGN(
      struct statx made,
      Statx(absl::StrCat(served.source, "/f"), STATX_SIZE | STATX_MODE));
  ASSERT_EQ(made.stx_size, 1u) << "the size step succeeded";
  ASSERT_EQ(made.stx_mode & 07777, 04755) << "the chmod failed";
  ASSERT_OK_AND_ASSIGN(struct statx after, Statx(file, STATX_SIZE));
  EXPECT_EQ(after.stx_size, made.stx_size);
  EXPECT_THAT(served.mount->Unmount(), IsOk())
      << served.mount->Log().value_or("");
}

}  // namespace
}  // namespace dcfs
