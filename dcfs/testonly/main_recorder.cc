// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// MainProtocolEvents() for the testonly recording build of the daemon
// (//dcfs:main_static_traced): a TraceRecorder writing to $DCFS_TRACE_FILE,
// or to /dev/console (the QEMU guest's serial log, which outlives a killed
// daemon and is where the host collects the trace) if that is unset. Every
// kind of trace (directories', files', nodeids' and their identities'), as
// one daemon process of the boot (TraceRecorder::DaemonProcess): the traces
// are named $DCFS_TRACE_ID, or "e2e", then the cache database's path
// ("e2e:/cache/dcfs.db"), and the run numbers are kept in kRunDir, in the
// guest's /tmp, which lasts the boot; with the invariant checker and the
// cost counter of the checking build (testonly/checking_observers.h: a
// traced run is checked too). See dcfs/protocol_events.h.

#include <fcntl.h>

#include <optional>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls_environment.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/checking_observers.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/trace_recorder.h"

namespace dcfs {
namespace {

// chosen: a directory of the guest's /tmp, which no test reads and every
// guest (e2e and unit) has.
constexpr char kRunDir[] = "/tmp/dcfs-trace-runs";

}  // namespace

ProtocolEvents &MainProtocolEvents() {
  static Observers *observers = [] {
    std::optional<std::string> file = syscalls::getenv("DCFS_TRACE_FILE");
    std::string path =
        file.has_value() && !file->empty() ? *file : "/dev/console";
    // chosen: 0600, owner-only: a test log that the root daemon writes and
    // nothing in the repository reads back.
    constexpr mode_t kTraceMode = 0600;
    absl::StatusOr<FileDescriptor> opened =
        BackingOpenat(DirFd::kCwd, path,
                      O_WRONLY | O_APPEND | O_CREAT | O_NOCTTY, kTraceMode);
    CHECK_OK(opened) << "opening the trace file " << path;
    // Never closed: the recorder lives for the life of the process.
    const auto *fd = new FileDescriptor(std::move(*opened));
    std::optional<std::string> id = syscalls::getenv("DCFS_TRACE_ID");
    return new Observers(
        {new TraceRecorder(*fd, id.has_value() && !id->empty() ? *id : "e2e",
                           /*files=*/true, /*lifetimes=*/true,
                           /*identities=*/true, /*directories=*/true,
                           TraceRecorder::DaemonProcess{.run_dir = kRunDir}),
         &CheckingObservers()});
  }();
  return *observers;
}

}  // namespace dcfs
