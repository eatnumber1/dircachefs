// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// fork(2) for the ThreadSanitizer build, in place of ThreadSanitizer's own,
// whose child has a second thread when its parent has one. The kernel lets no
// process of two threads into a user namespace (unshare(2)), and a tracer finds
// one thread where the program has one. A file of its own, so that a linker's
// `--wrap=fork` still reaches the calls from syscalls_process.cc. Empty in the
// build's own tools, which --config=tsan builds without the sanitizer.
#if __has_feature(thread_sanitizer)
#include <sanitizer/common_interface_defs.h>
#include <sched.h>

#include <cerrno>
#include <thread>

#include "bedrock/status.h"
#include "bedrock/syscalls.h"

// ThreadSanitizer's own, which the one below hides.
pid_t TsanFork() asm("__interceptor_fork");

// What a program that calls fork(2) gets.
// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name
pid_t ForkOfOneThread() asm("fork");

namespace {

// unshare(2) of CLONE_THREAD does nothing in a process of one thread, and is
// EINVAL in one of more.
bool HasOtherThreads() {
  return bedrock::StatusToErrno(bedrock::syscalls::unshare(CLONE_THREAD)) ==
         EINVAL;
}

}  // namespace

pid_t ForkOfOneThread() {
  pid_t pid = TsanFork();
  // ThreadSanitizer starts its thread in the child if the parent had one alone,
  // and none otherwise.
  if (pid != 0 || !HasOtherThreads()) return pid;
  // What a program calls before it enters a sandbox: ThreadSanitizer ends its
  // thread and joins it, but only once a program has started a thread. Races
  // are found without that thread, which flushes the shadow memory and writes
  // the profile.
  std::thread([] {}).join();
  __sanitizer_sandbox_arguments none = {};
  __sanitizer_sandbox_on_notify(&none);
  // A join returns as the kernel clears the tid, early in the thread's exit,
  // and nothing tells of the rest of it.
  while (HasOtherThreads()) std::this_thread::yield();
  return pid;
}
#endif
