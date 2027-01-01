// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs serves a backing the kernel refuses FUSE passthrough for with its own
// read, write and fallocate (docs/design.md, "The stack depth dcfs
// declares"). An overlayfs over the test disk (depth 1) gets passthrough; over
// an overlayfs over an overlayfs dcfs declares 2, which the kernel does not
// take: the first backing open fails with EPERM and dcfs asks no more; an
// overlayfs hiding its own lower one makes dcfs declare 1 and the kernel
// refuse each file with ELOOP (fs/fuse/backing.c:fuse_backing_open, Linux
// v7.3-rc7). Each scenario runs on files of the backing and of dcfs, and the
// answers must be the same; dcfs logs once whether, and why, passthrough was
// refused.
#include <fcntl.h>
#include <linux/falloc.h>
#include <sys/mman.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::Not;

// The same operations on the file `path`, and what each one answered: a
// write, a fallocate that extends the file, a punched hole, a truncate and
// reads of the result.
absl::StatusOr<std::string> Exercise(const std::string &path) {
  // chosen: the first write, which the read back below compares with.
  constexpr std::string_view kHello = "hello world";
  // chosen: two 4 KiB pages (PAGE_SHIFT 12, arch/Kconfig:1357-1359, Linux
  // v6.18). The tail starts two bytes before the boundary at kTwoPages, so it
  // crosses it.
  constexpr off_t kTwoPages = 8192;
  constexpr off_t kTailOffset = kTwoPages - 2;
  constexpr std::string_view kTail = "tail";
  // The size after the tail: a longer file has bytes past it to read back.
  constexpr size_t kTailEnd = kTailOffset + kTail.size();
  // chosen: a hole of three bytes at offset 1, inside the extension.
  constexpr off_t kHoleBytes = 3;
  // chosen: past the tail's end (kTailEnd), so the truncate grows the file.
  constexpr off_t kGrownBytes = 9000;
  // chosen: the mode asked for; umask(2) under 022 leaves it as it is.
  constexpr mode_t kFileMode = 0644;
  std::string out;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC, kFileMode));
  absl::StrAppend(
      &out, "write=",
      ErrnoToErrorName(StatusToErrno(
          BackingPwrite(fd, kHello.data(), kHello.size(), 0).status())));
  absl::StrAppend(
      &out, " fallocate=",
      ErrnoToErrorName(StatusToErrno(BackingFallocate(fd, 0, 0, kTwoPages))));
  absl::StrAppend(
      &out, " punch=",
      ErrnoToErrorName(StatusToErrno(BackingFallocate(
          fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 1, kHoleBytes))));
  absl::StrAppend(&out, " append=",
                  ErrnoToErrorName(StatusToErrno(
                      BackingPwrite(fd, kTail.data(), kTail.size(), kTailOffset)
                          .status())));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  absl::StrAppendFormat(&out, " size=%d", st.st_size);
  RETURN_IF_ERROR(BackingFtruncate(fd, kGrownBytes));
  ASSIGN_OR_RETURN(st, BackingFstat(fd));
  absl::StrAppendFormat(&out, " truncated=%d", st.st_size);
  RETURN_IF_ERROR(BackingFsync(fd));
  fd = FileDescriptor();
  ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
  absl::StrAppendFormat(
      &out, " read=%d,%s", contents.size(),
      absl::StrCat(contents.substr(0, kHello.size()), "|",
                   contents.substr(kTailOffset, kTail.size()), "|",
                   contents.size() > kTailEnd
                       ? contents.substr(kTailEnd, 1) + "..."
                       : ""));
  return out;
}

class StackedBackingTest : public ::testing::Test {
 protected:
  // Layers on the test disk: depth 1 is an overlayfs over a directory of it,
  // depth 2 an overlayfs over that overlayfs. `name` names the test's own
  // directory for them.
  static absl::StatusOr<std::string> Stack(std::string_view name, int depth) {
    const std::string root = absl::StrCat(TestTmp(), "/stack_", name);
    RETURN_IF_ERROR(Mkdir(root));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(root, "/base")));
    ASSIGN_OR_RETURN(std::string top,
                     Overlay(root, "one", absl::StrCat(root, "/base")));
    if (depth == 2) {
      ASSIGN_OR_RETURN(top, Overlay(root, "two", top));
    }
    return top;
  }

  // An overlayfs over the test disk, and a second one over it mounted on the
  // first one's own merged directory, which it hides; returns that directory.
  static absl::StatusOr<std::string> OverItsOwnLower() {
    std::string root = absl::StrCat(TestTmp(), "/stack_hidden");
    RETURN_IF_ERROR(Mkdir(root));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(root, "/base")));
    ASSIGN_OR_RETURN(std::string one,
                     Overlay(root, "one", absl::StrCat(root, "/base")));
    std::string upper = absl::StrCat(root, "/two_upper");
    std::string work = absl::StrCat(root, "/two_work");
    RETURN_IF_ERROR(Mkdir(upper));
    RETURN_IF_ERROR(Mkdir(work));
    std::string options =
        absl::StrCat("lowerdir=", one, ",upperdir=", upper, ",workdir=", work,
                     ",index=on,nfs_export=on");
    RETURN_IF_ERROR(
        BackingMount("overlay", one, "overlay", 0, options.c_str()));
    return one;
  }

  // Runs Exercise() on kFiles distinct files in the directory `top` of the
  // backing and in dcfs's, and returns the daemon's log.
  static absl::StatusOr<std::string> Differential(std::string_view name,
                                                  const std::string &top) {
    // chosen: more than one, so a refusal logged per file shows up as more
    // than one line.
    constexpr int kFiles = 3;
    RETURN_IF_ERROR(Mkdir(absl::StrCat(top, "/native")));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(top, "/served")));
    const std::string mnt = absl::StrCat(TestTmp(), "/mnt_", name);
    RETURN_IF_ERROR(Mkdir(mnt));
    ASSIGN_OR_RETURN(
        std::unique_ptr<DaemonMount> mount,
        StartDcfsMount(
            {.source = top,
             .mountpoint = mnt,
             .cache_db = absl::StrCat(TestTmp(), "/cache_", name, ".db"),
             // INFO and up, the INIT line and the passthrough lines included.
             .flags = {"stderrthreshold=0"}}));
    for (int i = 0; i < kFiles; ++i) {
      std::string file = absl::StrCat("file_", i);
      ASSIGN_OR_RETURN(std::string native,
                       Exercise(absl::StrCat(top, "/native/", file)));
      ASSIGN_OR_RETURN(std::string served,
                       Exercise(absl::StrCat(mnt, "/served/", file)));
      ExpectSameAsBacking(native, served);
      EXPECT_THAT(native, HasSubstr("write=OK")) << "the reference must work";
    }
    ASSIGN_OR_RETURN(std::string log, mount->Log());
    RETURN_IF_ERROR(mount->Unmount());
    return log;
  }
};

// How many times `needle` occurs in `text`.
int Occurrences(std::string_view text, std::string_view needle) {
  int count = 0;
  for (size_t at = text.find(needle); at != std::string_view::npos;
       at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

TEST_F(StackedBackingTest, AnOverlayOverAnOverlayIsServedByDcfsItself) {
  ASSERT_OK_AND_ASSIGN(std::string top, Stack("two", 2));
  ASSERT_OK_AND_ASSIGN(std::string log, Differential("two", top));
  EXPECT_EQ(Occurrences(log, kPassthroughOff), 1)
      << "dcfs declared depth 2, which the kernel does not take; dcfs says so "
         "once and stops asking\n"
      << log;
  // No assertion on the INIT line's wording: the INIT reply only declares
  // FUSE_PASSTHROUGH and the depth; that the kernel takes no backing file at
  // that depth is learned at the first registration, which is the one
  // kPassthroughOff line counted above.
  EXPECT_THAT(log, Not(HasSubstr(kLibfuseRefusal)));
  EXPECT_THAT(log, Not(HasSubstr(kTooDeep)));
}

TEST_F(StackedBackingTest, AHiddenLayerIsRefusedPerFileAndServedByDcfs) {
  ASSERT_OK_AND_ASSIGN(std::string top, OverItsOwnLower());
  ASSERT_OK_AND_ASSIGN(std::string log, Differential("hidden", top));
  EXPECT_EQ(Occurrences(log, kTooDeep), 1)
      << "ELOOP refuses each file; dcfs says so once\n"
      << log;
  EXPECT_THAT(log, Not(HasSubstr(kLibfuseRefusal)));
  EXPECT_THAT(log, Not(HasSubstr(kPassthroughOff)));
}

TEST_F(StackedBackingTest, AnOverlayOverTheDiskGetsPassthrough) {
  ASSERT_OK_AND_ASSIGN(std::string top, Stack("one", 1));
  ASSERT_OK_AND_ASSIGN(std::string log, Differential("one", top));
  EXPECT_THAT(log, Not(HasSubstr(kLibfuseRefusal)));
  EXPECT_THAT(log, Not(HasSubstr(kPassthroughOff)));
  EXPECT_THAT(log, Not(HasSubstr(kTooDeep)));
}

// What the daemon was asked and what it asked of the backing, so far.
struct Transfers {
  int64_t requests = 0;
  int64_t calls = 0;
  int64_t bytes = 0;
};

// The transfers of `op`, "READ" or "WRITE", and of the calls that serve it,
// "read" or "write" (dcfs/testonly/io_counts.h).
absl::StatusOr<Transfers> TransfersOf(const DaemonCounters &daemon,
                                      std::string_view op,
                                      std::string_view call) {
  Transfers now;
  ASSIGN_OR_RETURN(now.requests, Counter(daemon, absl::StrCat("request.", op)));
  if (!kDaemonCounts) return now;
  ASSIGN_OR_RETURN(
      now.calls, Counter(daemon, absl::StrCat("io.backing.", call, "_calls")));
  ASSIGN_OR_RETURN(
      now.bytes, Counter(daemon, absl::StrCat("io.backing.", call, "_bytes")));
  return now;
}

// A megabyte written and read again, by the page cache and past it: dcfs makes
// one call on the backing for each request, and moves each byte once. How many
// requests the kernel makes of a megabyte is its own affair. A sanitizer build
// holds the bytes only.
TEST_F(StackedBackingTest, EachReadAndWriteIsOneCallOnTheBacking) {
  constexpr size_t kBytes = 1 << 20;
  ASSERT_OK_AND_ASSIGN(std::string top, Stack("calls", 2));
  std::string mnt = absl::StrCat(TestTmp(), "/mnt_calls");
  std::string counters = absl::StrCat(TestTmp(), "/counters_calls");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = top,
                      .mountpoint = mnt,
                      .cache_db = absl::StrCat(TestTmp(), "/cache_calls.db")}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  DaemonCounters daemon = {.counters = counters, .mount = mnt, .pid = pid};
  AlignedBuffer buffer = MakeAlignedBuffer(kBytes);
  std::string expected(buffer.get(), kBytes);

  for (int flags : {0, O_DIRECT}) {
    SCOPED_TRACE(flags);
    std::string file = Path(mnt, absl::StrCat("file", flags));
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor fd,
          syscalls::open(file, O_WRONLY | O_CREAT | flags, 0600));
      ASSERT_OK_AND_ASSIGN(Transfers before,
                           TransfersOf(daemon, "WRITE", "write"));
      EXPECT_THAT(BackingPwrite(fd, buffer.get(), kBytes, 0),
                  IsOkAndHolds(kBytes));
      ASSERT_OK_AND_ASSIGN(Transfers after,
                           TransfersOf(daemon, "WRITE", "write"));
      EXPECT_GT(after.requests, before.requests) << "the kernel wrote itself";
      if (kDaemonCounts) {
        EXPECT_EQ(after.calls - before.calls, after.requests - before.requests);
        EXPECT_EQ(after.bytes - before.bytes, kBytes);
      }
    }
    // An open drops the pages that the write left in the page cache.
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(file, O_RDONLY | flags, 0));
    ASSERT_OK_AND_ASSIGN(Transfers before, TransfersOf(daemon, "READ", "read"));
    std::ranges::fill(SpanOf(buffer.get(), kBytes), '\0');
    EXPECT_THAT(BackingPread(fd, buffer.get(), kBytes, 0),
                IsOkAndHolds(kBytes));
    ASSERT_OK_AND_ASSIGN(Transfers after, TransfersOf(daemon, "READ", "read"));
    EXPECT_GT(after.requests, before.requests) << "the kernel read itself";
    if (kDaemonCounts) {
      EXPECT_EQ(after.calls - before.calls, after.requests - before.requests);
      EXPECT_EQ(after.bytes - before.bytes, kBytes);
    }
    EXPECT_TRUE(std::string_view(buffer.get(), kBytes) == expected)
        << "the bytes read are not the ones written";
  }
  EXPECT_THAT(mount->Unmount(), IsOk());
}

// The backing directory is below the overlayfs's root: dcfs finds the
// overlayfs by the mount its directory is on, not by its mount point.
TEST_F(StackedBackingTest, ADirectoryInsideAnOverlayGetsPassthrough) {
  ASSERT_OK_AND_ASSIGN(std::string top, Stack("inside", 1));
  std::string inside = absl::StrCat(top, "/inside");
  ASSERT_THAT(Mkdir(inside), absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, Differential("inside", inside));
  EXPECT_THAT(log, Not(HasSubstr(kLibfuseRefusal)));
  EXPECT_THAT(log, Not(HasSubstr(kPassthroughOff)));
  EXPECT_THAT(log, Not(HasSubstr(kTooDeep)));
}

// The free pages of the small filesystem of the tests below, the size of each
// write they make, and the most the filesystem holds.
constexpr size_t kFreePages = 4;
constexpr size_t kWrittenPages = 8;
constexpr size_t kSmallBytes = 1 << 20;

// dcfs over an overlayfs over an overlayfs, so without passthrough, on a tmpfs
// with kFreePages of room.
class FullBackingTest : public StackedBackingTest {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(root_), IsOk());
    ASSERT_THAT(BackingMount("tmpfs", root_, "tmpfs", 0,
                             absl::StrCat("size=", kSmallBytes).c_str()),
                IsOk());
    ASSERT_THAT(Mkdir(Path(root_, "base")), IsOk());
    ASSERT_OK_AND_ASSIGN(top_, Overlay(root_, "one", Path(root_, "base")));
    ASSERT_OK_AND_ASSIGN(top_, Overlay(root_, "two", top_));
    ASSERT_THAT(Mkdir(mnt_), IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = top_,
                                .mountpoint = mnt_,
                                .cache_db = absl::StrCat(root_, ".db")}));
    // Beside the tree that dcfs serves.
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor filler,
        syscalls::open(Path(root_, "filler"), O_RDWR | O_CREAT, 0600));
    ASSERT_THAT(
        BackingFallocate(filler, 0, 0, kSmallBytes - (kFreePages * kPage)),
        IsOk());
  }
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  // Of the test's own name.
  std::string root_ =
      Path(TestTmp(),
           ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::string mnt_ = absl::StrCat(root_, "_mnt");
  std::string top_;
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// A page, then more than there is room for, then the rest of that: what each
// write(2) returned, and what the file has. Leaves the room as it was.
absl::StatusOr<std::string> WritesPastTheRoom(const std::string &path,
                                              int flags) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDWR | O_CREAT | flags, 0600));
  std::string first(kPage, 'a');
  std::string more(kWrittenPages * kPage, 'b');
  std::string out = absl::StrCat(
      "first ", Outcome(BackingWrite(fd, first.data(), first.size())));
  absl::StatusOr<size_t> written = BackingWrite(fd, more.data(), more.size());
  std::string_view rest(more);
  rest.remove_prefix(written.ok() ? *written : 0);
  absl::StrAppend(&out, ", more ", Outcome(written), ", rest ",
                  Outcome(BackingWrite(fd, rest.data(), rest.size())));
  ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
  absl::StrAppend(&out, ", holds ", contents.size(), ", as written ",
                  YesNo((first + more).starts_with(contents)));
  RETURN_IF_ERROR(BackingFtruncate(fd, 0));
  return out;
}

// The bytes of a short write are in the file: a program that is told of an
// error instead writes them again, and an appending one has them twice (row
// F3101). A direct write too, of which the kernel would say EIO had dcfs taken
// FUSE_ASYNC_DIO (fs/fuse/file.c:fuse_get_res_by_io, Linux v6.18).
// Read, not pinned: it is why dcfs refuses the flag.
TEST_F(FullBackingTest, AWriteThatFillsTheBackingIsShortAsNatively) {
  constexpr std::string_view kShort =
      "first 4096, more 12288, rest -1 ENOSPC, holds 16384, as written yes";
  for (int flags : {0, O_APPEND, O_DIRECT}) {
    SCOPED_TRACE(flags);
    EXPECT_THAT(
        WritesPastTheRoom(Path(top_, absl::StrCat("native", flags)), flags),
        IsOkAndHolds(kShort));
    EXPECT_THAT(
        WritesPastTheRoom(Path(mnt_, absl::StrCat("served", flags)), flags),
        IsOkAndHolds(kShort));
  }
}

// The kernel writes a mapping's pages back with WRITEs of its own, and looks at
// their error alone, not at their count (fs/fuse/file.c:fuse_writepage_end,
// Linux v7.3-rc7): one that fits in part must be an error, or msync(2) says the
// data is there.
TEST_F(FullBackingTest, AMappingsWritebackThatFillsTheBackingIsAnError) {
  constexpr size_t kBytes = kWrittenPages * kPage;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(Path(mnt_, "mapped"), O_RDWR | O_CREAT, 0600));
  ASSERT_THAT(BackingFtruncate(fd, kBytes), IsOk());
  ASSERT_OK_AND_ASSIGN(void *absl_nonnull pages,
                       syscalls::mmap(nullptr, kBytes, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, fd, 0));
  std::ranges::fill(SpanOf(static_cast<char *absl_nonnull>(pages), kBytes),
                    'm');
  EXPECT_EQ(Outcome(syscalls::msync(pages, kBytes, MS_SYNC)), "-1 ENOSPC");
  EXPECT_THAT(syscalls::munmap(pages, kBytes), IsOk());
}

// Without an msync(2) a close is all that tells a program that its stores were
// lost, and the kernel tells one close alone, the first of any open of the file
// that has a FLUSH (fs/fuse/file.c:fuse_flush, Linux v6.18 and v7.3). A
// reader's must not be that one: natively it gives 0. (The writer has its
// SIGBUS at the store there, which the kernel does not give it here.)
// No proof tried: the kernel decides which close is told. That the reply to a
// reader's open asks for no FLUSH is proved (//tools/parser_proof, open_first).
TEST_F(FullBackingTest, AReadersCloseTakesNoWritersError) {
  constexpr size_t kBytes = kWrittenPages * kPage;
  std::string path = Path(mnt_, "read");
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(path, O_RDWR | O_CREAT, 0600));
  ASSERT_THAT(BackingFtruncate(writer, kBytes), IsOk());
  ASSERT_OK_AND_ASSIGN(void *absl_nonnull pages,
                       syscalls::mmap(nullptr, kBytes, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, writer, 0));
  std::ranges::fill(SpanOf(static_cast<char *absl_nonnull>(pages), kBytes),
                    'm');
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
  EXPECT_EQ(Outcome(reader.Close()), "0");
  EXPECT_EQ(Outcome(writer.Close()), "-1 ENOSPC");
  EXPECT_THAT(syscalls::munmap(pages, kBytes), IsOk());
}

}  // namespace
}  // namespace dcfs
