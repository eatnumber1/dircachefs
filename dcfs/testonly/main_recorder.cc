// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// MainProtocolEvents() for the testonly recording build of the daemon
// (//dcfs:main_static_traced): a TraceRecorder writing to $DCFS_TRACE_FILE,
// or to /dev/console (the QEMU guest's serial log, which outlives a killed
// daemon and is where the host collects the trace) if that is unset. The
// trace is named $DCFS_TRACE_ID, or "e2e"; with the invariant checker and
// the cost counter of the checking build (testonly/checking_observers.h:
// a traced run is checked too). See dcfs/protocol_events.h.

#include <fcntl.h>

#include <cstdlib>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/checking_observers.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/trace_recorder.h"

namespace dcfs {

ProtocolEvents &MainProtocolEvents() {
  static testonly::Observers *observers = [] {
    const char *path = std::getenv("DCFS_TRACE_FILE");
    if (path == nullptr || *path == '\0') path = "/dev/console";
    // chosen: 0600, owner-only: a test log that the root daemon writes and
    // nothing in the repository reads back.
    constexpr mode_t kTraceMode = 0600;
    absl::StatusOr<FileDescriptor> opened =
        backing::Openat(DirFd::Cwd(), path,
                        O_WRONLY | O_APPEND | O_CREAT | O_NOCTTY, kTraceMode);
    CHECK_OK(opened) << "opening the trace file " << path;
    // Never closed: the recorder lives for the life of the process.
    const auto *fd = new FileDescriptor(std::move(*opened));
    const char *id = std::getenv("DCFS_TRACE_ID");
    return new testonly::Observers(
        {new testonly::TraceRecorder(*fd,
                                     id != nullptr && *id != '\0' ? id : "e2e"),
         &testonly::CheckingObservers()});
  }();
  return *observers;
}

}  // namespace dcfs
