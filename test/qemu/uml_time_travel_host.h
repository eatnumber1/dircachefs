// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of one `time-travel=ext` UML guest with a vhost-user-blk disk
// (row F1540, step 7c): the time-travel controller and the device, in one
// process, behind two listening Unix sockets. uml_time_travel_host is its
// program; uml_runner starts it, then the kernel.
#ifndef TEST_QEMU_UML_TIME_TRAVEL_HOST_H_
#define TEST_QEMU_UML_TIME_TRAVEL_HOST_H_

#include <cstdint>
#include <string>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "dcfs/fd.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

struct UmlTimeTravelHostOptions {
  // The sockets the guest connects to (`time-travel=ext:SOCKET` and
  // `virtio_uml.device=SOCKET:ID`). Each path is under 108 bytes.
  std::string time_travel_socket;
  std::string vhost_user_socket;
  // The disk's image, opened for reading and writing.
  std::string image;
  VhostUserBlkLatencies latencies;
  // What the guest's GET_TOD answers: nanoseconds since 1970.
  std::uint64_t epoch_ns = 0;
};

// Opens the image, listens on both sockets, calls `ready` (from then on a
// connection is queued, never refused) and serves the guest, which connects
// to the time-travel socket first and to the device after its START. OK when
// the guest ends with no I/O in flight. Otherwise the status of what failed:
// the image or a socket, `ready`, `abandon` readable or hung up before the
// guest connected (FailedPrecondition), or TimeTravelController::Run() (such
// as DataLoss for a guest that left I/O unfinished).
absl::Status RunUmlTimeTravelHost(const UmlTimeTravelHostOptions &options,
                                  const FileDescriptor &abandon,
                                  absl::FunctionRef<absl::Status()> ready);

}  // namespace dcfs

#endif  // TEST_QEMU_UML_TIME_TRAVEL_HOST_H_
