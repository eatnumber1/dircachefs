// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests the guest trace faults need (test/qemu/BUILD.bazel,
// TRACE_DAEMON_FAULTS), run on a traced daemon with one fault, whose trace
// validation must reject the trace of the kind it breaks, and on the
// unfaulted one, whose traces must all be valid: nodeids looked up and
// forgotten, a writable open of an immutable file that dcfs must refuse, an
// entry replied again. The steps pass with or without a fault.
#include <fcntl.h>
#include <linux/fs.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";
// The checking daemon's counters (dcfs/testonly/cost_counter.h).
constexpr std::string_view kCounters = "/tmp/trace_fault_counters";

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

absl::Status SetFlags(const FileDescriptor &fd, int flags) {
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

// d, f and g are nodeids 2, 3 and 4. Waiting until the daemon holds no
// lookup puts every FORGET before the next lookup of f (the kernel may serve
// a request before queued forgets: fs/fuse/dev.c:fuse_dev_do_read). The
// caches are dropped twice, as idle_test does: why twice frees every unused
// dentry here, and the one case it rests on this guest for, is in
// formal/README.md:the-traces (the guests' negative controls).
TEST(TraceFaultDriverTest, LookupsForgetsARefusedOpenAndAnEntryAgain) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(CountInto(std::string(kCounters)), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = src,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = "/cache/dcfs.db"}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  ASSERT_THAT(Mkdir(Mnt("d")), IsOk());
  ASSERT_THAT(WriteFile(Mnt("d/f"), "f\n"), IsOk());
  {
    // chosen: the mode of a file anyone may read.
    constexpr mode_t kMode = 0644;
    ASSERT_OK_AND_ASSIGN(FileDescriptor read_write,
                         syscalls::open(Mnt("d/g"), O_RDWR | O_CREAT, kMode));
    ASSERT_THAT(SetFlags(read_write, FS_IMMUTABLE_FL), IsOk());
    // EPERM from the backing on an unfaulted daemon; under the recheck_blind
    // fault (dcfs/testonly/fault_trace_recheck_blind.cc), the daemon replies
    // with an O_RDONLY backing fd and the kernel rejects the O_WRONLY
    // passthrough open with EIO. Any other outcome fails the driver.
    absl::Status opened = syscalls::open(Mnt("d/g"), O_WRONLY).status();
    int err = StatusToErrno(opened);
    EXPECT_TRUE(err == EPERM || err == EIO) << opened;
    ASSERT_THAT(SetFlags(read_write, 0), IsOk());
  }
  ASSERT_THAT(DropCachesQuiesced(src), IsOk());
  ASSERT_THAT(
      RunCommand({"/test/data/testutil", "waitcount", std::string(kCounters),
                  "lookup_nodes==0", "--", absl::StrCat(daemon)}),
      IsOk());
  ASSERT_THAT(syscalls::stat(Mnt("d/f")), IsOk());
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
