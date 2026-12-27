// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_CONTEXT_SWITCHES_H_
#define BEDROCK_CONTEXT_SWITCHES_H_

#include <sys/types.h>

#include <cstddef>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock {

// perf_event_open(2) of thread `tid`: an event at each switch of it off its
// CPU, any CPU, sampled each time into the buffer that is mapped from the
// descriptor. The event counts from this call on.
absl::StatusOr<FileDescriptor> PerfEventOpenContextSwitches(pid_t tid);

// The switches of a thread off its CPU, from Open on: how to wait for a thread
// that has yet to go to sleep.
// Pinned: CallerSyscallFactsTest.ARunningThreadIsShownOnceItSleeps
// Pinned: CallerSyscallFactsTest.AnExitEndsTheWaitForASwitch
class ContextSwitches final {
 public:
  static absl::StatusOr<ContextSwitches> Open(pid_t tid);
  ~ContextSwitches();
  ContextSwitches(ContextSwitches &&other) noexcept
      : event_(std::move(other.event_)),
        buffer_(std::exchange(other.buffer_, nullptr)),
        size_(other.size_) {}
  ContextSwitches &operator=(ContextSwitches &&) = delete;
  ContextSwitches(const ContextSwitches &) = delete;
  ContextSwitches &operator=(const ContextSwitches &) = delete;

  // Waits for a switch since the last call: false if the thread exits.
  absl::StatusOr<bool> Await() const;

 private:
  ContextSwitches(FileDescriptor event, void *absl_nonnull buffer, size_t size)
      : event_(std::move(event)), buffer_(buffer), size_(size) {}

  FileDescriptor event_;
  void *absl_nullable buffer_;  // null once moved from
  size_t size_;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_CONTEXT_SWITCHES_H_
