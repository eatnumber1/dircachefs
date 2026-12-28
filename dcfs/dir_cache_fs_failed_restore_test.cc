// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A credential switch of DirCacheFS that cannot be undone ends the process.

#include <endian.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/exit_status.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/observers.h"
#include "fusewire/session_loop.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;

// Whether directory `dir`'s listing is complete in the cache at the end of
// a start's probe (RecoveryDone), before the start's re-read.
class ListedAtTheProbesEnd final : public ProtocolEvents {
 public:
  explicit ListedAtTheProbesEnd(InodeId dir) : dir_(dir) {}
  void RecoveryDone(Context &ctx) override {
    listed = ChildrenComplete(ctx, dir_).value_or(true);
  }
  std::optional<bool> listed;

 private:
  InodeId dir_;
};

// A switch's restore that cannot put root's credentials back ends the
// process at once ("the calling thread itself is now poison because it's
// running as the wrong user, and must not touch the backing again": russ,
// 2026-12-17), which backing_fault_test checks for its exit status, its log
// line and its static destructors. Here the daemon, serving a MKDIR of a
// caller other than root in a forked child, loses its restore: the child
// exits with kMountExitFailure at once, serving nothing more, and the next
// start, in the test's process, finds the cache as a crash leaves it: the
// clean-shutdown flag unset and the MKDIR's parent dirty, which it recovers.
// Its own target (dir_cache_fs_failed_restore_test).
class FailedRestoreTest : public DirCacheFSTest {
 protected:
  // Without DCFS_FAILED_RESTORE the setfsuid and setfsgid wrappers' counters
  // are optional (kRestoreWrapperScope), so a test that never fires them
  // would pass: these tests run only where they are required.
  void SetUp() override {
#ifndef DCFS_FAILED_RESTORE
    FAIL() << "FailedRestoreTest needs DCFS_FAILED_RESTORE (the local_defines "
              "of //dcfs:dir_cache_fs_failed_restore_test), which makes the "
              "setfsuid and setfsgid counters required; this binary has not "
              "got it";
#else
    DirCacheFSTest::SetUp();
#endif
  }

  // The caller of the request whose restore fails: not root.
  static constexpr uid_t kCallerUid = 1000;
  static constexpr gid_t kCallerGid = 1000;

  // Runs the daemon in a forked child, which serves a MKDIR by kCallerUid and
  // kCallerGid whose restore `fail_restore` arms to fail, and must exit with
  // kMountExitFailure inside it. Then this process plays the next start over
  // the same cache.
  void RunUntilItExitsThenRestart(absl::FunctionRef<void()> fail_restore) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("pub"), 0777), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("pub"), 0777, 0), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      Serve(fail_restore);
      // Not reached: the restore's failure ended the process.
      syscalls::_exit(kServedOn);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
    ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status;
    EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure);
    RestartOverTheDeadCache();
  }

 private:
  // The exit status of a child that went on serving.
  static constexpr int kServedOn = 42;

  // The exit status of a child whose restore failed but whose flush found no
  // log line saying so: not kMountExitFailure, so the parent can tell the
  // exit it expects from any other (an ASan report exits 1).
  static constexpr int kNoRestoreLogLine = 44;

  // Sees the log line that says why the process ends, and ends the process
  // with kNoRestoreLogLine at the flush that follows if it never came.
  class RestoreLogSeen final : public absl::LogSink {
   public:
    RestoreLogSeen() { absl::AddLogSink(this); }
    RestoreLogSeen(const RestoreLogSeen &) = delete;
    RestoreLogSeen &operator=(const RestoreLogSeen &) = delete;
    RestoreLogSeen(RestoreLogSeen &&) = delete;
    RestoreLogSeen &operator=(RestoreLogSeen &&) = delete;
    ~RestoreLogSeen() override { absl::RemoveLogSink(this); }
    void Send(const absl::LogEntry &entry) override {
      if (absl::StrContains(entry.text_message(),
                            "cannot restore root's filesystem credentials")) {
        seen_ = true;
      }
    }
    void Flush() override {
      if (!seen_) syscalls::_exit(kNoRestoreLogLine);
    }

   private:
    bool seen_ = false;
  };

  void Serve(absl::FunctionRef<void()> fail_restore) {
    RestoreLogSeen log_seen;
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId pub, Id("pub"));
    ASSERT_THAT(List(pub, false), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
    QueueRequest(FUSE_MKDIR, static_cast<uint64_t>(pub), MkdirBody("d"),
                 kCallerUid, kCallerGid);
    QueueDeviceGone();
    SessionLoop &loop = LoopFor(se_);
    fail_restore();
    loop.Run().IgnoreError();
  }

  // This process as the next start over the cache the child left.
  void RestartOverTheDeadCache() {
    ASSERT_NO_FATAL_FAILURE(OpenCache());
    ASSERT_OK_AND_ASSIGN(LookupResult pub,
                         CachedLookup(ctx_, kRootInode, "pub"));
    ASSERT_EQ(pub.kind, LookupResult::Kind::kFound);
    EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
    EXPECT_THAT(Dirty(), Contains(pub.id));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));

    // The next start recovers it: pub's listing is forgotten (at the
    // probe's end), and read again at once, from the backing (Startup's
    // re-read).
    ListedAtTheProbesEnd at_probe(pub.id);
    observers_->Add(&at_probe);
    ASSERT_THAT(Restart("boot"), IsOk());
    observers_->Remove(&at_probe);
    EXPECT_THAT(at_probe.listed, ::testing::Optional(false));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));
  }
};

// setgroups ENOMEM: the kernel could not allocate the list. The mkdirat's
// switch is the first setgroups, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetgroupsRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart(
      [] { Setgroups() = {.fail_at = 2, .err = ENOMEM}; });
}

// setfsuid(0) does not take; the thread stays at the caller's fsuid. The
// mkdirat's switch is the first setfsuid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsuidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsuid() = {.fail_at = 2, .err = EPERM}; });
}

// setfsgid(0) does not take; the thread stays at the caller's fsgid. The
// mkdirat's switch is the first setfsgid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsgidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsgid() = {.fail_at = 2, .err = EPERM}; });
}

}  // namespace
}  // namespace dcfs
