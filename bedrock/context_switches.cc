// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/context_switches.h"

#include <linux/perf_event.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace bedrock {

absl::StatusOr<FileDescriptor> PerfEventOpenContextSwitches(pid_t tid) {
  perf_event_attr attr = {};
  attr.type = PERF_TYPE_SOFTWARE;
  attr.config = PERF_COUNT_SW_CONTEXT_SWITCHES;
  attr.sample_period = 1;
  attr.wakeup_events = 1;
  return syscalls::perf_event_open(attr, tid);
}

absl::StatusOr<ContextSwitches> ContextSwitches::Open(pid_t tid) {
  ASSIGN_OR_RETURN(FileDescriptor event, PerfEventOpenContextSwitches(tid));
  // A page about the buffer and one of records. Mapped to be read alone, the
  // records are overwritten and the buffer is never full
  // (kernel/events/core.c:perf_mmap (Linux v7.3-rc7)).
  // Read, not pinned: a full buffer would end no wait
  size_t size = 2 * syscalls::page_size();
  ASSIGN_OR_RETURN(
      void *absl_nonnull buffer,
      syscalls::mmap(nullptr, size, PROT_READ, MAP_SHARED, event, 0));
  return ContextSwitches(std::move(event), buffer, size);
}

ContextSwitches::~ContextSwitches() {
  if (buffer_ == nullptr) return;
  LogIfFailed(syscalls::munmap(buffer_, size_), "a mapping of two pages");
}

absl::StatusOr<bool> ContextSwitches::Await() const {
  auto events = syscalls::poll(event_, POLLIN, -1);
  while (CarriedErrno(events.status()) == EINTR) {
    events = syscalls::poll(event_, POLLIN, -1);
  }
  RETURN_IF_ERROR(events.status());
  return (*events & POLLHUP) == 0;
}

}  // namespace bedrock
