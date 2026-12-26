// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one case of the NFS kernel facts that needs two CPUs: the client's count
// of silly renames, read on the CPU other than the unlink's (the other cases
// are kernel_facts_nfs_test's, whose guest has one: a write to a full server
// reports its error at another call when writeback runs on a second CPU).
#include <fcntl.h>
#include <sched.h>
#include <sys/poll.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// One NFSv4.2 mount of an export of the test's disk, on the stack of the
// whole binary.
class NfsCpusTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    SuiteStatus() = stack.status();
    if (stack.ok()) StackPointer() = *std::move(stack);
  }
  static void TearDownTestSuite() { StackPointer().reset(); }

  void SetUp() override {
    ASSERT_THAT(SuiteStatus(), IsOk());
    ASSERT_THAT(Mkdir(Outside(kExport)), IsOk());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          absl::StrCat("rw,sync,no_subtree_check,",
                                       "no_root_squash,fsid=", kFsid),
                          absl::StrCat("127.0.0.1:", kExport)}),
                IsOk());
  }

  void TearDown() override {
    if (mounted_) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", "-R", std::string(kMount)}),
                  IsOk());
    }
    EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-u",
                          absl::StrCat("127.0.0.1:", kExport)}),
                IsOk());
  }

  // Mounts the export, and returns the mount point as this process sees it.
  absl::StatusOr<std::string> MountExport() {
    RETURN_IF_ERROR(Mkdir(Outside(kMount)));
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(NfsClientVersion::kV42,
                     absl::StrCat("127.0.0.1:", kExport), kMount, ""))));
    mounted_ = true;
    return Outside(kMount);
  }

  // The directory of the export as the server has it.
  static constexpr std::string_view kExport = "/src/cpus";

 private:
  static constexpr int kFsid = 100;
  static constexpr std::string_view kMount = "/nfs/cpus";

  // Suite-wide state, never destroyed: the process ends with the guest.
  static absl::Status &SuiteStatus() {
    static absl::NoDestructor<absl::Status> status(absl::OkStatus());
    return *status;
  }
  static std::unique_ptr<NfsStack> &StackPointer() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }

  bool mounted_ = false;
};

// Pins the calling thread to one CPU.
absl::Status PinToCpu(unsigned cpu) {
  // The first word of the set has the CPUs 0 to 63, a bit each.
  cpu_set_t mask = {{uint64_t{1} << cpu}};
  return syscalls::sched_setaffinity(syscalls::gettid(), mask);
}

// Waits until `fd`, an eventfd, has been written to, and takes its count.
absl::Status WaitForEventfd(const FileDescriptor &fd) {
  std::array<syscalls::PollEntry, 1> events = {
      syscalls::PollEntry{.fd = fd, .events = POLLIN}};
  RETURN_IF_ERROR(syscalls::poll(events, absl::InfiniteDuration()).status());
  return syscalls::eventfd_read(fd).status();
}

// What two threads on two CPUs pass between them: the writer asks the reader
// to read the count once its unlink has returned, and the reader answers
// with it.
struct CountHandoff {
  FileDescriptor asked;
  FileDescriptor answered;
  std::atomic<bool> really_asked = false;
  std::atomic<uint64_t> seen = 0;
};

// The reader: on CPU 1, reads the mount's silly rename count when it is
// asked. Whatever happens to it, the writer is woken: it waits for the answer
// (a count it did not get is the failure that the test then names).
absl::Status ReadTheCountOnCpu1(const std::string &nfs, CountHandoff &handoff) {
  absl::Cleanup wake_the_writer = [&] {
    EXPECT_THAT(syscalls::eventfd_write(handoff.answered, 1), IsOk());
  };
  RETURN_IF_ERROR(PinToCpu(1));
  RETURN_IF_ERROR(WaitForEventfd(handoff.asked));
  RET_CHECK(handoff.really_asked) << "the writer ended without an unlink";
  ASSIGN_OR_RETURN(uint64_t count, SillyRenames(nfs));
  handoff.seen = count;
  return absl::OkStatus();
}

// The writer: on CPU 0, holds a file open and unlinks it, asks the reader for
// the count and waits for it; returns whether it was the count of the unlink.
// If it ends early the reader is woken, to end.
absl::StatusOr<bool> UnlinkOnCpu0(const std::string &nfs,
                                  const std::string &path,
                                  CountHandoff &handoff) {
  absl::Cleanup wake_the_reader = [&] {
    EXPECT_THAT(syscalls::eventfd_write(handoff.asked, 1), IsOk());
  };
  RETURN_IF_ERROR(PinToCpu(0));
  ASSIGN_OR_RETURN(uint64_t before, SillyRenames(nfs));
  ASSIGN_OR_RETURN(FileDescriptor held,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, path, 0));
  handoff.really_asked = true;
  RETURN_IF_ERROR(syscalls::eventfd_write(handoff.asked, 1));
  RETURN_IF_ERROR(WaitForEventfd(handoff.answered));
  return handoff.seen == before + 1;
}

// The count by the time the unlink returns, read on the other CPU: the kernel
// sums the counters of every CPU without a lock
// (fs/nfs/super.c:nfs_show_stats), and the increment of the unlinking CPU is
// made before the syscall returns. The eventfd's hand-off gives the order
// (the writer's write of it follows its unlink, the reader's read of the
// count follows that read), so one round shows it; more rounds would prove
// nothing by their number. The guest of this test has two CPUs.
TEST_F(NfsCpusTest, TheSillyRenameCountIsSeenAtOnceOnAnotherCpu) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport());
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  std::string path = absl::StrCat(dir, "/f");
  ASSERT_THAT(WriteFile(path, "x"), IsOk());
  CountHandoff handoff;
  ASSERT_OK_AND_ASSIGN(handoff.asked, syscalls::eventfd(0));
  ASSERT_OK_AND_ASSIGN(handoff.answered, syscalls::eventfd(0));
  std::future<absl::Status> reader =
      std::async(std::launch::async,
                 [&nfs, &handoff] { return ReadTheCountOnCpu1(nfs, handoff); });
  std::future<absl::StatusOr<bool>> writer = std::async(
      std::launch::async,
      [&nfs, &path, &handoff] { return UnlinkOnCpu0(nfs, path, handoff); });
  absl::StatusOr<bool> was_the_count = writer.get();
  absl::Status reader_status = reader.get();
  // Both statuses are looked at: a failure of one is not the other's to hide.
  EXPECT_THAT(reader_status, IsOk());
  ASSERT_THAT(was_the_count, IsOk());
  ASSERT_THAT(reader_status, IsOk());
  bool exact = *was_the_count;
  LOG(INFO) << "FACT silly.other_cpu.read_is_the_unlinks_count "
            << (exact ? "yes" : "no");
  EXPECT_TRUE(exact);
}

}  // namespace
}  // namespace dcfs
