// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel does with a write to a virtio-blk disk when the allocations
// of its virtqueue fail, pinned: the write completes, with its data intact.
// This is the fact behind the KERNEL-ADVISORY rule of
// test/qemu/guest/kernel_oops.cc, which does not fail a guest test for the
// warn_alloc report of a failed atomic allocation: the allocation that the
// virtio ring makes for a request's indirect descriptor table can fail, and
// the driver copes.
//
// Citations are path:function in Linux v7.3-rc7, the same in v6.12:
// - drivers/virtio/virtio_ring.c:virtqueue_add_split calls
//   alloc_indirect_split, which is a kmalloc of the request's table with the
//   caller's gfp; when it returns NULL the request is added with direct
//   descriptors (indirect is false), one for each segment of it.
// - drivers/block/virtio_blk.c:virtblk_add_req passes GFP_ATOMIC; a request
//   that the ring has not enough free descriptors for, now that it is direct,
//   fails with -ENOSPC, which virtio_queue_rq turns into a requeue
//   (BLK_STS_DEV_RESOURCE) that the completion of an earlier request runs
//   again. Nothing fails the request.
// - mm/failslab.c:should_failslab fails a kmalloc by the fault attribute of
//   /sys/kernel/debug/failslab (FAILSLAB, FAULT_INJECTION_DEBUG_FS; the need
//   fail_alloc). By default (ignore-gfp-wait) it fails only the allocations
//   that cannot reclaim, GFP_ATOMIC among them.
//
// Why the injection is broad: failslab cannot be pointed at one call site. Its
// filters are the task (task-filter and /proc/PID/make-it-fail, which a
// request submitted from a worker thread escapes) and the cache (cache-filter,
// which the table shares with every other kmalloc of its size). So for the
// length of the writes every allocation that cannot reclaim fails, probability
// 100 and interval 1 (no random rate), and the test requires that some did
// (the attribute's `times` counts down by one for each) and that the data
// reads back intact. The virtio ring's table is one of them: every request has
// a header, a status and at least a data segment, so every request tries one.
// The rest the kernel copes with as it must for any allocation that cannot
// reclaim. Nothing here waits for a time.

#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/aligned_buffer.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Gt;

constexpr std::string_view kDebugfs = "/sys/kernel/debug";
constexpr std::string_view kFailslab = "/sys/kernel/debug/failslab";
// chosen: far more failures than the writes below can use, so that the count
// never reaches 0 and stops the injection before they are done.
constexpr int64_t kBudget = 1000000;
// chosen: 4 MiB, a thousand pages and so several requests at the disk's
// segment limit; a multiple of every block size the disk has.
constexpr size_t kBytes = size_t{4} << 20;

// The attribute of failslab: `name`'s value as the kernel prints it.
absl::StatusOr<int64_t> Control(std::string_view name) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat(kFailslab, "/", name)));
  int64_t value = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &value)) {
    return absl::InternalError(absl::StrCat(name, " is not a number: ", text));
  }
  return value;
}

absl::Status SetControl(std::string_view name, std::string_view value) {
  return WriteStringToFile(absl::StrCat(kFailslab, "/", name),
                           absl::StrCat(value, "\n"));
}

// Failslab failing every allocation that cannot reclaim, from construction to
// destruction; at most kBudget of them.
class Injection {
 public:
  static absl::StatusOr<Injection> Start() {
    absl::Status mounted =
        BackingMount("debugfs", kDebugfs, "debugfs", 0, nullptr);
    if (!mounted.ok() && StatusToErrno(mounted) != EBUSY) return mounted;
    RETURN_IF_ERROR(SetControl("verbose", "0"));
    RETURN_IF_ERROR(SetControl("ignore-gfp-wait", "Y"));
    RETURN_IF_ERROR(SetControl("task-filter", "N"));
    RETURN_IF_ERROR(SetControl("interval", "1"));
    RETURN_IF_ERROR(SetControl("times", absl::StrCat(kBudget)));
    RETURN_IF_ERROR(SetControl("probability", "100"));
    return Injection();
  }

  Injection(Injection &&other) : on_(std::exchange(other.on_, false)) {}
  Injection(const Injection &) = delete;
  Injection &operator=(const Injection &) = delete;
  Injection &operator=(Injection &&) = delete;
  ~Injection() {
    if (on_) (void)Stop();
  }

  // Ends the injection; the failures it made.
  absl::StatusOr<int64_t> Stop() {
    on_ = false;
    RETURN_IF_ERROR(SetControl("probability", "0"));
    ASSIGN_OR_RETURN(int64_t left, Control("times"));
    return kBudget - left;
  }

 private:
  Injection() = default;
  bool on_ = true;
};

// Writes `kBytes` of `data` to `path` and makes them durable: with `flags` on
// the open, which for O_DIRECT puts the request in the writer's own context.
absl::Status WriteDurably(const std::string &path, int flags,
                          std::string_view data) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | flags, 0644));
  size_t done = 0;
  std::string_view rest = data.substr(0, kBytes);
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(size_t n, BackingPwrite(fd, rest.data(), rest.size(),
                                             static_cast<off_t>(done)));
    done += n;
    rest.remove_prefix(n);
  }
  return BackingFsync(fd);
}

// The file's bytes, read with O_DIRECT so that they come from the disk.
absl::StatusOr<AlignedBuffer> ReadFromDisk(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECT));
  AlignedBuffer buf = MakeAlignedBuffer(kBytes);
  std::span<char> bytes = SpanOf(buf.get(), kBytes);
  size_t done = 0;
  while (done < kBytes) {
    ASSIGN_OR_RETURN(size_t n, BackingPread(fd, &bytes[done], kBytes - done,
                                            static_cast<off_t>(done)));
    if (n == 0) return absl::DataLossError(absl::StrCat(path, " is short"));
    done += n;
  }
  return buf;
}

// The fact: writes to the virtio-blk disk, one that waits for the device in
// the writer's context (O_DIRECT) and one that the page cache writes back, are
// durable and intact while the virtio ring's allocations fail.
TEST(FailslabFactsTest, AWriteToTheDiskCompletesIntactWhileAllocationsFail) {
  std::string direct = absl::StrCat(TestTmp(), "/direct");
  std::string buffered = absl::StrCat(TestTmp(), "/buffered");
  AlignedBuffer pattern = MakeAlignedBuffer(kBytes);
  // The buffered file's bytes differ from the direct one's by a shift, so that
  // one file's content cannot stand in for the other's.
  AlignedBuffer shifted = MakeAlignedBuffer(kBytes + 1);

  ASSERT_OK_AND_ASSIGN(Injection injection, Injection::Start());
  std::span<char> pattern_bytes = SpanOf(pattern.get(), kBytes);
  std::span<char> shifted_bytes = SpanOf(shifted.get(), kBytes + 1).subspan(1);
  ASSERT_THAT(WriteDurably(
                  direct, O_DIRECT,
                  std::string_view(pattern_bytes.begin(), pattern_bytes.end())),
              IsOk());
  ASSERT_THAT(WriteDurably(
                  buffered, 0,
                  std::string_view(shifted_bytes.begin(), shifted_bytes.end())),
              IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t failures, injection.Stop());

  // The injection reached the kernel's allocations (the table of a request is
  // one), or the data below proves nothing.
  EXPECT_THAT(failures, Gt(0));

  ASSERT_THAT(DropCaches(TestTmp()), IsOk());
  ASSERT_OK_AND_ASSIGN(AlignedBuffer direct_back, ReadFromDisk(direct));
  EXPECT_TRUE(
      std::ranges::equal(SpanOf(direct_back.get(), kBytes), pattern_bytes));
  ASSERT_OK_AND_ASSIGN(AlignedBuffer buffered_back, ReadFromDisk(buffered));
  EXPECT_TRUE(
      std::ranges::equal(SpanOf(buffered_back.get(), kBytes), shifted_bytes));
}

}  // namespace
}  // namespace dcfs
