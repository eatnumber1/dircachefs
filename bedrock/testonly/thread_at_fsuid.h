// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_THREAD_AT_FSUID_H_
#define BEDROCK_TESTONLY_THREAD_AT_FSUID_H_

#include <linux/capability.h>
#include <sys/types.h>

#include <thread>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/notification.h"
#include "bedrock/syscalls.h"

namespace bedrock {

// A filesystem uid for a ThreadAtFsuid other than root's. chosen: any uid
// but 0, which takes the filesystem capabilities out of the effective set.
inline constexpr uid_t kThreadFsuid = 1000;

// Whether a ThreadAtFsuid has CAP_FSETID in its effective set.
enum class CapFsetid { kDropped, kRaised };

// A thread of this process whose /proc entry (/proc/<tid>/task/<tid>) shows
// filesystem uid `fsuid`, with CAP_FSETID in its effective set exactly for
// CapFsetid::kRaised. Setting a thread's filesystem uid away from 0 drops the
// filesystem capabilities, CAP_FSETID among them, from its effective set
// (security/commoncap.c:cap_task_fix_setuid (Linux v7.3-rc7)), and with
// kRaised the thread raises CAP_FSETID again from its permitted set: a caller
// other than root that holds it. At fsuid 0 the thread keeps every one, and
// with kDropped takes CAP_FSETID out itself: root without it. It waits until
// this is destroyed.
class ThreadAtFsuid {
 public:
  ThreadAtFsuid(uid_t fsuid, CapFsetid cap_fsetid)
      : thread_([this, fsuid, cap_fsetid] {
          tid_ = syscalls::gettid();
          CHECK_OK(syscalls::setfsuid(fsuid));
          absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
          CHECK_OK(sets.status());
          if (cap_fsetid == CapFsetid::kRaised) {
            sets->effective.Add(CAP_FSETID);
          } else {
            sets->effective.Remove(CAP_FSETID);
          }
          CHECK_OK(syscalls::capset(*sets));
          ready_.Notify();
          done_.WaitForNotification();
        }) {
    ready_.WaitForNotification();
  }
  ThreadAtFsuid(const ThreadAtFsuid &) = delete;
  ThreadAtFsuid &operator=(const ThreadAtFsuid &) = delete;
  ThreadAtFsuid(ThreadAtFsuid &&) = delete;
  ThreadAtFsuid &operator=(ThreadAtFsuid &&) = delete;
  ~ThreadAtFsuid() {
    done_.Notify();
    thread_.join();
  }

  pid_t tid() const { return tid_; }

 private:
  absl::Notification ready_;
  absl::Notification done_;
  pid_t tid_ = 0;
  // Last: it starts in the constructor and uses the members above.
  std::thread thread_;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_THREAD_AT_FSUID_H_
