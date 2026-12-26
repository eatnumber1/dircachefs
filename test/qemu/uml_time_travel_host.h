// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of one `time-travel=ext` UML guest with a vhost-user-blk disk
// (row F1540, step 7c): the time-travel controller and the device, in one
// process, behind two listening Unix sockets. uml_time_travel_host is its
// program; uml_runner starts it, then the kernel.
#ifndef TEST_QEMU_UML_TIME_TRAVEL_HOST_H_
#define TEST_QEMU_UML_TIME_TRAVEL_HOST_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

// One vhost-user-blk disk: the socket the guest connects to
// (`virtio_uml.device=SOCKET:ID`), under 108 bytes, and its image, opened for
// reading and writing.
struct UmlTimeTravelHostDisk {
  std::string vhost_user_socket;
  std::string image;
};

// The disks of the command line's `--vu` and `--image` lists: the socket and
// the image at the same place make a disk. InvalidArgument for lists of
// different lengths, none at all, an empty path, or a socket or an image
// named twice (two writable stores on one file would be disks that alias).
absl::StatusOr<std::vector<UmlTimeTravelHostDisk>> PairUmlTimeTravelHostDisks(
    const std::vector<std::string> &sockets,
    const std::vector<std::string> &images);

struct UmlTimeTravelHostOptions {
  // The socket the guest starts on (`time-travel=ext:SOCKET`), under 108
  // bytes.
  std::string time_travel_socket;
  // At least one. The disks share the controller and the latencies.
  std::vector<UmlTimeTravelHostDisk> disks = {};
  VhostUserBlkLatencies latencies;
  // The completion order of the guest's requests, as RequestSchedule::Parse
  // reads it (the target's schedule); empty: every request completes at its
  // latency. A rule that cannot hold is InvalidArgument, before any socket.
  // One that did not hold at the end of the run is added to the failure.
  std::string schedule = {};
  // What the guest's GET_TOD answers: nanoseconds since 1970.
  std::uint64_t epoch_ns = 0;
  // A descriptor that polls readable when the host is to stop (the signalfd
  // of SIGTERM, which Bazel sends a test that times out). Null: never. Then
  // the host writes its report (below) to `report` and returns Cancelled.
  const FileDescriptor *terminate = nullptr;
  // Where that report goes (standard error); null: nowhere. It is one line
  // per message of the last kTimeTravelTraceMessages, oldest first
  // (time_travel_trace.h), each after "uml_time_travel_host: ", then one line
  // of what the controller waits for (TimeTravelController::DescribeState)
  // and each disk's requests in flight. A hang guard's report only: it
  // decides no verdict. A cut's line goes here too.
  const FileDescriptor *report = nullptr;
  // Where the request log goes (standard error); null: no log. One line per
  // disk request at its completion, one when an `order` rule holds a request
  // back, and at a power cut the request that cut it and each request in
  // flight (VhostUserBlk's RequestLogSink, which holds the format). Each line
  // is a function of what the guest submitted and of the controller's
  // virtual time, so two runs of one guest print the same lines.
  const FileDescriptor *request_log = nullptr;
  // A file the host keeps up to date for the runner (F4021): the controller's
  // virtual time and the count of messages it has handled, two native-endian
  // 64-bit words at offset 0, written after each message. A guest that has
  // stopped shows the same words twice; a host stuck outside its poll does
  // too, which is as it should be. Empty: none. Not a sink of its own: no
  // error of writing it fails the run.
  std::string progress_file = {};
  // The number of this boot, from 1, which every line of the log carries as
  // `boot=N` (a cut run has a second boot, whose requests count from 0 again).
  std::uint64_t request_log_boot = 1;
  // How many of the last `disks` are outside the schedule and the log: their
  // requests are not numbered, no rule names them, a cut keeps nothing of
  // them and the log has no line for them. The coverage disk of a guest
  // (cov_collect.h) is one: it writes its profiles at the end of the run,
  // and what a `cut at N` counts or a boot's TT-REQ lines say must not
  // depend on whether coverage is collected.
  std::size_t unscheduled_disks = 0;
};

// What `--request_log` means: the sink of the log, the host's standard
// error (`report`), if `requested`; none otherwise.
const FileDescriptor *UmlRequestLogFor(bool requested,
                                       const FileDescriptor &report);

// How a run that did not fail ended.
enum class UmlTimeTravelHostEnd {
  // The guest closed its sockets with no I/O in flight.
  kGuestEnded,
  // The schedule's `cut` rule was reached (PowerCut): the guest's
  // time-travel link was shut there (CombinedLink::PowerOff), the guest has
  // exited, and each image holds what the cut kept. The report gets one
  // line naming the rule.
  kCut,
};

// Opens the images (FileBlockStore: at any end but a cut, every cached
// write is written out), listens on every socket, calls `ready` (from then on
// a connection is queued, never refused) and serves the guest, which
// connects to the time-travel socket first and to the devices after its
// START. Otherwise the status of what failed: no disk (InvalidArgument), an
// image or a socket, `ready`, `abandon` readable or hung up before the
// guest connected (FailedPrecondition), `options.terminate` (Cancelled,
// after the report), TimeTravelController::Run() (such as DataLoss), a cut
// never reached (FailedPrecondition), or a keep-set (FileBlockStore::Cut).
absl::StatusOr<UmlTimeTravelHostEnd> RunUmlTimeTravelHost(
    const UmlTimeTravelHostOptions &options, const FileDescriptor &abandon,
    absl::FunctionRef<absl::Status()> ready);

}  // namespace dcfs

#endif  // TEST_QEMU_UML_TIME_TRAVEL_HOST_H_
