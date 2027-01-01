// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The open and write flags that change how the backing file does a read or a
// write (O_DIRECT, O_NOATIME, O_SYNC, O_DSYNC, RWF_SYNC, RWF_DSYNC), through
// dcfs and natively, on both of dcfs's I/O paths. The passthrough path is dcfs
// over a directory of the test disk: the kernel opens its own backing file
// with the caller's flags (fs/fuse/passthrough.c:fuse_passthrough_open). The
// declined path is dcfs over an overlayfs over an overlayfs, which the kernel
// refuses passthrough to (test/qemu/guest/backing_probes.h:Overlay says why),
// so dcfs serves READ and WRITE itself. Each scenario runs on a directory of
// the backing and on one served by dcfs, and the two answers must be the same;
// each test also states the backing's own answer, so that agreement cannot be
// two failures alike. The audit of every flag is
// docs/plan/notes/per-open-flags.md.
//
// What is read back is the backing file on the test disk (for the declined
// path, the overlay's upper layer): its page cache residency (mincore(2)), its
// dirty pages (cachestat(2)) and its access time. Kernel citations are Linux
// v7.3-rc7; the guest runs our 6.18, and these tests are the check that
// it agrees.

// <sys/uio.h> only includes this header, which defines struct iovec, with no
// `IWYU pragma: export` (glibc's sys/uio.h), so misc-include-cleaner
// (//tools:style_checks_test) rejects a use of the struct without it.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/uio.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/testonly/program_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_files.h"
#include "test/qemu/guest/timestamps.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;

// What the page cache holds of `path` (cachestat(2)).
absl::StatusOr<struct cachestat> PageCacheOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  struct cachestat_range range = {.off = 0, .len = 0};  // the whole file
  struct cachestat cstat = {};
  RETURN_IF_ERROR(Cachestat(fd, range, cstat, 0));
  return cstat;
}

// Whether `path` has a dirty page in its page cache.
absl::StatusOr<bool> HasDirtyPages(std::string_view path) {
  ASSIGN_OR_RETURN(struct cachestat cstat, PageCacheOf(path));
  return cstat.nr_dirty > 0;
}

// How many pages of `path` are in its page cache, those still being read too.
absl::StatusOr<uint64_t> CachedPages(std::string_view path) {
  ASSIGN_OR_RETURN(struct cachestat cstat, PageCacheOf(path));
  return cstat.nr_cache;
}

// Where a scenario runs: `dir` is a directory of the backing dcfs serves (or
// of the mount), `real` the same directory on the test disk's filesystem, and
// `backing` the same directory of the backing, not through dcfs.
struct Where {
  std::string dir;
  std::string real;
  std::string backing;
};

// The steps of the O_DIRECT scenario, on the open `fd` of the file `name`:
// aligned and unaligned reads and writes, and how much of the backing file the
// backing's page cache holds after the aligned ones. `remove_race` (btrfs's
// checksummed file, the case below) syncs the backing filesystem between the
// aligned write and the read. The race is in the backing, so removing it is
// setup and is not a step the comparison sees.
absl::StatusOr<std::vector<std::string>> DirectIoSteps(const Where &where,
                                                       std::string_view name,
                                                       const FileDescriptor &fd,
                                                       bool remove_race) {
  // chosen: a length that is not a whole number of blocks.
  constexpr size_t kUnalignedBytes = 100;
  AlignedBuffer out = MakeAlignedBuffer(2 * kPage);
  AlignedBuffer in = MakeAlignedBuffer(2 * kPage);
  std::ranges::fill(SpanOf(in.get(), 2 * kPage), 0);
  std::vector<std::string> steps;
  steps.push_back(
      absl::StrCat("pwrite 8192 at 0: ",
                   Outcome(BackingPwrite(fd, out.get(), 2 * kPage, 0))));
  steps.push_back(
      absl::StrCat("backing pages cached after the write: ",
                   Outcome(ResidentPages(Path(where.real, name), 2 * kPage))));
  if (remove_race) {
    // A descriptor on the backing filesystem itself, the same in both legs:
    // syncfs waits for the file system's ordered extents to complete
    // (fs/btrfs/super.c:btrfs_sync_fs calls btrfs_wait_ordered_roots when
    // wait is set, Linux v6.18), so no ordered extent of the write is still
    // live when the read runs.
    ASSIGN_OR_RETURN(FileDescriptor fs,
                     BackingOpenat(DirFd::kCwd, TestTmp(), O_RDONLY));
    RETURN_IF_ERROR(BackingSyncfs(fs));
  }
  steps.push_back(absl::StrCat(
      "pread 8192 at 0: ", Outcome(BackingPread(fd, in.get(), 2 * kPage, 0))));
  steps.push_back(
      absl::StrCat("read back equals written: ",
                   YesNo(std::ranges::equal(SpanOf(in.get(), 2 * kPage),
                                            SpanOf(out.get(), 2 * kPage)))));
  steps.push_back(
      absl::StrCat("backing pages cached after the read: ",
                   Outcome(ResidentPages(Path(where.real, name), 2 * kPage))));
  steps.push_back(absl::StrCat(
      "pwrite 4096 at 1: ", Outcome(BackingPwrite(fd, out.get(), kPage, 1))));
  steps.push_back(
      absl::StrCat("pwrite 100 at 0: ",
                   Outcome(BackingPwrite(fd, out.get(), kUnalignedBytes, 0))));
  steps.push_back(
      absl::StrCat("pread 100 at 0: ",
                   Outcome(BackingPread(fd, in.get(), kUnalignedBytes, 0))));
  steps.push_back(absl::StrCat("pread 4096 at 1: ",
                               Outcome(BackingPread(fd, in.get(), kPage, 1))));
  steps.push_back(
      absl::StrCat("pread 4096 at the end: ",
                   Outcome(BackingPread(fd, in.get(), kPage, 2 * kPage))));
  return steps;
}

// The O_DIRECT scenario on the file the open creates. On btrfs this is a
// checksummed file (the default), whose aligned write is done buffered (the
// btrfs case of ExpectDirectIoLikeTheBacking), so `remove_race` is set there
// and only there.
absl::StatusOr<std::vector<std::string>> DirectIo(const Where &where,
                                                  bool remove_race) {
  constexpr std::string_view kName = "direct";
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(Path(where.dir, kName),
                                  O_CREAT | O_EXCL | O_RDWR | O_DIRECT, 0600));
  return DirectIoSteps(where, kName, fd, remove_race);
}

// The same scenario on a NOCOW file, btrfs only: created empty (through `dir`,
// as a client would), given FS_NOCOW_FL while it is still empty on the real
// path (fs/btrfs/ioctl.c:btrfs_ioctl_setflags sets BTRFS_INODE_NODATASUM with
// it then, Linux v6.18), and only then opened O_DIRECT. A file with
// BTRFS_INODE_NODATASUM does the aligned write as true direct I/O
// (fs/btrfs/direct-io.c:btrfs_direct_write), whose ordered extent carries
// BTRFS_ORDERED_DIRECT (fs/btrfs/direct-io.c:btrfs_create_dio_extent), so the
// read waits for it (fs/btrfs/direct-io.c:lock_extent_direct) instead of
// racing its completion.
absl::StatusOr<std::vector<std::string>> NocowDirectIo(const Where &where) {
  constexpr std::string_view kName = "direct";
  RETURN_IF_ERROR(WriteFile(Path(where.dir, kName)));
  {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, Path(where.real, kName), O_RDONLY));
    int flags = FS_NOCOW_FL;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status());
  }
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(Path(where.dir, kName), O_RDWR | O_DIRECT));
  return DirectIoSteps(where, kName, fd, /*remove_race=*/false);
}

// O_DIRECT turned on and off with F_SETFL on a file opened without it: the
// unaligned read is refused only while the flag is on.
absl::StatusOr<std::vector<std::string>> DirectBySetfl(const Where &where) {
  constexpr std::string_view kName = "setfl";
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(Path(where.dir, kName), O_CREAT | O_EXCL | O_RDWR, 0600));
  AlignedBuffer buf = MakeAlignedBuffer(2 * kPage);
  std::vector<std::string> steps;
  steps.push_back(
      absl::StrCat("pwrite 8192 at 0: ",
                   Outcome(BackingPwrite(fd, buf.get(), 2 * kPage, 0))));
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl<F_GETFL>(fd));
  steps.push_back(
      absl::StrCat("F_SETFL O_DIRECT: ",
                   Outcome(syscalls::fcntl<F_SETFL>(fd, flags | O_DIRECT))));
  steps.push_back(absl::StrCat("pread 4096 at 1: ",
                               Outcome(BackingPread(fd, buf.get(), kPage, 1))));
  steps.push_back(absl::StrCat("pread 4096 at 0: ",
                               Outcome(BackingPread(fd, buf.get(), kPage, 0))));
  steps.push_back(
      absl::StrCat("F_SETFL without O_DIRECT: ",
                   Outcome(syscalls::fcntl<F_SETFL>(fd, flags & ~O_DIRECT))));
  steps.push_back(absl::StrCat("pread 4096 at 1: ",
                               Outcome(BackingPread(fd, buf.get(), kPage, 1))));
  return steps;
}

// An O_DIRECT, O_APPEND file whose O_APPEND F_SETFL then turns off: the
// first two writes append whatever their offset, the third lands where it is
// placed. Each write is followed by the file's size.
absl::StatusOr<std::vector<std::string>> DirectAppendBySetfl(
    const Where &where) {
  constexpr std::string_view kName = "append";
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(Path(where.dir, kName),
                     O_CREAT | O_EXCL | O_RDWR | O_APPEND | O_DIRECT, 0600));
  AlignedBuffer buf = MakeAlignedBuffer(kPage);
  std::vector<std::string> steps;
  auto write_at_0 = [&]() -> absl::StatusOr<std::string> {
    std::string written = Outcome(BackingPwrite(fd, buf.get(), kPage, 0));
    ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
    return absl::StrCat("pwrite 4096 at 0: ", written, ", size ", st.st_size);
  };
  for (int i = 0; i < 2; ++i) {
    ASSIGN_OR_RETURN(std::string step, write_at_0());
    steps.push_back(std::move(step));
  }
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl<F_GETFL>(fd));
  steps.push_back(
      absl::StrCat("F_SETFL without O_APPEND: ",
                   Outcome(syscalls::fcntl<F_SETFL>(fd, flags & ~O_APPEND))));
  ASSIGN_OR_RETURN(std::string last, write_at_0());
  steps.push_back(std::move(last));
  return steps;
}

// Reads of a file whose access time is older than its modification time, so
// that relatime would update it (fs/inode.c:relatime_need_update): one through
// an O_NOATIME open, then one through a plain open, each followed by whether
// the backing file's access time moved. Each open is a new one, so dcfs is
// asked for the data (it replies to an OPEN with keep_cache 0: see
// DirCacheFS::OpenInode).
absl::StatusOr<std::vector<std::string>> Noatime(const Where &where) {
  constexpr std::string_view kName = "noatime";
  RETURN_IF_ERROR(WriteFile(Path(where.dir, kName), "data"));
  // chosen: one second after the epoch, older than any modification time.
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_NOW}};
  // Set through `dir`, as a client would: an overlay copies its upper file's
  // times into its own inode only at its own events
  // (fs/overlayfs/util.c:ovl_copyattr), and judges relatime by its own inode
  // before it touches the upper file (fs/overlayfs/inode.c:ovl_update_time,
  // Linux v7.3-rc7), so times set on `real` behind it would leave a native
  // read on the declined path's overlay moving nothing.
  RETURN_IF_ERROR(
      BackingUtimensat(DirFd::kCwd, Path(where.dir, kName), times, 0));
  auto atime = [&]() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, Path(where.real, kName)));
    return st.st_atim.tv_sec;
  };
  std::vector<std::string> steps;
  char byte = 0;
  for (int flags : {O_RDONLY | O_NOATIME, O_RDONLY}) {
    ASSIGN_OR_RETURN(int64_t before, atime());
    {
      ASSIGN_OR_RETURN(FileDescriptor fd,
                       syscalls::open(Path(where.dir, kName), flags));
      steps.push_back(
          absl::StrCat((flags & O_NOATIME) != 0 ? "O_NOATIME" : "plain",
                       " read: ", Outcome(BackingPread(fd, &byte, 1, 0))));
    }
    ASSIGN_OR_RETURN(int64_t after, atime());
    steps.push_back(
        absl::StrCat("access time moved: ", YesNo(after != before)));
  }
  return steps;
}

// A posix_fadvise(POSIX_FADV_WILLNEED) of the first pages of a file that is not
// cached: how much of the backing file is cached once the backing has the hint,
// whether its access time moved, and what a read then gives. The kernel turns
// the hint into READs that nobody waits for (mm/fadvise.c:generic_fadvise,
// fs/fuse/file.c:fuse_readahead, Linux v7.3). dcfs serves its requests in the
// order they were sent, and a getxattr is always sent, so when that one is
// answered dcfs is done with the READs. The pages of a readahead are in the
// page cache before the call that starts it returns, so nothing here waits for
// the disk.
absl::StatusOr<std::vector<std::string>> WillNeed(const Where &where) {
  // chosen: several times the largest hint of one readahead window (32 pages,
  // mm/backing-dev.c:bdi_alloc), so that reading ahead of the hint would show.
  constexpr size_t kFilePages = 128;
  // chosen: less than the window, so that a reader's readahead is not the same.
  constexpr size_t kHintPages = 16;
  constexpr std::string_view kLetters = "abcdefghijklmnopqrstuvwxyz";
  constexpr std::string_view kName = "willneed";
  std::string path = Path(where.dir, kName);
  std::string real = Path(where.real, kName);
  std::string contents;
  for (size_t page = 0; page < kFilePages; ++page) {
    contents.append(kPage, kLetters[page % kLetters.size()]);
  }
  RETURN_IF_ERROR(WriteFile(path, contents));
  // chosen: one second after the epoch, so that relatime moves it at a read.
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_NOW}};
  RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, path, times, 0));
  std::vector<std::string> steps;
  {
    ASSIGN_OR_RETURN(FileDescriptor backing, syscalls::open(real, O_RDONLY));
    RETURN_IF_ERROR(BackingFsync(backing));
    RETURN_IF_ERROR(BackingPosixFadvise(backing, 0, 0, POSIX_FADV_DONTNEED));
  }
  steps.push_back(absl::StrCat("cached before: ", Outcome(CachedPages(real))));
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  steps.push_back(absl::StrCat(
      "hint: ", Outcome(BackingPosixFadvise(fd, 0, kHintPages * kPage,
                                            POSIX_FADV_WILLNEED))));
  char value = 0;
  steps.push_back(absl::StrCat(
      "getxattr: ",
      Outcome(BackingGetxattr(path, "user.none", &value, sizeof(value)))));
  steps.push_back(absl::StrCat("cached after: ", Outcome(CachedPages(real))));
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, real));
  steps.push_back(absl::StrCat("access time moved: ",
                               YesNo(st.st_atim.tv_sec != times[0].tv_sec)));
  std::string got(contents.size(), '\0');
  steps.push_back(absl::StrCat(
      "read: ", Outcome(BackingPread(fd, got.data(), got.size(), 0)),
      ", what was written: ", YesNo(got == contents)));
  return steps;
}

// A file opened again while it is open: for reading, then for writing, and once
// more after the first is closed. The kernel fails an open with EIO that the
// daemon answers with another backing file than the inode's others have, or
// with one where they have none (fs/fuse/iomode.c:fuse_file_io_open).
absl::StatusOr<std::vector<std::string>> OpenedAgain(const Where &where) {
  std::string path = Path(where.dir, "again");
  RETURN_IF_ERROR(WriteFile(path, "data"));
  std::vector<std::string> steps;
  char byte = 0;
  absl::StatusOr<FileDescriptor> reader = syscalls::open(path, O_RDONLY);
  RETURN_IF_ERROR(reader.status());
  steps.push_back(
      absl::StrCat("read: ", Outcome(BackingPread(*reader, &byte, 1, 0))));
  ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_WRONLY));
  steps.push_back(
      absl::StrCat("write: ", Outcome(BackingPwrite(writer, "D", 1, 0))));
  *reader = FileDescriptor();
  ASSIGN_OR_RETURN(FileDescriptor both, syscalls::open(path, O_RDWR));
  steps.push_back(
      absl::StrCat("read: ", Outcome(BackingPread(both, &byte, 1, 0)),
                   ", what was written: ", YesNo(byte == 'D')));
  return steps;
}

// The file of a program that runs from `real`, not through dcfs: read, refused
// to a writer (ETXTBSY), and written once the program has ended, with the
// reader's open still there.
absl::StatusOr<std::vector<std::string>> RunningProgram(const Where &where) {
  constexpr std::string_view kName = "program";
  std::string file = Path(where.real, kName);
  ASSIGN_OR_RETURN(pid_t program, RunCopiedProgram(file));
  absl::Cleanup end = [&] { EXPECT_THAT(EndProgram(program), IsOk()); };
  std::string path = Path(where.dir, kName);
  std::vector<std::string> steps;
  ASSIGN_OR_RETURN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
  char byte = 0;
  // The second byte of an ELF file, elf(5).
  steps.push_back(absl::StrCat("read: ",
                               Outcome(BackingPread(reader, &byte, 1,
                                                    /*offset=*/1)),
                               ", ", std::string_view(&byte, 1)));
  steps.push_back(absl::StrCat("open for writing: ",
                               Outcome(syscalls::open(path, O_RDWR).status())));
  std::move(end).Invoke();
  RETURN_IF_ERROR(WaitUntilWritable(file));
  ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  steps.push_back(absl::StrCat(
      "write: ", Outcome(BackingPwrite(writer, "x", 1, /*offset=*/1))));
  steps.push_back(absl::StrCat("read: ",
                               Outcome(BackingPread(reader, &byte, 1,
                                                    /*offset=*/1)),
                               ", ", std::string_view(&byte, 1)));
  return steps;
}

enum class IoPath { kPassthrough, kDeclined };

// Runs the copy of busybox at `path` as true(1), and says how it ended, or why
// it did not start (posix_spawn(3): an error of the exec is the call's). Once
// it has ended its file is open to writers again. `path` is not in dcfs's
// mount.
absl::StatusOr<std::string> Run(const std::string &path) {
  std::vector<std::string> argv = {"true"};
  absl::StatusOr<pid_t> pid = syscalls::posix_spawn(path, {}, argv, {});
  if (!pid.ok()) return Outcome(pid.status());
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(*pid, &wait_status, 0).status());
  RETURN_IF_ERROR(WaitUntilWritable(path));
  return DescribeWaitStatus(wait_status);
}

constexpr mode_t kExecutable = 0755;

// Closes `writer`. Without passthrough dcfs's own descriptor is all that says
// that a program writes the file, and it goes at the RELEASE, which close(2)
// does not wait for: a statfs, which dcfs is always asked and answers after it,
// waits. With passthrough nothing is waited for.
absl::Status CloseWriter(const Where &where, IoPath path,
                         FileDescriptor &writer) {
  RETURN_IF_ERROR(writer.Close());
  if (path == IoPath::kPassthrough) return absl::OkStatus();
  return syscalls::statfs(where.dir).status();
}

// A program run from the backing, not through dcfs, while its file is open
// through `where.dir`: only an open for writing keeps it from starting
// (fs/open.c:do_dentry_open's get_write_access, fs/exec.c's
// exe_file_deny_write_access, Linux v7.3-rc7), and one of two copies of the
// writer's descriptor is enough.
absl::StatusOr<std::vector<std::string>> RunWhileOpen(const Where &where,
                                                      IoPath io_path) {
  constexpr std::string_view kName = "run";
  std::string program = Path(where.backing, kName);
  ASSIGN_OR_RETURN(std::string busybox, ReadFileToString("/bin/busybox"));
  RETURN_IF_ERROR(WriteFile(program, busybox));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, program, kExecutable, 0));
  std::string path = Path(where.dir, kName);
  std::vector<std::string> steps;
  auto run = [&](std::string_view when) -> absl::Status {
    ASSIGN_OR_RETURN(std::string ended, Run(program));
    steps.push_back(absl::StrCat(when, ": ", ended));
    return absl::OkStatus();
  };
  ASSIGN_OR_RETURN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
  RETURN_IF_ERROR(run("a reader"));
  ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  RETURN_IF_ERROR(run("and a writer"));
  {
    ASSIGN_OR_RETURN(FileDescriptor copy, syscalls::dup(writer));
    RETURN_IF_ERROR(copy.Close());
  }
  RETURN_IF_ERROR(run("a copy of the writer closed"));
  // What the kernel writes, and what dcfs writes for the program, after it.
  steps.push_back(
      absl::StrCat("write: ", Outcome(BackingPwrite(writer, "\177", 1, 0))));
  steps.push_back(absl::StrCat(
      "fallocate: ",
      Outcome(BackingFallocate(writer, FALLOC_FL_KEEP_SIZE,
                               static_cast<off_t>(busybox.size()), kPage))));
  RETURN_IF_ERROR(run("after them"));
  RETURN_IF_ERROR(CloseWriter(where, io_path, writer));
  RETURN_IF_ERROR(run("the writer closed"));
  // A file whose first open is the writer's.
  RETURN_IF_ERROR(CloseWriter(where, io_path, reader));
  ASSIGN_OR_RETURN(writer, syscalls::open(path, O_WRONLY));
  RETURN_IF_ERROR(run("a writer first"));
  ASSIGN_OR_RETURN(reader, syscalls::open(path, O_RDONLY));
  RETURN_IF_ERROR(CloseWriter(where, io_path, writer));
  RETURN_IF_ERROR(run("its reader left"));
  return steps;
}

// A program written through `where.dir`, to a file made by O_CREAT and to one
// made by O_TMPFILE and then named, that is run from the backing once its
// writer has closed it, while a reader still has it open.
absl::StatusOr<std::vector<std::string>> RunOnceWritten(const Where &where,
                                                        IoPath io_path) {
  ASSIGN_OR_RETURN(std::string busybox, ReadFileToString("/bin/busybox"));
  std::vector<std::string> steps;
  for (bool unnamed : {false, true}) {
    std::string_view name = unnamed ? "tmpfile" : "created";
    std::string path = Path(where.dir, name);
    ASSIGN_OR_RETURN(
        FileDescriptor writer,
        unnamed ? syscalls::open(where.dir, O_TMPFILE | O_RDWR, kExecutable)
                : syscalls::open(path, O_CREAT | O_EXCL | O_RDWR, kExecutable));
    ASSIGN_OR_RETURN(size_t wrote,
                     BackingPwrite(writer, busybox.data(), busybox.size(), 0));
    steps.push_back(
        absl::StrCat(name, " whole: ", YesNo(wrote == busybox.size())));
    if (unnamed) {
      RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, ProcFdPath(writer),
                                    DirFd::kCwd, path, AT_SYMLINK_FOLLOW));
    }
    ASSIGN_OR_RETURN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
    std::string program = Path(where.backing, name);
    ASSIGN_OR_RETURN(std::string while_written, Run(program));
    RETURN_IF_ERROR(CloseWriter(where, io_path, writer));
    ASSIGN_OR_RETURN(std::string after, Run(program));
    steps.push_back(absl::StrCat("while written: ", while_written));
    steps.push_back(absl::StrCat("after: ", after));
  }
  return steps;
}

// What dcfs does for a program (fallocate, copy_file_range) on a file that
// became append-only, then immutable, after the program had opened it for
// writing. The open keeps its rights, so an append-only file still takes a
// preallocation and a copy (fs/open.c:vfs_fallocate, fs/read_write.c:
// generic_copy_file_checks, Linux v7.3-rc7), where a new open for writing
// without O_APPEND is refused (fs/namei.c:may_open); an immutable one takes
// nothing.
absl::StatusOr<std::vector<std::string>> FlagsSetSinceTheOpen(
    const Where &where) {
  std::string path = Path(where.dir, "flags");
  std::string source = Path(where.dir, "source");
  RETURN_IF_ERROR(WriteFile(path, std::string(2 * kPage, 'a')));
  RETURN_IF_ERROR(WriteFile(source, std::string(kPage, 'b')));
  ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  ASSIGN_OR_RETURN(FileDescriptor from, syscalls::open(source, O_RDONLY));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(writer, &flags).status());
  absl::Cleanup clear = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(writer, &flags), IsOk());
  };
  struct Case {
    std::string_view name;
    int flag;
  };
  constexpr Case kCases[] = {{.name = "append-only", .flag = FS_APPEND_FL},
                             {.name = "immutable", .flag = FS_IMMUTABLE_FL}};
  struct Mode {
    std::string_view name;
    int mode;
  };
  constexpr Mode kModes[] = {
      {.name = "allocate", .mode = 0},
      {.name = "allocate, size kept", .mode = FALLOC_FL_KEEP_SIZE},
      {.name = "punch", .mode = FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE},
      {.name = "zero", .mode = FALLOC_FL_ZERO_RANGE},
  };
  std::vector<std::string> steps;
  for (const Case &c : kCases) {
    int with = flags | c.flag;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(writer, &with).status());
    steps.push_back(absl::StrCat(
        c.name,
        ", a new open: ", Outcome(syscalls::open(path, O_WRONLY).status())));
    for (const Mode &m : kModes) {
      steps.push_back(absl::StrCat(
          m.name, ": ", Outcome(BackingFallocate(writer, m.mode, 0, kPage))));
    }
    steps.push_back(absl::StrCat(
        "copy: ", Outcome(BackingCopyFileRange(from, 0, writer, 0, kPage, 0))));
    char byte = 0;
    ASSIGN_OR_RETURN(size_t got, BackingPread(writer, &byte, 1, 0));
    steps.push_back(absl::StrCat("holds: ", std::string_view(&byte, got)));
  }
  return steps;
}

// What `write` answers without `lacking`.
absl::StatusOr<std::string> Without(std::span<const int> lacking,
                                    absl::FunctionRef<std::string()> write) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  syscalls::CapabilitySets without = sets;
  for (int capability : lacking) without.effective.Remove(capability);
  RETURN_IF_ERROR(syscalls::capset(without));
  std::string answer = write();
  RETURN_IF_ERROR(syscalls::capset(sets));
  return answer;
}

// What `write` answers without CAP_FSETID, as which any write takes a file's
// setuid bit away.
absl::StatusOr<std::string> WithoutCapFsetid(
    absl::FunctionRef<std::string()> write) {
  return Without(std::array{CAP_FSETID}, write);
}

// A new file, setuid or with a file capability if asked.
absl::StatusOr<std::string> PrivilegedFile(const Where &where, bool setuid,
                                           bool capability,
                                           size_t size = 2 * kPage) {
  std::string path = Path(
      where.dir,
      absl::StrCat("privileged_", setuid ? "s" : "", capability ? "c" : ""));
  RETURN_IF_ERROR(WriteFile(path, std::string(size, 'a')));
  if (setuid) {
    constexpr mode_t kSetuid = 04666;
    RETURN_IF_ERROR(syscalls::chmod(path, kSetuid));
  }
  if (capability) RETURN_IF_ERROR(SetFileCapability(path));
  return path;
}

// An ftruncate of a file that became immutable after it was opened for writing,
// and a write to one that has to lose its setuid bit, or its capability, with
// it.
absl::StatusOr<std::vector<std::string>> ImmutableSinceTheOpen(
    const Where &where) {
  struct Case {
    std::string_view name;
    bool setuid;
    bool capability;
  };
  constexpr Case kCases[] = {
      {.name = "ftruncate", .setuid = false, .capability = false},
      {.name = "write to a setuid file", .setuid = true, .capability = false},
      {.name = "write to a capable file", .setuid = false, .capability = true},
  };
  std::vector<std::string> steps;
  for (const Case &c : kCases) {
    ASSIGN_OR_RETURN(std::string path,
                     PrivilegedFile(where, c.setuid, c.capability));
    ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_RDWR));
    int flags = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(writer, &flags).status());
    int with = flags | FS_IMMUTABLE_FL;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(writer, &with).status());
    absl::Cleanup clear = [&] {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(writer, &flags), IsOk());
    };
    ASSIGN_OR_RETURN(std::string answer, WithoutCapFsetid([&] {
                       return c.setuid || c.capability
                                  ? Outcome(BackingPwrite(writer, "b", 1, 0))
                                  : Outcome(BackingFtruncate(writer, kPage));
                     }));
    steps.push_back(absl::StrCat(c.name, ": ", answer));
  }
  return steps;
}

// What takes privilege away from a file that is append-only: a write at its
// end, one inside by a descriptor opened before it was, and an fallocate. Of
// each its answer, and the mode, whether the capability is there, the size and
// the blocks. By one without CAP_SETFCAP: of a holder dcfs takes the kernel's
// removal for a removexattr(2), which is refused (docs/limitations.md).
absl::StatusOr<std::vector<std::string>> WritesToAnAppendOnlyFile(
    const Where &where) {
  struct Case {
    std::string_view name;
    bool setuid;
    bool capability;
    size_t size = 2 * kPage;
  };
  constexpr Case kCases[] = {
      {.name = "setuid", .setuid = true, .capability = false},
      {.name = "capable", .setuid = false, .capability = true},
      {.name = "both", .setuid = true, .capability = true},
      {.name = "empty", .setuid = false, .capability = true, .size = 0},
  };
  using Write = std::pair<std::string_view,
                          absl::FunctionRef<std::string(
                              const std::string &, const FileDescriptor &)>>;
  Write writes[] = {
      {"append",
       [](const std::string &path, const FileDescriptor &) {
         absl::StatusOr<FileDescriptor> end =
             syscalls::open(path, O_WRONLY | O_APPEND);
         return end.ok() ? Outcome(BackingWrite(*end, "b", 1))
                         : Outcome(end.status());
       }},
      {"inside",
       [](const std::string &, const FileDescriptor &old) {
         return Outcome(BackingPwrite(old, "b", 1, 0));
       }},
      {"fallocate", [](const std::string &, const FileDescriptor &old) {
         return Outcome(BackingFallocate(old, FALLOC_FL_KEEP_SIZE, 0, 1));
       }}};
  std::vector<std::string> steps;
  for (const Case &c : kCases) {
    for (const auto &[what, write] : writes) {
      ASSIGN_OR_RETURN(std::string path,
                       PrivilegedFile(where, c.setuid, c.capability, c.size));
      ASSIGN_OR_RETURN(FileDescriptor old, syscalls::open(path, O_RDWR));
      int flags = 0;
      RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(old, &flags).status());
      int with = flags | FS_APPEND_FL;
      RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(old, &with).status());
      absl::Cleanup clear = [&] {
        EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(old, &flags), IsOk());
        EXPECT_THAT(syscalls::unlink(path), IsOk());
      };
      ASSIGN_OR_RETURN(std::string answer,
                       Without(std::array{CAP_FSETID, CAP_SETFCAP},
                               [&] { return write(path, old); }));
      bool capable =
          BackingGetxattr(path, "security.capability", nullptr, 0).ok();
      RETURN_IF_ERROR(BackingFsync(old));
      ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
      steps.push_back(absl::StrFormat(
          "%s %s: %s %o%s %d %d", c.name, what, answer, st.st_mode & ALLPERMS,
          capable ? " capable" : "", st.st_size, st.st_blocks));
    }
  }
  return steps;
}

// Whether what sets a file's size moved its modification time, which is long
// past before each.
class SizeSteps {
 public:
  static absl::StatusOr<SizeSteps> Start(const Where &where) {
    std::string path = Path(where.dir, "sized");
    RETURN_IF_ERROR(WriteFile(path, std::string(kPage, 'a')));
    return SizeSteps(std::move(path));
  }

  absl::Status Truncate(std::string_view name, off_t size) {
    return Step(name, [&] { return BackingTruncate(path_, size); });
  }
  absl::Status Ftruncate(std::string_view name, off_t size) {
    return Step(name, [&]() -> absl::Status {
      ASSIGN_OR_RETURN(FileDescriptor fd, Open(O_WRONLY));
      return BackingFtruncate(fd, size);
    });
  }
  absl::Status OpenTruncating(std::string_view name) {
    return Step(name, [&] { return Open(O_WRONLY | O_TRUNC).status(); });
  }
  absl::StatusOr<FileDescriptor> Open(int flags) const {
    return syscalls::open(path_, flags);
  }
  const std::vector<std::string> &steps() const { return steps_; }

 private:
  explicit SizeSteps(std::string path) : path_(std::move(path)) {}

  absl::Status Step(std::string_view name,
                    absl::FunctionRef<absl::Status()> set) {
    constexpr struct timespec kPast = {.tv_sec = 1'000'000'000, .tv_nsec = 0};
    struct timespec times[2] = {kPast, kPast};
    RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, path_, times, 0));
    RETURN_IF_ERROR(set());
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path_));
    steps_.push_back(
        absl::StrCat(name, ", to ", st.st_size, ": ",
                     st.st_mtim.tv_sec == kPast.tv_sec ? "left" : "moved"));
    return absl::OkStatus();
  }

  std::string path_;
  std::vector<std::string> steps_;
};

// Each way to set a size, to another one and to the one there is.
absl::StatusOr<std::vector<std::string>> SizesSetAgain(const Where &where) {
  ASSIGN_OR_RETURN(SizeSteps sized, SizeSteps::Start(where));
  RETURN_IF_ERROR(sized.Truncate("truncate again", kPage));
  RETURN_IF_ERROR(sized.Ftruncate("ftruncate again", kPage));
  RETURN_IF_ERROR(sized.Truncate("truncate", 1));
  RETURN_IF_ERROR(sized.OpenTruncating("O_TRUNC"));
  RETURN_IF_ERROR(sized.OpenTruncating("O_TRUNC again"));
  RETURN_IF_ERROR(sized.Truncate("truncate again", 0));
  RETURN_IF_ERROR(sized.Ftruncate("ftruncate again", 0));
  ASSIGN_OR_RETURN(FileDescriptor open, sized.Open(O_RDWR));
  RETURN_IF_ERROR(sized.OpenTruncating("open, O_TRUNC again"));
  RETURN_IF_ERROR(sized.Truncate("open, truncate", kPage));
  RETURN_IF_ERROR(sized.Truncate("open, truncate again", kPage));
  return sized.steps();
}

// A truncate(2) to nothing of an empty file that is open.
absl::StatusOr<std::vector<std::string>> EmptyAndOpen(const Where &where) {
  ASSIGN_OR_RETURN(SizeSteps sized, SizeSteps::Start(where));
  RETURN_IF_ERROR(sized.Truncate("truncate", 0));
  ASSIGN_OR_RETURN(FileDescriptor open, sized.Open(O_RDONLY));
  RETURN_IF_ERROR(sized.Truncate("open, truncate again", 0));
  return sized.steps();
}

std::string_view CompareTime(const struct timespec &after,
                             const struct timespec &before) {
  std::pair<int64_t, int64_t> a(after.tv_sec, after.tv_nsec);
  std::pair<int64_t, int64_t> b(before.tv_sec, before.tv_nsec);
  if (a == b) return "left";
  return a > b ? "moved" : "backwards";
}

bool TimesMatch(const struct stat &a, const struct stat &b) {
  return a.st_size == b.st_size && a.st_atim.tv_sec == b.st_atim.tv_sec &&
         a.st_atim.tv_nsec == b.st_atim.tv_nsec &&
         a.st_mtim.tv_sec == b.st_mtim.tv_sec &&
         a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
         a.st_ctim.tv_sec == b.st_ctim.tv_sec &&
         a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

absl::Status RecordTimeStep(const Where &where, std::string_view name,
                            absl::FunctionRef<absl::Status()> op,
                            std::vector<std::string> &steps) {
  constexpr struct timespec kPast = {.tv_sec = 1'000'000'000, .tv_nsec = 0};
  std::string path = Path(where.dir, "timed");
  std::string backing = Path(where.backing, "timed");
  struct timespec times[2] = {kPast, kPast};
  RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, path, times, 0));
  ASSIGN_OR_RETURN(struct stat before, syscalls::stat(path));
  RETURN_IF_ERROR(WaitForTheClockPast(TestTmp(), before.st_ctim));
  RETURN_IF_ERROR(op());
  ASSIGN_OR_RETURN(struct stat warm, syscalls::stat(path));
  ASSIGN_OR_RETURN(struct stat warm_backing, syscalls::stat(backing));
  steps.push_back(absl::StrCat(
      name, " (size ", warm.st_size,
      "): warm a=", CompareTime(warm.st_atim, before.st_atim),
      " m=", CompareTime(warm.st_mtim, before.st_mtim),
      " c=", CompareTime(warm.st_ctim, before.st_ctim),
      " backing=", TimesMatch(warm, warm_backing) ? "same" : "diff"));
  // Wait for FUSE_RELEASE before drop_caches (so the inode is evictable), then
  // wait for FUSE_FORGET (ReconcileWritten) after drop_caches so `cold` reads
  // the reconciled cache row (same barrier as CloseWriter above).
  RETURN_IF_ERROR(syscalls::statfs(where.dir).status());
  RETURN_IF_ERROR(WriteFile("/proc/sys/vm/drop_caches", "3\n"));
  RETURN_IF_ERROR(syscalls::statfs(where.dir).status());
  ASSIGN_OR_RETURN(struct stat cold, syscalls::stat(path));
  ASSIGN_OR_RETURN(struct stat cold_backing, syscalls::stat(backing));
  steps.push_back(absl::StrCat(
      name, " cold: a=", CompareTime(cold.st_atim, before.st_atim),
      " m=", CompareTime(cold.st_mtim, before.st_mtim),
      " c=", CompareTime(cold.st_ctim, before.st_ctim),
      " warm=", TimesMatch(cold, warm) ? "same" : "diff",
      " backing=", TimesMatch(cold, cold_backing) ? "same" : "diff"));
  return absl::OkStatus();
}

// Timestamps (atime, mtime, ctime) after fallocate extending vs
// FALLOC_FL_KEEP_SIZE and after plain write(2) overwrite and extend, checked
// warm and after drop_caches against the backing (row F4115; idea from OpenZFS
// cmd/ctime.c and fallocate_extend_timestamps.ksh, rewritten from scratch).
absl::StatusOr<std::vector<std::string>> FallocateAndWriteTimestamps(
    const Where &where) {
  std::string path = Path(where.dir, "timed");
  RETURN_IF_ERROR(WriteFile(path, std::string(kPage, 'a')));
  std::vector<std::string> steps;
  auto falloc_step = [&](std::string_view name, int mode, off_t off) {
    return RecordTimeStep(
        where, name,
        [&]() -> absl::Status {
          ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
          RETURN_IF_ERROR(BackingFallocate(fd, mode, off, kPage));
          return fd.Close();
        },
        steps);
  };
  auto write_step = [&](std::string_view name, int flags,
                        std::string_view byte) {
    return RecordTimeStep(
        where, name,
        [&]() -> absl::Status {
          ASSIGN_OR_RETURN(FileDescriptor fd,
                           syscalls::open(path, O_WRONLY | flags));
          RETURN_IF_ERROR(BackingWrite(fd, byte.data(), byte.size()).status());
          return fd.Close();
        },
        steps);
  };
  RETURN_IF_ERROR(falloc_step("fallocate extend", 0, kPage));
  RETURN_IF_ERROR(falloc_step("fallocate keep_size past EOF",
                              FALLOC_FL_KEEP_SIZE, 2 * kPage));
  RETURN_IF_ERROR(
      falloc_step("fallocate keep_size in range", FALLOC_FL_KEEP_SIZE, 0));
  RETURN_IF_ERROR(write_step("write overwrite", 0, "x"));
  RETURN_IF_ERROR(write_step("write extend", O_APPEND, "y"));
  return steps;
}

// One aligned page written to a new file, by an open or a write flag that asks
// for a synchronous write or by neither, and whether the backing file then has
// a dirty page: a synchronous write has written its data back before it
// returns. Called with periodic writeback off (dirty_writeback_centisecs 0,
// set in PerOpenFlagsTest::ExpectSyncWritesWrittenBack), so a page a plain
// write dirtied stays dirty.
absl::StatusOr<std::vector<std::string>> SyncWrites(const Where &where) {
  struct Case {
    std::string_view name;
    int open_flags;
    int rwf;
  };
  Case cases[] = {
      {.name = "plain", .open_flags = 0, .rwf = 0},
      {.name = "O_SYNC", .open_flags = O_SYNC, .rwf = 0},
      {.name = "O_DSYNC", .open_flags = O_DSYNC, .rwf = 0},
      {.name = "RWF_SYNC", .open_flags = 0, .rwf = RWF_SYNC},
      {.name = "RWF_DSYNC", .open_flags = 0, .rwf = RWF_DSYNC},
  };
  AlignedBuffer buf = MakeAlignedBuffer(kPage);
  struct iovec iov[] = {{.iov_base = buf.get(), .iov_len = kPage}};
  std::vector<std::string> steps;
  for (const Case &c : cases) {
    std::string name = absl::StrCat("sync_", c.name);
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        syscalls::open(Path(where.dir, name),
                       O_CREAT | O_EXCL | O_WRONLY | c.open_flags, 0600));
    steps.push_back(absl::StrCat(
        c.name, " write: ", Outcome(BackingPwritev2(fd, iov, 0, c.rwf)),
        ", dirty: ", Outcome(HasDirtyPages(Path(where.real, name)))));
  }
  return steps;
}

// A backing for `path` under `root`, dcfs mounted over it, and where a
// scenario runs natively and through the mount.
class Served {
 public:
  static absl::StatusOr<std::unique_ptr<Served>> Start(std::string_view root,
                                                       IoPath path) {
    RETURN_IF_ERROR(Mkdir(root));
    std::string source = absl::StrCat(root, "/base");
    std::string real = source;
    RETURN_IF_ERROR(Mkdir(source));
    if (path == IoPath::kDeclined) {
      // Files made in the top overlay live in its upper layer, on the disk.
      ASSIGN_OR_RETURN(std::string one, Overlay(root, "one", source));
      ASSIGN_OR_RETURN(source, Overlay(root, "two", one));
      real = absl::StrCat(root, "/two_upper");
    }
    RETURN_IF_ERROR(Mkdir(Path(source, "native")));
    RETURN_IF_ERROR(Mkdir(Path(source, "served")));
    std::string mnt = absl::StrCat(root, "_mnt");
    RETURN_IF_ERROR(Mkdir(mnt));
    ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                     StartDcfsMount({.source = source,
                                     .mountpoint = mnt,
                                     .cache_db = absl::StrCat(root, ".db"),
                                     // INFO and up: the passthrough line.
                                     .flags = {"stderrthreshold=0"}}));
    return std::unique_ptr<Served>(
        new Served({.dir = Path(source, "native"),
                    .real = Path(real, "native"),
                    .backing = Path(source, "native")},
                   {.dir = Path(mnt, "served"),
                    .real = Path(real, "served"),
                    .backing = Path(source, "served")},
                   std::move(mount)));
  }

  const Where &native() const { return native_; }
  const Where &served() const { return served_; }

  // Unmounts dcfs and returns its log.
  absl::StatusOr<std::string> Stop() {
    ASSIGN_OR_RETURN(std::string log, mount_->Log());
    RETURN_IF_ERROR(mount_->Unmount());
    return log;
  }

 private:
  Served(Where native, Where served, std::unique_ptr<DaemonMount> mount)
      : native_(std::move(native)),
        served_(std::move(served)),
        mount_(std::move(mount)) {}

  Where native_;
  Where served_;
  std::unique_ptr<DaemonMount> mount_;
};

// The answers the backing's own O_DIRECT gives the O_DIRECT scenario on
// btrfs, in both of its cases (below): the unaligned requests are done as
// buffered ones (fs/btrfs/direct-io.c:check_direct_IO refuses an unaligned
// offset or length and the write and read fall back, Linux v6.18), so they
// succeed where ext4 and xfs answer EINVAL.
constexpr std::array<std::string_view, 10> kBtrfsDirectIoAnswers = {
    "pwrite 8192 at 0: 8192",
    "backing pages cached after the write: 0",
    "pread 8192 at 0: 8192",
    "read back equals written: yes",
    "backing pages cached after the read: 0",
    "pwrite 4096 at 1: 4096",
    "pwrite 100 at 0: 100",
    "pread 100 at 0: 100",
    "pread 4096 at 1: 4096",
    "pread 4096 at the end: 0"};

using Scenario =
    absl::FunctionRef<absl::StatusOr<std::vector<std::string>>(const Where &)>;
struct Answers {
  std::vector<std::string> native;
  std::vector<std::string> through_dcfs;
};

// Runs `scenario` natively and through dcfs on `path`.
absl::StatusOr<Answers> Both(IoPath path, std::string_view name,
                             Scenario scenario) {
  bool declined = path == IoPath::kDeclined;
  ASSIGN_OR_RETURN(
      std::unique_ptr<Served> served,
      Served::Start(absl::StrCat(TestTmp(), "/", name,
                                 declined ? "_declined" : "_passthrough"),
                    path));
  Answers answers;
  ASSIGN_OR_RETURN(answers.native, scenario(served->native()));
  ASSIGN_OR_RETURN(answers.through_dcfs, scenario(served->served()));
  ASSIGN_OR_RETURN(std::string log, served->Stop());
  // The path is the one the test names.
  EXPECT_EQ(log.find(kPassthroughOff) != std::string::npos, declined) << log;
  return answers;
}

// The tests are TEST_F, one per path, rather than TEST_P over IoPath: gtest's
// TEST_P makes TestBody public, which misc-override-with-different-visibility
// reports.
class PerOpenFlagsTest : public ::testing::Test {
 protected:
  // Runs `scenario` natively and through dcfs on a backing for `path`,
  // expects the same answers, and returns the native ones.
  static absl::StatusOr<std::vector<std::string>> Differential(
      IoPath path, std::string_view name, Scenario scenario) {
    ASSIGN_OR_RETURN(Answers answers, Both(path, name, scenario));
    EXPECT_EQ(answers.through_dcfs, answers.native);
    return answers.native;
  }

  static bool OnBtrfs() {
    absl::StatusOr<struct statfs> fs = syscalls::statfs(TestTmp());
    return fs.ok() && static_cast<uint32_t>(fs->f_type) == BTRFS_SUPER_MAGIC;
  }
  static bool OnExt4() {
    absl::StatusOr<struct statfs> fs = syscalls::statfs(TestTmp());
    return fs.ok() && fs->f_type == EXT4_SUPER_MAGIC;
  }

  static void ExpectPrivilegeLostOfAppendOnly(IoPath path) {
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> native,
        Differential(path, "append_only", WritesToAnAppendOnlyFile));
    // ext4 keeps the setuid bit, but not from an overlayfs, which asks it as
    // its mounter.
    bool stays = OnExt4() && path == IoPath::kPassthrough;
    auto setuid = [stays](std::string_view what, std::string_view left) {
      return absl::StrCat("setuid ", what, ": ",
                          stays ? "-1 EPERM 4666 8192 16" : left);
    };
    auto both = [stays](std::string_view what, std::string_view left) {
      return absl::StrCat("both ", what, ": ",
                          stays ? "-1 EPERM 4666 capable 8192 16" : left);
    };
    EXPECT_THAT(
        native,
        ElementsAre(
            setuid("append", "1 666 8193 24"),
            setuid("inside", "1 666 8192 16"),
            setuid("fallocate", "0 666 8192 16"),
            "capable append: 1 644 8193 24", "capable inside: 1 644 8192 16",
            "capable fallocate: 0 644 8192 16", both("append", "1 666 8193 24"),
            both("inside", "1 666 8192 16"), both("fallocate", "0 666 8192 16"),
            "empty append: 1 644 1 8", "empty inside: 1 644 1 8",
            "empty fallocate: 0 644 0 8"));
  }

  static void ExpectSizesSetAgain(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "sizes", SizesSetAgain));
    std::string_view again = OnExt4() ? "moved" : "left";
    EXPECT_THAT(
        native,
        ElementsAre(absl::StrCat("truncate again, to 4096: ", again),
                    "ftruncate again, to 4096: moved", "truncate, to 1: moved",
                    "O_TRUNC, to 0: moved", "O_TRUNC again, to 0: moved",
                    absl::StrCat("truncate again, to 0: ", again),
                    "ftruncate again, to 0: moved",
                    "open, O_TRUNC again, to 0: moved",
                    "open, truncate, to 4096: moved",
                    absl::StrCat("open, truncate again, to 4096: ", again)));
  }

  static void ExpectFallocateAndWriteTimestamps(IoPath path) {
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> native,
        Differential(path, "times", FallocateAndWriteTimestamps));
    EXPECT_THAT(
        native,
        ElementsAre(
            "fallocate extend (size 8192): warm a=left m=moved c=moved "
            "backing=same",
            "fallocate extend cold: a=left m=moved c=moved warm=same "
            "backing=same",
            "fallocate keep_size past EOF (size 8192): warm a=left m=moved "
            "c=moved backing=same",
            "fallocate keep_size past EOF cold: a=left m=moved c=moved "
            "warm=same backing=same",
            "fallocate keep_size in range (size 8192): warm a=left m=moved "
            "c=moved backing=same",
            "fallocate keep_size in range cold: a=left m=moved c=moved "
            "warm=same backing=same",
            "write overwrite (size 8192): warm a=left m=moved c=moved "
            "backing=same",
            "write overwrite cold: a=left m=moved c=moved warm=same "
            "backing=same",
            "write extend (size 8193): warm a=left m=moved c=moved "
            "backing=same",
            "write extend cold: a=left m=moved c=moved warm=same "
            "backing=same"));
  }

  static void ExpectOpenedAgain(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "again", OpenedAgain));
    EXPECT_THAT(native, ElementsAre("read: 1", "write: 1",
                                    "read: 1, what was written: yes"));
  }

  static void ExpectDirectIoLikeTheBacking(IoPath path) {
    // Aligned I/O works on all three file systems and, but for btrfs's
    // checksummed file (below), leaves no page of the backing file cached.
    // An unaligned offset or length is EINVAL on ext4 and xfs
    // (fs/iomap/direct-io.c:iomap_dio_bio_iter checks "(pos | length) &
    // (alignment - 1)", Linux v6.18), but btrfs does it as a buffered request
    // (fs/btrfs/direct-io.c:check_direct_IO, then the buffered fallback of
    // btrfs_direct_write and btrfs_direct_read).
    if (!OnBtrfs()) {
      // ext4 and xfs: one case, the file the open creates. Their aligned
      // write is true direct I/O (fs/iomap/direct-io.c:iomap_dio_bio_iter,
      // Linux v6.18), so nothing of it outlives the write and nothing here
      // races (docs/plan/notes/F1417-odirect-btrfs.md).
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                           Differential(path, "direct", [](const Where &where) {
                             return DirectIo(where, /*remove_race=*/false);
                           }));
      EXPECT_THAT(
          native,
          ElementsAre("pwrite 8192 at 0: 8192",
                      "backing pages cached after the write: 0",
                      "pread 8192 at 0: 8192", "read back equals written: yes",
                      "backing pages cached after the read: 0",
                      "pwrite 4096 at 1: -1 EINVAL",
                      "pwrite 100 at 0: -1 EINVAL", "pread 100 at 0: -1 EINVAL",
                      "pread 4096 at 1: -1 EINVAL",
                      "pread 4096 at the end: 0"));
      return;
    }
    // btrfs does an aligned O_DIRECT write to a checksummed file (the
    // default) as a buffered one, and an O_DIRECT read that meets its
    // ordered extent still live falls back to the page cache, which caches
    // the file's pages: the read's page count races the extent's
    // completion, which the write's return does not await
    // (fs/btrfs/direct-io.c:btrfs_direct_write, since commit 968f19c5b1b7,
    // v6.15-rc1; fs/btrfs/direct-io.c:lock_extent_direct answers it
    // -ENOTBLK; fs/btrfs/file.c:btrfs_file_read_iter, all Linux v6.18;
    // docs/plan/notes/F1417-odirect-btrfs.md). Two cases, the NOCOW
    // file (true direct I/O) and the checksummed one (syncfs, below).
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> nocow,
                         Differential(path, "direct_nocow", NocowDirectIo));
    EXPECT_THAT(nocow, ElementsAreArray(kBtrfsDirectIoAnswers));
    // The checksummed file: the race removed by the scenario's syncfs, so
    // what is compared is what the backing answers once the write's ordered
    // extent is complete.
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "direct", [](const Where &where) {
                           return DirectIo(where, /*remove_race=*/true);
                         }));
    EXPECT_THAT(native, ElementsAreArray(kBtrfsDirectIoAnswers));
  }

  static void ExpectNoatimeLikeTheBacking(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "noatime", Noatime));
    EXPECT_THAT(native,
                ElementsAre("O_NOATIME read: 1", "access time moved: no",
                            "plain read: 1", "access time moved: yes"));
  }

  static void ExpectRunsUnlessWritten(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "run", [&](const Where &where) {
                           return RunWhileOpen(where, path);
                         }));
    EXPECT_THAT(native, ElementsAre("a reader: exited with status 0",
                                    "and a writer: -1 ETXTBSY",
                                    "a copy of the writer closed: -1 ETXTBSY",
                                    "write: 1", "fallocate: 0",
                                    "after them: -1 ETXTBSY",
                                    "the writer closed: exited with status 0",
                                    "a writer first: -1 ETXTBSY",
                                    "its reader left: exited with status 0"));
  }

  static void ExpectRunsOnceWritten(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "written", [&](const Where &where) {
                           return RunOnceWritten(where, path);
                         }));
    EXPECT_THAT(native,
                ElementsAre("created whole: yes", "while written: -1 ETXTBSY",
                            "after: exited with status 0", "tmpfile whole: yes",
                            "while written: -1 ETXTBSY",
                            "after: exited with status 0"));
  }

  static void ExpectSyncWritesWrittenBack(IoPath path) {
    // "Setting this to zero disables periodic writeback altogether"
    // (Documentation/admin-guide/sysctl/vm.rst, dirty_writeback_centisecs),
    // so only a sync, or a dirty total past the background threshold that
    // one page per case never reaches, writes a dirty page back.
    ASSERT_THAT(WriteFile("/proc/sys/vm/dirty_writeback_centisecs", "0"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "sync", SyncWrites));
    EXPECT_THAT(native, ElementsAre("plain write: 4096, dirty: yes",
                                    "O_SYNC write: 4096, dirty: no",
                                    "O_DSYNC write: 4096, dirty: no",
                                    "RWF_SYNC write: 4096, dirty: no",
                                    "RWF_DSYNC write: 4096, dirty: no"));
  }
};

class PerOpenFlagsPathTest
    : public PerOpenFlagsTest,
      public testing::WithParamInterface<bedrock::NamedInput<IoPath>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, ODirectReadsAndWritesBehaveLikeTheBacking) {
  ExpectDirectIoLikeTheBacking(GetParam().input);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, ONoatimeReadsLeaveTheAccessTime) {
  ExpectNoatimeLikeTheBacking(GetParam().input);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, AFileOpenedAgainWhileOpenIsOpened) {
  ExpectOpenedAgain(GetParam().input);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, AProgramRunsFromTheBackingUnlessWritten) {
  ExpectRunsUnlessWritten(GetParam().input);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, AProgramRunsFromTheBackingOnceWritten) {
  ExpectRunsOnceWritten(GetParam().input);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, SyncWritesAreWrittenBackBeforeTheyReturn) {
  ExpectSyncWritesWrittenBack(GetParam().input);
}

// xfs and btrfs leave the times at a truncate(2) to the size that the file has,
// but not at an ftruncate(2) or an O_TRUNC; ext4 sets them at each
// (fs/ext4/inode.c:ext4_setattr, fs/xfs/xfs_iops.c:xfs_setattr_size,
// fs/btrfs/inode.c:btrfs_setsize, Linux v6.18). A test, not a proof: which of
// them dcfs takes a request for is proved (tools/parser_proof/proof_only/
// harness_setattr.cc); what each filesystem does then, and which requests the
// kernel sends, is code that no proof here runs.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, ASizeSetAgainMovesTheTimesAsNatively) {
  ExpectSizesSetAgain(GetParam().input);
}

// Linux ext4, xfs and btrfs all call file_modified(file) for both extending
// fallocate(0) and FALLOC_FL_KEEP_SIZE (fs/ext4/extents.c:ext4_fallocate,
// fs/xfs/xfs_file.c:xfs_file_fallocate, fs/btrfs/file.c:btrfs_fallocate,
// Linux v6.12 and v7.3-rc7), as well as for plain write(2), moving mtime and
// ctime while leaving atime unchanged. No proof: tried
// tools/parser_proof/proof_only/harness_{space,io,attribute}_change.cc and
// tools/kernel_proof/harness_{space,io}_calls.cc (the space and io proofs
// explicitly exclude times; attribute_change covers setattr, not fallocate or
// write(2)).
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, FallocateAndWriteMoveTheTimesAsNatively) {
  ExpectFallocateAndWriteTimestamps(GetParam().input);
}

// ext4 refuses itself what would take the setuid bit from an append-only file.
// No proof: tried tools/parser_proof/proof_only/harness_attribute_change.cc,
// which proves that dcfs asks the filesystem as a write does; what each refuses
// is code that no proof here runs.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PerOpenFlagsPathTest, AnAppendOnlyFileLosesItsPrivilege) {
  ExpectPrivilegeLostOfAppendOnly(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, PerOpenFlagsPathTest,
    testing::Values(bedrock::NamedInput<IoPath>{"Passthrough",
                                                IoPath::kPassthrough},
                    bedrock::NamedInput<IoPath>{"Declined", IoPath::kDeclined}),
    bedrock::CaseName());

// Only on the declined path: passthrough keeps the flags its backing file was
// opened with whatever F_SETFL does later
// (test/qemu/guest/kernel_facts_passthrough_test.cc:ODirectSetflTest).
TEST_F(PerOpenFlagsTest, ODirectBySetflBehavesLikeTheBackingDeclined) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       Differential(IoPath::kDeclined, "setfl", DirectBySetfl));
  EXPECT_THAT(
      native,
      ElementsAre(
          "pwrite 8192 at 0: 8192", "F_SETFL O_DIRECT: 0",
          OnBtrfs() ? "pread 4096 at 1: 4096" : "pread 4096 at 1: -1 EINVAL",
          "pread 4096 at 0: 4096", "F_SETFL without O_DIRECT: 0",
          "pread 4096 at 1: 4096"));
}

// Only on the declined path, as ODirectBySetflBehavesLikeTheBackingDeclined.
TEST_F(PerOpenFlagsTest, ODirectAppendBySetflBehavesLikeTheBackingDeclined) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> native,
      Differential(IoPath::kDeclined, "append", DirectAppendBySetfl));
  EXPECT_THAT(native, ElementsAre("pwrite 4096 at 0: 4096, size 4096",
                                  "pwrite 4096 at 0: 4096, size 8192",
                                  "F_SETFL without O_APPEND: 0",
                                  "pwrite 4096 at 0: 4096, size 8192"));
}

// Only with passthrough: without it a program reads the pages of the mount's
// own page cache, so dcfs answers the READs of a hint with their data.
TEST_F(PerOpenFlagsTest, AReadaheadHintReachesTheBackingPassthrough) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       Differential(IoPath::kPassthrough, "hint", WillNeed));
  EXPECT_THAT(native,
              ElementsAre("cached before: 0", "hint: 0", "getxattr: -1 ENODATA",
                          "cached after: 16", "access time moved: no",
                          "read: 524288, what was written: yes"));
}

// With passthrough the kernel reopens the file dcfs registered, for each open.
// (The declined path's backing is an overlay, whose files no program runs from
// without it.)
TEST_F(PerOpenFlagsTest, AFileWhoseProgramRunsFromTheBackingIsRead) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> native,
      Differential(IoPath::kPassthrough, "running", RunningProgram));
  EXPECT_THAT(native, ElementsAre("read: 1, E", "open for writing: -1 ETXTBSY",
                                  "write: 1", "read: 1, x"));
}

// (Not on the declined path: the flags are then an overlayfs's to answer for.)
TEST_F(PerOpenFlagsTest, AnOpenKeepsItsRightsWhenTheFlagsChange) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> native,
      Differential(IoPath::kPassthrough, "flags", FlagsSetSinceTheOpen));
  EXPECT_THAT(
      native,
      ElementsAre("append-only, a new open: -1 EPERM", "allocate: 0",
                  "allocate, size kept: 0", "punch: -1 EPERM", "zero: -1 EPERM",
                  "copy: 4096", "holds: b", "immutable, a new open: -1 EPERM",
                  "allocate: -1 EPERM", "allocate, size kept: -1 EPERM",
                  "punch: -1 EPERM", "zero: -1 EPERM", "copy: -1 EPERM",
                  "holds: b"));
}

// A difference that docs/limitations.md names: to dcfs this truncate(2) looks
// like an open(2) with O_TRUNC. (Of the kernel's requests, as above: no proof.)
TEST_F(PerOpenFlagsTest, ATruncateOfAnEmptyOpenFileMovesTheTimes) {
  ASSERT_OK_AND_ASSIGN(Answers answers,
                       Both(IoPath::kPassthrough, "empty", EmptyAndOpen));
  EXPECT_THAT(answers.native,
              ElementsAre("truncate, to 0: moved",
                          absl::StrCat("open, truncate again, to 0: ",
                                       OnExt4() ? "moved" : "left")));
  EXPECT_THAT(answers.through_dcfs,
              ElementsAre("truncate, to 0: moved",
                          "open, truncate again, to 0: moved"));
}

// ext4 refuses each itself. On xfs and btrfs a descriptor opened before still
// serves; dcfs holds none with passthrough (DirCacheFS::KeepsWriteFd), and an
// immutable file takes no new one: differences that docs/limitations.md names.
// (No proof: of what the filesystems refuse, as above.)
TEST_F(PerOpenFlagsTest, AnImmutableFilesOldWriterPassthrough) {
  ASSERT_OK_AND_ASSIGN(Answers answers, Both(IoPath::kPassthrough, "immutable",
                                             ImmutableSinceTheOpen));
  std::string_view refused = "-1 EPERM";
  EXPECT_THAT(
      answers.native,
      ElementsAre(
          absl::StrCat("ftruncate: ", OnExt4() ? refused : "0"),
          absl::StrCat("write to a setuid file: ", OnExt4() ? refused : "1"),
          absl::StrCat("write to a capable file: ", OnExt4() ? refused : "1")));
  EXPECT_THAT(
      answers.through_dcfs,
      ElementsAre("ftruncate: -1 EPERM", "write to a setuid file: -1 EPERM",
                  "write to a capable file: -1 EPERM"));
}

// Without passthrough dcfs holds a write descriptor, and an ftruncate goes
// through it. (That it does is proved, as above; the rest is the kernel's.)
TEST_F(PerOpenFlagsTest, AnImmutableFilesOldWriterDeclined) {
  ASSERT_OK_AND_ASSIGN(Answers answers, Both(IoPath::kDeclined, "immutable",
                                             ImmutableSinceTheOpen));
  EXPECT_THAT(answers.native,
              ElementsAre("ftruncate: 0", "write to a setuid file: 1",
                          "write to a capable file: 1"));
  EXPECT_THAT(answers.through_dcfs,
              ElementsAre("ftruncate: 0", "write to a setuid file: -1 EPERM",
                          "write to a capable file: -1 EPERM"));
}

}  // namespace
}  // namespace dcfs
