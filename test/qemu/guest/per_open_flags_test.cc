// SPDX-License-Identifier: MIT
// The open and write flags that change how the backing file does a read or a
// write (O_DIRECT, O_NOATIME, O_SYNC, O_DSYNC, RWF_SYNC, RWF_DSYNC), through
// dcfs and natively, on both of dcfs's I/O paths. The passthrough path is dcfs
// over a directory of the test disk: the kernel opens its own backing file
// with the caller's flags (fs/fuse/passthrough.c:fuse_passthrough_open). The
// declined path is dcfs over an overlayfs over an overlayfs, which the kernel
// refuses passthrough to (stacked_backing_test.cc says why), so dcfs serves
// READ and WRITE itself. Each scenario runs on a directory of the backing and
// on one served by dcfs, and the two answers must be the same; each test also
// states the backing's own answer, so that agreement cannot be two failures
// alike. The audit of every flag is docs/plan/notes/per-open-flags.md.
//
// What is read back is the backing file on the test disk (for the declined
// path, the overlay's upper layer): its page cache residency (mincore(2)), its
// dirty pages (cachestat(2)) and its access time. Kernel citations are Linux
// v7.3-rc7; the guest runs Alpine's 6.18, and these tests are the check that
// it agrees.

#include <fcntl.h>
#include <linux/magic.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/statfs.h>
#include <sys/uio.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

// chosen: one 4 KiB page (PAGE_SHIFT 12, arch/Kconfig:HAVE_PAGE_SIZE_4KB, which
// x86 selects), a multiple of every logical block size the test disks have.
constexpr size_t kPage = 4096;

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

std::string YesNo(bool b) { return b ? "yes" : "no"; }

// A syscall's result as text: the value (yes or no for a bool), or the
// errno's name.
template <typename T>
std::string Outcome(const absl::StatusOr<T> &result) {
  if (!result.ok()) {
    return absl::StrCat("-1 ",
                        ErrnoToErrorName(StatusToErrno(result.status())));
  }
  if constexpr (std::is_same_v<T, bool>) {
    return YesNo(*result);
  } else {
    return absl::StrCat(*result);
  }
}

// A page-aligned buffer holding a recognisable pattern, for O_DIRECT.
using AlignedBuffer = std::unique_ptr<char[], decltype(&std::free)>;

AlignedBuffer MakeAlignedBuffer(size_t size) {
  // chosen: the letters a to z, so that the pattern repeats every 26 bytes.
  constexpr size_t kLetters = 26;
  AlignedBuffer buf(static_cast<char *>(std::aligned_alloc(kPage, size)),
                    &std::free);
  for (size_t i = 0; i < size; ++i) {
    buf[i] = static_cast<char>('a' + (i % kLetters));
  }
  return buf;
}

// The number of pages of `path`'s first `length` bytes that are in its page
// cache: mincore(2) of a mapping that nothing touches, so the check makes no
// page resident itself.
absl::StatusOr<size_t> ResidentPages(std::string_view path, size_t length) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(
      void *map, syscalls::mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0));
  absl::Cleanup unmap = [&] { syscalls::munmap(map, length).IgnoreError(); };
  absl::FixedArray<unsigned char> vec(length / kPage);
  RETURN_IF_ERROR(syscalls::mincore(map, length, vec.data()));
  size_t resident = 0;
  for (unsigned char page : vec) resident += page & 1;
  return resident;
}

// Whether `path` has a dirty page in its page cache (cachestat(2)).
absl::StatusOr<bool> HasDirtyPages(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  struct cachestat_range range = {.off = 0, .len = 0};  // the whole file
  struct cachestat cstat = {};
  RETURN_IF_ERROR(syscalls::cachestat(fd, range, cstat, 0));
  return cstat.nr_dirty > 0;
}

// Where a scenario runs: `dir` is a directory of the backing dcfs serves (or
// of the mount), `real` the same directory on the test disk's filesystem.
struct Where {
  std::string dir;
  std::string real;
};

// O_DIRECT reads and writes of a file created O_DIRECT, aligned and not, and
// how much of the backing file the backing's page cache holds after the
// aligned ones.
absl::StatusOr<std::vector<std::string>> DirectIo(const Where &where) {
  constexpr std::string_view kName = "direct";
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(Path(where.dir, kName),
                                  O_CREAT | O_EXCL | O_RDWR | O_DIRECT, 0600));
  // chosen: a length that is not a whole number of blocks.
  constexpr size_t kUnalignedBytes = 100;
  AlignedBuffer out = MakeAlignedBuffer(2 * kPage);
  AlignedBuffer in = MakeAlignedBuffer(2 * kPage);
  std::memset(in.get(), 0, 2 * kPage);
  std::vector<std::string> steps;
  steps.push_back(
      absl::StrCat("pwrite 8192 at 0: ",
                   Outcome(backing::Pwrite(fd, out.get(), 2 * kPage, 0))));
  steps.push_back(
      absl::StrCat("backing pages cached after the write: ",
                   Outcome(ResidentPages(Path(where.real, kName), 2 * kPage))));
  steps.push_back(
      absl::StrCat("pread 8192 at 0: ",
                   Outcome(backing::Pread(fd, in.get(), 2 * kPage, 0))));
  steps.push_back(
      absl::StrCat("read back equals written: ",
                   YesNo(std::memcmp(in.get(), out.get(), 2 * kPage) == 0)));
  steps.push_back(
      absl::StrCat("backing pages cached after the read: ",
                   Outcome(ResidentPages(Path(where.real, kName), 2 * kPage))));
  steps.push_back(absl::StrCat(
      "pwrite 4096 at 1: ", Outcome(backing::Pwrite(fd, out.get(), kPage, 1))));
  steps.push_back(absl::StrCat(
      "pwrite 100 at 0: ",
      Outcome(backing::Pwrite(fd, out.get(), kUnalignedBytes, 0))));
  steps.push_back(
      absl::StrCat("pread 100 at 0: ",
                   Outcome(backing::Pread(fd, in.get(), kUnalignedBytes, 0))));
  steps.push_back(absl::StrCat(
      "pread 4096 at 1: ", Outcome(backing::Pread(fd, in.get(), kPage, 1))));
  steps.push_back(
      absl::StrCat("pread 4096 at the end: ",
                   Outcome(backing::Pread(fd, in.get(), kPage, 2 * kPage))));
  return steps;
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
                   Outcome(backing::Pwrite(fd, buf.get(), 2 * kPage, 0))));
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl(fd, F_GETFL));
  steps.push_back(
      absl::StrCat("F_SETFL O_DIRECT: ",
                   Outcome(syscalls::fcntl(fd, F_SETFL, flags | O_DIRECT))));
  steps.push_back(absl::StrCat(
      "pread 4096 at 1: ", Outcome(backing::Pread(fd, buf.get(), kPage, 1))));
  steps.push_back(absl::StrCat(
      "pread 4096 at 0: ", Outcome(backing::Pread(fd, buf.get(), kPage, 0))));
  steps.push_back(
      absl::StrCat("F_SETFL without O_DIRECT: ",
                   Outcome(syscalls::fcntl(fd, F_SETFL, flags & ~O_DIRECT))));
  steps.push_back(absl::StrCat(
      "pread 4096 at 1: ", Outcome(backing::Pread(fd, buf.get(), kPage, 1))));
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
    std::string written = Outcome(backing::Pwrite(fd, buf.get(), kPage, 0));
    ASSIGN_OR_RETURN(struct stat st, backing::Fstat(fd));
    return absl::StrCat("pwrite 4096 at 0: ", written, ", size ", st.st_size);
  };
  for (int i = 0; i < 2; ++i) {
    ASSIGN_OR_RETURN(std::string step, write_at_0());
    steps.push_back(std::move(step));
  }
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl(fd, F_GETFL));
  steps.push_back(
      absl::StrCat("F_SETFL without O_APPEND: ",
                   Outcome(syscalls::fcntl(fd, F_SETFL, flags & ~O_APPEND))));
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
      backing::Utimensat(DirFd::Cwd(), Path(where.dir, kName), times, 0));
  auto atime = [&]() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(struct stat st,
                     backing::Fstatat(DirFd::Cwd(), Path(where.real, kName)));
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
                       " read: ", Outcome(backing::Pread(fd, &byte, 1, 0))));
    }
    ASSIGN_OR_RETURN(int64_t after, atime());
    steps.push_back(
        absl::StrCat("access time moved: ", YesNo(after != before)));
  }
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
        c.name, " write: ", Outcome(syscalls::pwritev2(fd, iov, 0, c.rwf)),
        ", dirty: ", Outcome(HasDirtyPages(Path(where.real, name)))));
  }
  return steps;
}

// Mounts an overlayfs of `lower` over a fresh upper layer under `root`, named
// `name`, as stacked_backing_test.cc does, and returns its merged directory.
absl::StatusOr<std::string> Overlay(std::string_view root,
                                    std::string_view name,
                                    std::string_view lower) {
  std::string upper = absl::StrCat(root, "/", name, "_upper");
  std::string work = absl::StrCat(root, "/", name, "_work");
  std::string merged = absl::StrCat(root, "/", name);
  RETURN_IF_ERROR(Mkdir(upper));
  RETURN_IF_ERROR(Mkdir(work));
  RETURN_IF_ERROR(Mkdir(merged));
  std::string options =
      absl::StrCat("lowerdir=", lower, ",upperdir=", upper, ",workdir=", work,
                   ",index=on,nfs_export=on");
  RETURN_IF_ERROR(
      backing::Mount("overlay", merged, "overlay", 0, options.c_str()));
  return merged;
}

enum class IoPath { kPassthrough, kDeclined };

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
    ASSIGN_OR_RETURN(std::unique_ptr<DcfsMount> mount,
                     DcfsMount::Start({.source = source,
                                       .mountpoint = mnt,
                                       .cache_db = absl::StrCat(root, ".db")}));
    return std::unique_ptr<Served>(new Served(
        {.dir = Path(source, "native"), .real = Path(real, "native")},
        {.dir = Path(mnt, "served"), .real = Path(real, "served")},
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
  Served(Where native, Where served, std::unique_ptr<DcfsMount> mount)
      : native_(std::move(native)),
        served_(std::move(served)),
        mount_(std::move(mount)) {}

  Where native_;
  Where served_;
  std::unique_ptr<DcfsMount> mount_;
};

// What libfuse logs for the passthrough registration the kernel refused with
// ELOOP (strerror(ELOOP)), as stacked_backing_test.cc checks.
constexpr std::string_view kRefusal =
    "passthrough_open: Too many levels of symbolic links";

// The tests are TEST_F, one per path, rather than TEST_P over IoPath: gtest's
// TEST_P makes TestBody public, which misc-override-with-different-visibility
// reports.
class PerOpenFlagsTest : public ::testing::Test {
 protected:
  // Runs `scenario` natively and through dcfs on a backing for `path`,
  // expects the same answers, and returns the native ones.
  static absl::StatusOr<std::vector<std::string>> Differential(
      IoPath path, std::string_view name,
      absl::FunctionRef<absl::StatusOr<std::vector<std::string>>(const Where &)>
          scenario) {
    bool declined = path == IoPath::kDeclined;
    ASSIGN_OR_RETURN(
        std::unique_ptr<Served> served,
        Served::Start(absl::StrCat(TestTmp(), "/", name,
                                   declined ? "_declined" : "_passthrough"),
                      path));
    ASSIGN_OR_RETURN(std::vector<std::string> native,
                     scenario(served->native()));
    ASSIGN_OR_RETURN(std::vector<std::string> through_dcfs,
                     scenario(served->served()));
    EXPECT_EQ(through_dcfs, native);
    ASSIGN_OR_RETURN(std::string log, served->Stop());
    // The path is the one the test names.
    EXPECT_EQ(log.find(kRefusal) != std::string::npos, declined) << log;
    return native;
  }

  static bool OnBtrfs() {
    absl::StatusOr<struct statfs> fs = syscalls::statfs(TestTmp());
    return fs.ok() && static_cast<uint32_t>(fs->f_type) == BTRFS_SUPER_MAGIC;
  }

  static void ExpectDirectIoLikeTheBacking(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "direct", DirectIo));
    // Aligned I/O works on all three file systems and leaves no page of the
    // backing file cached. An unaligned offset or length is EINVAL on ext4
    // and xfs (fs/iomap/direct-io.c:iomap_dio_bio_iter checks "(pos |
    // length) & (alignment - 1)"), but btrfs does it as a buffered request
    // (fs/btrfs/direct-io.c:check_direct_IO, then the buffered fallback of
    // btrfs_direct_write and btrfs_direct_read).
    if (OnBtrfs()) {
      EXPECT_THAT(
          native,
          ElementsAre("pwrite 8192 at 0: 8192",
                      "backing pages cached after the write: 0",
                      "pread 8192 at 0: 8192", "read back equals written: yes",
                      "backing pages cached after the read: 0",
                      "pwrite 4096 at 1: 4096", "pwrite 100 at 0: 100",
                      "pread 100 at 0: 100", "pread 4096 at 1: 4096",
                      "pread 4096 at the end: 0"));
    } else {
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
    }
  }

  static void ExpectNoatimeLikeTheBacking(IoPath path) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Differential(path, "noatime", Noatime));
    EXPECT_THAT(native,
                ElementsAre("O_NOATIME read: 1", "access time moved: no",
                            "plain read: 1", "access time moved: yes"));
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

TEST_F(PerOpenFlagsTest, ODirectReadsAndWritesBehaveLikeTheBackingPassthrough) {
  ExpectDirectIoLikeTheBacking(IoPath::kPassthrough);
}

TEST_F(PerOpenFlagsTest, ODirectReadsAndWritesBehaveLikeTheBackingDeclined) {
  ExpectDirectIoLikeTheBacking(IoPath::kDeclined);
}

// Only on the declined path: passthrough keeps the flags its backing file was
// opened with whatever F_SETFL does later (kernel_facts_test.cc,
// ODirectSetflTest).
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

TEST_F(PerOpenFlagsTest, ONoatimeReadsLeaveTheAccessTimePassthrough) {
  ExpectNoatimeLikeTheBacking(IoPath::kPassthrough);
}

TEST_F(PerOpenFlagsTest, ONoatimeReadsLeaveTheAccessTimeDeclined) {
  ExpectNoatimeLikeTheBacking(IoPath::kDeclined);
}

TEST_F(PerOpenFlagsTest, SyncWritesAreWrittenBackBeforeTheyReturnPassthrough) {
  ExpectSyncWritesWrittenBack(IoPath::kPassthrough);
}

TEST_F(PerOpenFlagsTest, SyncWritesAreWrittenBackBeforeTheyReturnDeclined) {
  ExpectSyncWritesWrittenBack(IoPath::kDeclined);
}

}  // namespace
}  // namespace dcfs
