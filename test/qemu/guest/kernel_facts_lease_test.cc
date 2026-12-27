// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A write lease (fcntl(2), F_SETLEASE F_WRLCK) on a descriptor of a backing
// file opened O_RDONLY is granted if and only if that is the file's only open
// file in the kernel (rows F3014 and F3038: dcfs's stop asks so whether a
// program can still change a file through a dead mount: NoOpenFileLeft in
// dcfs/backing.h). Read at Linux v6.12, v6.18 and v7.3-rc7:

//  - fs/locks.c:check_conflicting_open compares the inode's i_writecount and
//    i_readcount with the asker's own part (0 and 1), before and after the
//    lease is in the inode's list. ext4, xfs and btrfs take
//    generic_setlease. (i_readcount is kept whenever CONFIG_FILE_LOCKING is
//    set since 387e3746d01c, v5.3; without it fcntl_setlease is EINVAL.)
//  - Every open file counts from its open to its last fput, but an O_PATH one
//    (fs/open.c:do_dentry_open: i_readcount_inc for one open for reading
//    alone, file_get_write_access for one open for writing;
//    fs/file_table.c:__fput's put_file_access).
//  - A mapping holds its file (mm/mmap.c, vm_file), and a passthrough
//    mapping's is the backing file (fs/fuse/passthrough.c:
//    fuse_passthrough_mmap, fs/backing-file.c:backing_file_mmap), opened with
//    the program's own access mode (fuse_passthrough_open's
//    backing_file_open), whatever the mapping's kind or protection. A fork's
//    copy holds it too.

//  - Without passthrough the mapping holds the FUSE file, so the server gets
//    no RELEASE while it lives (fs/fuse/file.c:fuse_cache_mmap, fuse_release).
//  - The count is down when close(2) or munmap(2) has returned, and when a
//    parent's wait(2) says the program has ended: the backing file's fput
//    inside the FUSE file's release, and a mapping's in munmap, queue a
//    task_work of the calling task, which runs before it returns to user
//    space or, in do_exit, before exit_notify (fs/file_table.c:fput,
//    kernel/task_work.c:task_work_run, which goes on until none is left,
//    kernel/exit.c:do_exit). But for one case, a mapping of a program that
//    ended while another task read its /proc/PID/status, or another file that
//    takes its memory (fs/proc/array.c:proc_pid_status's get_task_mm): the
//    reader's mmput ends the mapping then, after exit_notify. So a refusal
//    may come an instant too long, never a grant too early.

//  - An open for reading, the lease and the statx after them ask nothing of
//    the disk for a file whose inode is in memory. ext4's first open of a
//    regular file after a mount does write the superblock
//    (fs/ext4/file.c:ext4_sample_last_mounted); a file dcfs wrote was opened
//    before, on the same mount. An open moves no access time
//    (file_accessed is the reads').
//  - Another program's open of the file while the lease is held waits for its
//    end, or fails with EWOULDBLOCK if O_NONBLOCK (fs/locks.c:
//    __break_lease), and the holder gets SIGIO, or F_SETSIG's signal.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

// chosen: many times what a count that lags once in a while could hide in.
constexpr int kRounds = 100;

size_t PageSize() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }

// "granted", or the errno of the refusal: a write lease on a new O_RDONLY
// descriptor of the object `path_fd` pins, gone with that descriptor.
absl::StatusOr<std::string> AskForLease(const FileDescriptor &path_fd) {
  ASSIGN_OR_RETURN(FileDescriptor reader,
                   syscalls::open(ProcFdPath(path_fd), O_RDONLY | O_NONBLOCK));
  RETURN_IF_ERROR(syscalls::fcntl<F_SETSIG>(reader, SignalIgnoredByDefault()));
  absl::Status leased = syscalls::fcntl<F_SETLEASE>(reader, F_WRLCK);
  if (leased.ok()) return "granted";
  return ErrnoToErrorName(StatusToErrno(leased));
}

// A backing file "f" of one page behind a passthrough mount that the test
// serves (raw_fuse.h), and an O_PATH descriptor of it, as dcfs holds one.
class LeaseFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    name_ = ::testing::UnitTest::GetInstance()->current_test_info()->name();
    dir_ = absl::StrCat(TestTmp(), "/", name_);
    ASSERT_THAT(Mkdir(dir_), IsOk());
    std::string source = absl::StrCat(dir_, "/src");
    ASSERT_THAT(Mkdir(source), IsOk());
    ASSERT_THAT(ServeMade(source), IsOk());
  }

  // Serves the directory `source` in place of what was served before.
  absl::Status ServeMade(const std::string &source) {
    server_.reset();
    std::string file = absl::StrCat(source, "/f");
    RETURN_IF_ERROR(WriteStringToFile(file, std::string(PageSize(), 'x')));
    ASSIGN_OR_RETURN(path_fd_, syscalls::open(file, O_PATH));
    // A source may be an overlayfs, as dcfs's.
    ASSIGN_OR_RETURN(server_,
                     MountMirror(absl::StrCat(name_, "_mnt", ++mounts_), source,
                                 {.max_stack_depth = 2}));
    return absl::OkStatus();
  }

  absl::StatusOr<FileDescriptor> OpenServed(int flags) {
    return server_->Serve(
        [&] { return syscalls::open(server_->In("f"), flags); });
  }
  // Closes `fd`; the server has answered the RELEASE, if that was the last
  // use, and so holds nothing open of the file.
  absl::Status CloseServed(FileDescriptor &fd) {
    return server_->Serve([&]() -> absl::Status {
      RETURN_IF_ERROR(fd.Close());
      return Barrier(*server_);
    });
  }

  // Maps the served file, opened with `open_flags`, and closes it as
  // CloseServed does.
  absl::StatusOr<void *> MapAndClose(int open_flags, int prot, int kind) {
    ASSIGN_OR_RETURN(FileDescriptor fd, OpenServed(open_flags));
    ASSIGN_OR_RETURN(void *mapping,
                     syscalls::mmap(nullptr, PageSize(), prot, kind, fd, 0));
    RETURN_IF_ERROR(CloseServed(fd));
    return mapping;
  }

  // The server ends its registrations and then itself, as dcfs does at a
  // SIGTERM (DirCacheFS::EndPassthrough).
  absl::Status StopInOrder() {
    RETURN_IF_ERROR(server_->EndRegistrations());
    return server_->Die();
  }

  // How many RELEASEs the server has read.
  int Releases() const {
    int releases = 0;
    for (const DecodedRequest &request : server_->Decoded()) {
      if (std::holds_alternative<ReleaseRequest>(request.body)) ++releases;
    }
    return releases;
  }

  std::string name_;
  std::string dir_;
  FileDescriptor path_fd_;
  // Null only while SetUp or ServeMade mounts.
  absl_nullable std::unique_ptr<RawFuse> server_;
  int mounts_ = 0;
};

// A shared writable mapping counts from its open to its munmap: with the
// file closed, the server stopped in order, the dead mount lazily
// unmounted. After the munmap the lease is granted.
TEST_F(LeaseFactsTest, ASharedMappingIsRefusedUntilItGoes) {
  ASSERT_OK_AND_ASSIGN(void *mapping,
                       MapAndClose(O_RDWR, PROT_READ | PROT_WRITE, MAP_SHARED));
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN")) << "closed";
  ASSERT_THAT(StopInOrder(), IsOk());
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN")) << "stopped";
  ASSERT_THAT(BackingUmount2(server_->mountpoint(), MNT_DETACH), IsOk());
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN")) << "detached";
  static_cast<char *>(mapping)[0] = 'S';
  ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
}

// Each process's copy of a forked mapping counts: with the child's gone, the
// parent's alone.
TEST_F(LeaseFactsTest, OneCopyOfAForkedMappingIsRefused) {
  ASSERT_OK_AND_ASSIGN(void *mapping,
                       MapAndClose(O_RDWR, PROT_READ | PROT_WRITE, MAP_SHARED));
  EXPECT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                RETURN_IF_ERROR(syscalls::munmap(mapping, PageSize()));
                return AskForLease(path_fd_);
              }),
              IsOkAndHolds("EAGAIN"));
  ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"))
      << "the child has ended";
}

// The mapping's kind does not matter, only the open it was made from: a
// read-only shared one of a writable open, which mprotect(2) can make
// writable later, and a private one count; so does one of a read-only open,
// which mprotect cannot make writable (EACCES) but which reads.
TEST_F(LeaseFactsTest, EveryMappingIsRefused) {
  struct Case {
    std::string_view name;
    int open_flags;
    int prot;
    int kind;
    std::string_view made_writable;
  };
  for (const Case &c : {Case{.name = "read-only of a writable open",
                             .open_flags = O_RDWR,
                             .prot = PROT_READ,
                             .kind = MAP_SHARED,
                             .made_writable = "ok"},
                        Case{.name = "private of a writable open",
                             .open_flags = O_RDWR,
                             .prot = PROT_READ | PROT_WRITE,
                             .kind = MAP_PRIVATE,
                             .made_writable = "ok"},
                        Case{.name = "of a read-only open",
                             .open_flags = O_RDONLY,
                             .prot = PROT_READ,
                             .kind = MAP_SHARED,
                             .made_writable = "EACCES"}}) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(void *mapping,
                         MapAndClose(c.open_flags, c.prot, c.kind));
    EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN"));
    absl::Status writable =
        Mprotect(mapping, PageSize(), PROT_READ | PROT_WRITE);
    EXPECT_EQ(writable.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(writable)),
              c.made_writable);
    EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN"));
    ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
    EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
  }
}

// An open file counts, of each access mode, and a server's own; an O_PATH
// one does not (the server's held descriptor is one).
TEST_F(LeaseFactsTest, AnOpenFileIsRefusedAndAnOPathOneIsNot) {
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
  for (int flags : {O_RDONLY, O_WRONLY, O_RDWR}) {
    SCOPED_TRACE(flags);
    ASSERT_OK_AND_ASSIGN(FileDescriptor open, OpenServed(flags));
    EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN"));
    ASSERT_THAT(CloseServed(open), IsOk());
    EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
  }
}

// The count is down when the call that ended the last use returns: the
// munmap of a passthrough mapping, or a wait for a child that ended with the
// file open (on the backing itself: the same last fput, by the task that
// ends). Not mapped by the child: the guest's memory sampler reads every
// process's status, which may put the end of a mapping off (above).
TEST_F(LeaseFactsTest, NothingLagsAfterAMunmapOrAnExit) {
  for (int round = 0; round < kRounds; ++round) {
    ASSERT_OK_AND_ASSIGN(
        void *mapping, MapAndClose(O_RDWR, PROT_READ | PROT_WRITE, MAP_SHARED));
    static_cast<char *>(mapping)[0] = 'S';
    ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
    ASSERT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted")) << round;
  }
  std::string file = absl::StrCat(dir_, "/src/f");
  for (int round = 0; round < kRounds; ++round) {
    ASSERT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                  ASSIGN_OR_RETURN(FileDescriptor fd,
                                   syscalls::open(file, O_RDWR));
                  std::move(fd).Leak();  // The child's exit closes it.
                  return AskForLease(path_fd_);
                }),
                IsOkAndHolds("EAGAIN"));
    ASSERT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted")) << round;
  }
}

// A file still open when the server ends is refused until its close on the
// dead mount, and then granted. The connection has a reference of its own to
// the file the server registered for it (fs/fuse/backing.c:
// fuse_backing_open's fb->file), which counts as an open one until the
// server's FUSE_DEV_IOC_BACKING_CLOSE or the connection's end, so dcfs
// ends the registration before it asks (DirCacheFS::EndPassthrough); the
// program's open is a file of its own (fuse_passthrough_open's
// backing_file_open), and holds fb too (the FUSE inode's), from before it
// counts until its release.
TEST_F(LeaseFactsTest, AFileOpenAtTheServersEndIsRefusedUntilItsClose) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor kept, OpenServed(O_RDWR));
  ASSERT_THAT(StopInOrder(), IsOk());
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN"));
  // ENOTCONN is the dead mount's own answer to the flush.
  EXPECT_THAT(kept.Close(), Not(IsOk()));
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
  ASSERT_THAT(BackingUmount2(server_->mountpoint(), MNT_DETACH), IsOk());
}

// A server that died ended no registration, and the lease is refused
// after the file's close too, though no program has it open: what
// EndPassthrough is for.
TEST_F(LeaseFactsTest, ARegistrationLeftBehindIsRefusedAfterTheCloseToo) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor kept, OpenServed(O_RDONLY));
  ASSERT_THAT(server_->Die(), IsOk());
  EXPECT_THAT(kept.Close(), Not(IsOk()));
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("EAGAIN"));
  ASSERT_THAT(BackingUmount2(server_->mountpoint(), MNT_DETACH), IsOk());
}

// With its inode in memory through the O_PATH descriptor, the open, the lease
// and the statx read nothing after the caches are dropped, and the access
// time stays (that the counter sees a read: kernel_facts_held_fd_test).
TEST_F(LeaseFactsTest, TheQuestionReadsNothingAndMovesNoAccessTime) {
  // Older than the modification time, which a read moves under relatime.
  ASSERT_OK_AND_ASSIGN(struct statx before,
                       BackingStatx(path_fd_, "", AT_EMPTY_PATH, STATX_ATIME));
  ASSERT_THAT(DropCachesQuiesced(TestTmp()), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t reads, CostCgroupReadRequests("vdb"));
  for (int round = 0; round < kRounds; ++round) {
    ASSERT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
    ASSERT_THAT(BackingStatx(path_fd_, "", AT_EMPTY_PATH, STATX_BASIC_STATS),
                IsOk());
  }
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(reads));
  ASSERT_OK_AND_ASSIGN(struct statx after,
                       BackingStatx(path_fd_, "", AT_EMPTY_PATH, STATX_ATIME));
  EXPECT_EQ(after.stx_atime.tv_sec, before.stx_atime.tv_sec);
  EXPECT_EQ(after.stx_atime.tv_nsec, before.stx_atime.tv_nsec);
}

// What another program sees of the lease while it lasts: its open of the
// backing file with O_NONBLOCK fails with EWOULDBLOCK, and the holder, told
// by a signal ignored by default, goes on. Once the holder's descriptor is
// closed the open succeeds.
TEST_F(LeaseFactsTest, AnOpenMeanwhileIsToldToWaitAndTheHolderGoesOn) {
  std::string file = absl::StrCat(dir_, "/src/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor holder,
                       syscalls::open(file, O_RDONLY | O_NONBLOCK));
  ASSERT_THAT(syscalls::fcntl<F_SETSIG>(holder, SignalIgnoredByDefault()),
              IsOk());
  ASSERT_THAT(syscalls::fcntl<F_SETLEASE>(holder, F_WRLCK), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::open(file, O_RDWR | O_NONBLOCK).status()),
            EWOULDBLOCK);
  ASSERT_THAT(holder.Close(), IsOk());
  EXPECT_THAT(syscalls::open(file, O_RDWR | O_NONBLOCK), IsOk());
}

// Over an overlayfs the answer says nothing of a mapping: passthrough puts
// the overlayfs file in the mapping, then ovl_mmap puts the file below in its
// place (fs/overlayfs/file.c; mm/util.c:vma_set_file drops the first), so
// the overlayfs inode has no open file left once the descriptor is closed,
// and the lease is granted while a store through the mapping still changes
// the file. So dcfs does not ask there (DirCacheFS::
// EndHoldsNothingCanStoreTo).
TEST_F(LeaseFactsTest, OverAnOverlayfsAMappingIsNotCounted) {
  std::string base = absl::StrCat(dir_, "/base");
  ASSERT_THAT(Mkdir(base), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string source, Overlay(dir_, "one", base));
  absl::Cleanup unmount_source = [this, &source] {
    server_.reset();
    path_fd_ = FileDescriptor();
    EXPECT_THAT(BackingUmount2(source, 0), IsOk());
  };
  ASSERT_THAT(ServeMade(source), IsOk());
  ASSERT_OK_AND_ASSIGN(void *mapping,
                       MapAndClose(O_RDWR, PROT_READ | PROT_WRITE, MAP_SHARED));
  EXPECT_THAT(AskForLease(path_fd_), IsOkAndHolds("granted"));
  static_cast<char *>(mapping)[0] = 'S';
  ASSERT_OK_AND_ASSIGN(std::string now,
                       ReadFileToString(absl::StrCat(source, "/f")));
  EXPECT_EQ(now[0], 'S');
  ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
}

// Without passthrough (a backing two overlayfs deep) a mapping is of the
// FUSE file, whose pages the server writes: the server gets no RELEASE while
// it lives, so such a file is open to it, and never asked about.
TEST_F(LeaseFactsTest, WithoutPassthroughAMappingKeepsTheFileOpen) {
  std::string base = absl::StrCat(dir_, "/base");
  ASSERT_THAT(Mkdir(base), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string lower, Overlay(dir_, "one", base));
  absl::Cleanup unmount_lower = [&lower] {
    EXPECT_THAT(BackingUmount2(lower, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string source, Overlay(dir_, "two", lower));
  absl::Cleanup unmount_source = [this, &source] {
    server_.reset();
    path_fd_ = FileDescriptor();
    EXPECT_THAT(BackingUmount2(source, 0), IsOk());
  };
  ASSERT_THAT(ServeMade(source), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenServed(O_RDWR));
  ASSERT_OK_AND_ASSIGN(
      void *mapping, syscalls::mmap(nullptr, PageSize(), PROT_READ | PROT_WRITE,
                                    MAP_SHARED, fd, 0));
  int releases = Releases();
  ASSERT_THAT(CloseServed(fd), IsOk());
  EXPECT_EQ(Releases(), releases);
  ASSERT_THAT(server_->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(syscalls::munmap(mapping, PageSize()));
    return Barrier(*server_);
  }),
              IsOk());
  EXPECT_EQ(Releases(), releases + 1);
}

}  // namespace
}  // namespace dcfs
