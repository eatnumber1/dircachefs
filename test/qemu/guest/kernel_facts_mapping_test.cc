// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A shared writable mapping of a passthrough file, as dcfs's are, whose
// descriptor is closed (row F3014), maps the backing file
// (fs/fuse/passthrough.c:fuse_passthrough_mmap,
// fs/backing-file.c:backing_file_mmap), which holds the FUSE file's path:
// what is done through it reaches the backing file with no request. dcfs
// keeps such a file's attributes and security.capability unknown until the
// last FORGET and lets a stop with it be clean, on the claim: a mapping
// changes no name and not the size, and of what dcfs caches (names,
// attributes, xattrs) only the attributes and security.capability.

// Every path by which a mapping reaches the file, read at Linux v6.12 and
// v7.3-rc7 (the same functions; remove_vma is mm/mmap.c at v6.12, mm/vma.c
// at v7.3-rc7), and what it can change on the backing file:
//  - a store (mm/memory.c:do_shared_fault, wp_page_shared; page_mkwrite:
//    mm/filemap.c:filemap_page_mkwrite, ext4_page_mkwrite, xfs and btrfs's;
//    file_update_time): data, mtime, ctime, blocks; past EOF it faults
//    (mm/filemap.c:filemap_fault): never the size. Tested.
//  - MADV_POPULATE_WRITE (mm/madvise.c:madvise_populate): the same write
//    faults. Tested.
//  - Indirect stores, members of the store's class (dcfs's "store" dirty
//    reason): each writes the mapped pages through a FOLL_WRITE page walk
//    (mm/gup.c, check_vma_flags: a shared mapping must be writable) or a
//    copy to user memory, so the same write fault and page_mkwrite as a
//    store: process_vm_writev (mm/process_vm_access.c:process_vm_rw_core),
//    a write of /proc/PID/mem (fs/proc/base.c:mem_rw, access_remote_vm),
//    ptrace's POKEDATA (kernel/ptrace.c:ptrace_access_vm), and a read(), or
//    an O_DIRECT read that pins the pages, into a buffer in the mapping.
//    Not tested apart: the store's own case covers what the fault changes.

//  - MADV_REMOVE (mm/madvise.c:madvise_remove: vfs_fallocate of vm_file,
//    PUNCH_HOLE | KEEP_SIZE, checked only by vma_is_shared_maywrite):
//    blocks, mtime, ctime, and by file_modified's file_remove_privs the
//    set-id bits and security.capability; not the size. Tested.
//  - msync (mm/msync.c: vfs_fsync_range) and MADV_PAGEOUT or reclaim
//    (madvise_pageout_page_range, pageout): writeback, blocks. Tested.
//  - MADV_COLD, MADV_DONTNEED (page tables) and MADV_WILLNEED (vfs_fadvise
//    readahead): nothing written. Tested.

//  - munmap (remove_vma's fput of the backing file; ext4_release_file may
//    allocate delayed blocks), mprotect and mremap (mm/mprotect.c,
//    mm/mremap.c: page tables and the vma). Tested.
//  - remap_file_pages (mm/mmap.c: since Linux 4.0 a do_mmap of vma->vm_file,
//    the backing file, which runs its ->mmap: ext4_file_mmap's and xfs's
//    file_accessed may move the access time, with no request; btrfs_file_mmap
//    likewise): nothing written. Tested.
//  - process_madvise (mm/madvise.c:vector_madvise) of one's own process
//    takes every advice madvise does, MADV_REMOVE included (the remote-only
//    list, process_madvise_remote_valid, applies when mm != current->mm, at
//    v6.18 and v7.3-rc7), and IORING_OP_MADVISE (io_uring/advise.c:
//    io_madvise's do_madvise on current->mm) likewise: each is madvise's own
//    path above, tested there.
//  - Not tested, as none writes the file: MADV_COLLAPSE
//    (mm/khugepaged.c:collapse_file refuses a file open for writing),
//    MADV_FREE (anonymous only), userfaultfd (vma_can_userfault: anonymous,
//    shmem, hugetlb), process_madvise of another process (COLD, PAGEOUT,
//    WILLNEED, COLLAPSE: process_madvise_remote_valid), MADV_HWPOISON (page
//    cache only).

//  - IMA and EVM: an IMA appraisal with xattr updates rewrites security.ima
//    at the last writer's close (security/integrity/ima/ima_main.c:
//    ima_check_last_writer), which a munmap can be, and EVM's HMAC rewrites
//    security.evm at a mode change (security/integrity/evm/evm_main.c:
//    evm_inode_post_setattr), which MADV_REMOVE's removal is. The close of
//    any passthrough open does the same: the gap dcfs/dir_cache_fs_internal.h
//    names. The test kernels build neither (tinyconfig and
//    @bedrock//test/qemu:need_kernel_config.txt), so nothing here exercises it.

// Each case maps a file through a passthrough mount of the test's own
// (raw_fuse.h), ends the server and detaches the dead mount, does one thing
// through the mapping from a task without CAP_FSETID, and compares the backing
// directory's names and the file's size, mode and xattrs with what they were;
// on each tested kernel and filesystem.
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/fuse.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <unistd.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/testonly/capabilities.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/timestamps.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kCapability = "security.capability";
// chosen: a user xattr, which nothing a mapping does may touch.
constexpr std::string_view kUserXattr = "user.dcfs";
// chosen: two pages of the file are mapped.
constexpr size_t kPages = 2;
// chosen: room for the few xattr names and values the test sets.
constexpr size_t kXattrBuffer = 4096;

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

size_t PageSize() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data,
// include/uapi/linux/capability.h).
absl::Status SetFileCapability(std::string_view path) {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return BackingSetxattr(
      path, kCapability,
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// What dcfs could cache of the backing directory `dir` and its file `f`:
// the names, the directory's own mode, size, mtime and ctime (not its access
// time, which the listing here moves), and the file's size, mode bits and
// xattrs.
struct Seen {
  std::vector<std::string> names;
  std::string dir;
  int64_t size = 0;
  std::string mode;
  absl::btree_map<std::string, std::string> xattrs;
};

absl::StatusOr<Seen> Look(std::string_view dir) {
  Seen seen;
  ASSIGN_OR_RETURN(seen.names, ListDirectory(dir));
  ASSIGN_OR_RETURN(struct stat dir_st, BackingFstatat(DirFd::kCwd, dir));
  seen.dir = absl::StrFormat("mode %o size %d mtime %d.%09d ctime %d.%09d",
                             dir_st.st_mode, dir_st.st_size,
                             dir_st.st_mtim.tv_sec, dir_st.st_mtim.tv_nsec,
                             dir_st.st_ctim.tv_sec, dir_st.st_ctim.tv_nsec);
  std::string file = Path(dir, "f");
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, file));
  seen.size = st.st_size;
  seen.mode = absl::StrFormat("%o", st.st_mode & kModeBits);
  std::string list(kXattrBuffer, '\0');
  ASSIGN_OR_RETURN(size_t listed,
                   BackingListxattr(file, list.data(), list.size()));
  list.resize(listed);
  for (std::string_view name : absl::StrSplit(list, '\0', absl::SkipEmpty())) {
    std::string value(kXattrBuffer, '\0');
    ASSIGN_OR_RETURN(size_t n,
                     BackingGetxattr(file, name, value.data(), value.size()));
    value.resize(n);
    seen.xattrs.emplace(name, std::move(value));
  }
  return seen;
}

// A file mapped through a FUSE mount whose server died and whose dead mount is
// detached: `src` is the backing directory, `addr` the mapping of
// the file's first kPages pages, `length` its bytes.
struct Mapped {
  std::string src;
  void *addr = nullptr;
  size_t length = 0;
};

// `f` in a new backing directory `tag`: kPages pages of 'x', setuid and
// setgid (mode 6755), a capability and a user xattr; a second file `g`.
// Mapped `map_pages` pages long by passthrough, its descriptor closed.
absl::StatusOr<Mapped> MapOnADeadMount(std::string_view tag,
                                       size_t map_pages = kPages) {
  Mapped mapped{.src = Path(TestTmp(), absl::StrCat(tag, "_src"))};
  RETURN_IF_ERROR(Mkdir(mapped.src));
  std::string file = Path(mapped.src, "f");
  RETURN_IF_ERROR(
      WriteStringToFile(file, std::string(kPages * PageSize(), 'x')));
  RETURN_IF_ERROR(syscalls::chmod(file, 06755));
  RETURN_IF_ERROR(SetFileCapability(file));
  constexpr std::array<uint8_t, 4> kValue = {'k', 'e', 'p', 't'};
  RETURN_IF_ERROR(BackingSetxattr(file, kUserXattr, kValue, 0));
  RETURN_IF_ERROR(WriteStringToFile(Path(mapped.src, "g"), "other\n"));
  // The directory's times are compared after a case: aged, a change of the
  // directory then shows in them, within a clock tick of its making or not.
  RETURN_IF_ERROR(AgeTheDirectory(mapped.src));
  ASSIGN_OR_RETURN(std::unique_ptr<RawFuse> server,
                   MountMirror(absl::StrCat(tag, "_mnt"), mapped.src));
  mapped.length = map_pages * PageSize();
  ASSIGN_OR_RETURN(mapped.addr, server->Serve([&]() -> absl::StatusOr<void *> {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(server->In("f"), O_RDWR));
    ASSIGN_OR_RETURN(void *addr,
                     syscalls::mmap(nullptr, mapped.length,
                                    PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    RETURN_IF_ERROR(fd.Close());
    return addr;
  }));
  RETURN_IF_ERROR(server->Die());
  RETURN_IF_ERROR(BackingUmount2(server->mountpoint(), MNT_DETACH));
  return mapped;
}

// Runs `action` on `mapped` in a child that has dropped CAP_FSETID (so that
// a privilege removal the kernel makes for an unprivileged writer is made):
// "ok", or the errno of the action's failure.
absl::StatusOr<std::string> AsUnprivilegedWriter(
    const Mapped &mapped,
    absl::FunctionRef<absl::Status(const Mapped &)> action) {
  return InChild(
      [&]() -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
        sets.effective = Without(sets.effective, CAP_FSETID);
        sets.permitted = Without(sets.permitted, CAP_FSETID);
        RETURN_IF_ERROR(syscalls::capset(sets));
        return Result(action(mapped));
      },
      std::nullopt);
}

absl::Status Store(const Mapped &mapped) {
  static_cast<char *>(mapped.addr)[0] = 'S';
  return absl::OkStatus();
}

// What a case expects of the backing after it: the same names, size and
// user xattr always; the capability and the set-id bits as `privileges_kept`
// says.
void ExpectOnlyWhatAMappingMayChange(const Seen &before, const Seen &after,
                                     bool privileges_kept) {
  EXPECT_EQ(after.names, before.names);
  EXPECT_EQ(after.dir, before.dir);
  EXPECT_EQ(after.size, before.size);
  EXPECT_EQ(after.xattrs.at(std::string(kUserXattr)), "kept");
  absl::btree_map<std::string, std::string> others = after.xattrs;
  absl::btree_map<std::string, std::string> before_others = before.xattrs;
  others.erase(std::string(kCapability));
  before_others.erase(std::string(kCapability));
  EXPECT_EQ(others, before_others) << "no xattr but the capability";
  EXPECT_EQ(after.xattrs.contains(std::string(kCapability)), privileges_kept);
  EXPECT_EQ(after.mode, privileges_kept ? "6755" : "755");
}

// One case: `action` through the mapping, then the comparison.
void ExpectAfter(std::string_view tag,
                 absl::FunctionRef<absl::Status(const Mapped &)> action,
                 bool privileges_kept) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped, MapOnADeadMount(tag));
  ASSERT_OK_AND_ASSIGN(Seen before, Look(mapped.src));
  ASSERT_EQ(before.mode, "6755");
  ASSERT_TRUE(before.xattrs.contains(std::string(kCapability)));
  EXPECT_THAT(AsUnprivilegedWriter(mapped, action), IsOkAndHolds("ok"));
  ASSERT_OK_AND_ASSIGN(Seen after, Look(mapped.src));
  ExpectOnlyWhatAMappingMayChange(before, after, privileges_kept);
  if (mapped.addr != nullptr) {
    EXPECT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
  }
}

TEST(MappingFactsTest, AStoreChangesTheDataAndTheTimesOnly) {
  ExpectAfter("store", Store, /*privileges_kept=*/true);
}

// `f` of the backing directory `src` as the backing file system stats it.
absl::StatusOr<struct stat> StatOfF(const Mapped &mapped) {
  return BackingFstatat(DirFd::kCwd, Path(mapped.src, "f"));
}

std::pair<int64_t, int64_t> Ordered(const struct timespec &time) {
  return {time.tv_sec, time.tv_nsec};
}

// A store into a hole allocates its block and stamps mtime and ctime
// (page_mkwrite's file_update_time), with no request.
TEST(MappingFactsTest, AStoreIntoAHoleMovesTheBlocksTheMtimeAndTheCtime) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped, MapOnADeadMount("hole"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor backing,
                       syscalls::open(Path(mapped.src, "f"), O_RDWR));
  ASSERT_THAT(
      BackingFallocate(backing, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0,
                       static_cast<off_t>(mapped.length)),
      IsOk());
  ASSERT_THAT(BackingFsync(backing), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat before, StatOfF(mapped));
  ASSERT_THAT(WaitForTheClockPast(mapped.src, before.st_ctim), IsOk());

  EXPECT_THAT(AsUnprivilegedWriter(mapped, Store), IsOkAndHolds("ok"));
  // The block is allocated at the latest by the write back.
  ASSERT_THAT(BackingFsync(backing), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat after, StatOfF(mapped));
  EXPECT_GT(after.st_blocks, before.st_blocks);
  EXPECT_GT(Ordered(after.st_mtim), Ordered(before.st_mtim));
  EXPECT_GT(Ordered(after.st_ctim), Ordered(before.st_ctim));
  EXPECT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
}

TEST(MappingFactsTest, PopulateWriteIsAStore) {
  ExpectAfter(
      "populate",
      [](const Mapped &m) {
        return Madvise(m.addr, m.length, MADV_POPULATE_WRITE);
      },
      /*privileges_kept=*/true);
}

// The one path that removes the capability and the set-id bits.
TEST(MappingFactsTest, RemoveRemovesTheCapabilityAndTheSetidBits) {
  ExpectAfter(
      "remove",
      [](const Mapped &m) { return Madvise(m.addr, PageSize(), MADV_REMOVE); },
      /*privileges_kept=*/false);
}

TEST(MappingFactsTest, AnMsyncOfAStoreChangesNothingMore) {
  ExpectAfter(
      "msync",
      [](const Mapped &m) -> absl::Status {
        RETURN_IF_ERROR(Store(m));
        return syscalls::msync(m.addr, m.length, MS_SYNC);
      },
      /*privileges_kept=*/true);
}

TEST(MappingFactsTest, APageoutOfAStoreChangesNothingMore) {
  ExpectAfter(
      "pageout",
      [](const Mapped &m) -> absl::Status {
        RETURN_IF_ERROR(Store(m));
        return Madvise(m.addr, m.length, MADV_PAGEOUT);
      },
      /*privileges_kept=*/true);
}

TEST(MappingFactsTest, DontneedColdAndWillneedChangeNothing) {
  ExpectAfter(
      "advice",
      [](const Mapped &m) -> absl::Status {
        RETURN_IF_ERROR(Madvise(m.addr, m.length, MADV_DONTNEED));
        RETURN_IF_ERROR(Madvise(m.addr, m.length, MADV_COLD));
        return Madvise(m.addr, m.length, MADV_WILLNEED);
      },
      /*privileges_kept=*/true);
}

// The backing file's ->mmap runs again, through the dead mount, with no
// request: the backing directory's names and attributes, and the file's
// size, mode and xattrs, stay as they were (ExpectAfter compares those, not
// the data or the times).
TEST(MappingFactsTest, RemapFilePagesKeepsNamesSizeModeAndXattrs) {
  ExpectAfter(
      "remap",
      [](const Mapped &m) -> absl::Status {
        return RemapFilePages(m.addr, PageSize(), 1);
      },
      /*privileges_kept=*/true);
}

// chosen: a time long past, older than any mtime here.
constexpr struct timespec kOldTime = {.tv_sec = 1'000'000'000, .tv_nsec = 0};

// Sets the access time of `path` to kOldTime, which the next access moves
// whatever relatime says: it is older than the mtime.
absl::Status SetOldAccessTime(std::string_view path) {
  constexpr struct timespec kTimes[2] = {kOldTime,
                                         {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  return BackingUtimensat(DirFd::kCwd, path, kTimes, 0);
}

// What that ->mmap does change: its file_accessed moves the backing file's
// access time.
TEST(MappingFactsTest, RemapFilePagesMovesTheAccessTime) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped, MapOnADeadMount("remap_atime"));
  ASSERT_THAT(SetOldAccessTime(Path(mapped.src, "f")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat before, StatOfF(mapped));
  ASSERT_EQ(Ordered(before.st_atim), Ordered(kOldTime));

  EXPECT_THAT(AsUnprivilegedWriter(mapped,
                                   [](const Mapped &m) -> absl::Status {
                                     return RemapFilePages(m.addr, PageSize(),
                                                           1);
                                   }),
              IsOkAndHolds("ok"));
  ASSERT_OK_AND_ASSIGN(struct stat after, StatOfF(mapped));
  EXPECT_GT(Ordered(after.st_atim), Ordered(before.st_atim));
  EXPECT_EQ(Ordered(after.st_mtim), Ordered(before.st_mtim));
  EXPECT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
}

// Of a shared mapping made from a read-only open the kernel refuses it, and
// moves no access time: the mapping has no VM_SHARED (mm/mmap.c:do_mmap, for a
// file opened without FMODE_WRITE), which remap_file_pages asks for. So only
// a file that had a writable open is mapped again after its close.
TEST(MappingFactsTest, RemapFilePagesOfAReadOnlyOpensMappingIsRefused) {
  std::string src = Path(TestTmp(), "remap_reader_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(Path(src, "f"), std::string(PageSize(), 'x')),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> server,
                       MountMirror("remap_reader_mnt", src));
  ASSERT_OK_AND_ASSIGN(
      void *mapping, server->Serve([&]() -> absl::StatusOr<void *> {
        ASSIGN_OR_RETURN(FileDescriptor fd,
                         syscalls::open(server->In("f"), O_RDONLY));
        ASSIGN_OR_RETURN(
            void *addr,
            syscalls::mmap(nullptr, PageSize(), PROT_READ, MAP_SHARED, fd, 0));
        RETURN_IF_ERROR(fd.Close());
        return addr;
      }));
  ASSERT_THAT(SetOldAccessTime(Path(src, "f")), IsOk());
  EXPECT_EQ(Result(RemapFilePages(mapping, PageSize(), 0)), "EINVAL");
  ASSERT_OK_AND_ASSIGN(struct stat after,
                       BackingFstatat(DirFd::kCwd, Path(src, "f")));
  EXPECT_EQ(Ordered(after.st_atim), Ordered(kOldTime));
  EXPECT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
}

TEST(MappingFactsTest, MprotectAndMremapChangeNothing) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped, MapOnADeadMount("vma"));
  ASSERT_OK_AND_ASSIGN(Seen before, Look(mapped.src));
  EXPECT_THAT(
      AsUnprivilegedWriter(
          mapped,
          [](const Mapped &m) -> absl::Status {
            RETURN_IF_ERROR(Mprotect(m.addr, m.length, PROT_READ));
            RETURN_IF_ERROR(Mprotect(m.addr, m.length, PROT_READ | PROT_WRITE));
            ASSIGN_OR_RETURN(void *moved, Mremap(m.addr, m.length, PageSize()));
            return syscalls::munmap(moved, PageSize());
          }),
      IsOkAndHolds("ok"));
  ASSERT_OK_AND_ASSIGN(Seen after, Look(mapped.src));
  ExpectOnlyWhatAMappingMayChange(before, after, /*privileges_kept=*/true);
  EXPECT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
}

TEST(MappingFactsTest, AStoreThenMunmapChangesNothingMore) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped, MapOnADeadMount("munmap"));
  ASSERT_OK_AND_ASSIGN(Seen before, Look(mapped.src));
  EXPECT_THAT(AsUnprivilegedWriter(mapped, Store), IsOkAndHolds("ok"));
  // The child's copy of the mapping went with it; this is the last.
  ASSERT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
  ASSERT_OK_AND_ASSIGN(Seen after, Look(mapped.src));
  ExpectOnlyWhatAMappingMayChange(before, after, /*privileges_kept=*/true);
  EXPECT_THAT(ReadFileToString(Path(mapped.src, "f")),
              IsOkAndHolds(::testing::StartsWith("Sx")));
}

// A store past the end of the file faults (mm/filemap.c:filemap_fault,
// VM_FAULT_SIGBUS): a mapping never changes the size. The kernel makes the
// store here, for a read(2) into the mapping, and says EFAULT where the
// task's own store would get a signal.
TEST(MappingFactsTest, AStorePastTheEndFaults) {
  ASSERT_OK_AND_ASSIGN(Mapped mapped,
                       MapOnADeadMount("past_end", /*map_pages=*/kPages + 1));
  ASSERT_OK_AND_ASSIGN(Seen before, Look(mapped.src));
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDONLY));
  std::span<std::byte> pages =
      SpanOf(static_cast<std::byte *>(mapped.addr), mapped.length);
  size_t size = kPages * PageSize();
  EXPECT_THAT(BackingRead(zero, &pages[size - 1], 1), IsOkAndHolds(1u))
      << "the file's last byte takes one";
  EXPECT_EQ(StatusToErrno(BackingRead(zero, &pages[size], 1).status()), EFAULT);
  ASSERT_OK_AND_ASSIGN(Seen after, Look(mapped.src));
  EXPECT_EQ(after.size, before.size);
  EXPECT_THAT(syscalls::munmap(mapped.addr, mapped.length), IsOk());
}

// The opcodes of the requests that `server` has read since `from`.
std::vector<uint32_t> OpcodesSince(const RawFuse &server, size_t from) {
  std::vector<uint32_t> opcodes;
  for (const DecodedRequest &request : server.Decoded(from)) {
    opcodes.push_back(request.header.opcode);
  }
  return opcodes;
}

// While the mapping lives no FORGET of the file comes, even after
// drop_caches: the backing file holds the FUSE dentry, which
// fs/dcache.c:dentry_lru_isolate does not free, so
// fs/fuse/inode.c:fuse_evict_inode never runs. munmap sends nothing: the
// mapping's file is the backing file (remove_vma's fput). Unmapped, the next
// drop forgets it.
TEST(MappingFactsTest, NoForgetWhileTheMappingLivesAndMunmapSendsNothing) {
  std::string src = Path(TestTmp(), "forget_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(Path(src, "f"), "test-data\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> server,
                       MountMirror("forget_mnt", src));
  size_t length = PageSize();
  ASSERT_OK_AND_ASSIGN(
      void *mapping, server->Serve([&]() -> absl::StatusOr<void *> {
        ASSIGN_OR_RETURN(FileDescriptor fd,
                         syscalls::open(server->In("f"), O_RDWR));
        ASSIGN_OR_RETURN(void *addr,
                         syscalls::mmap(nullptr, length, PROT_READ | PROT_WRITE,
                                        MAP_SHARED, fd, 0));
        RETURN_IF_ERROR(fd.Close());
        RETURN_IF_ERROR(Barrier(*server));
        return addr;
      }));

  size_t mapped = server->LogSize();
  ASSERT_THAT(DropCaches(src), IsOk());
  server->ReadQueued();
  EXPECT_THAT(OpcodesSince(*server, mapped), IsEmpty()) << "mapped: no FORGET";

  size_t unmapped = server->LogSize();
  ASSERT_THAT(server->Serve([&] { return syscalls::munmap(mapping, length); }),
              IsOk());
  server->ReadQueued();
  EXPECT_THAT(OpcodesSince(*server, unmapped), IsEmpty())
      << "munmap sends nothing";

  size_t dropped = server->LogSize();
  ASSERT_THAT(DropCaches(src), IsOk());
  server->ReadQueued();
  EXPECT_THAT(OpcodesSince(*server, dropped),
              ElementsAre(AnyOf(FUSE_FORGET, FUSE_BATCH_FORGET)))
      << "unmapped: the next drop forgets it";
}

}  // namespace
}  // namespace dcfs
