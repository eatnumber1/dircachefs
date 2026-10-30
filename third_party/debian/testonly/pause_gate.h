// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_TESTONLY_PAUSE_GATE_H_
#define DCFS_THIRD_PARTY_DEBIAN_TESTONLY_PAUSE_GATE_H_

#include <sys/types.h>

#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::lane_rootfs {

// The test's end of a pause point of the testonly program
// (DCFS_LANE_ROOTFS_PAUSE_AT=<point>:<fifo>, testonly/lane_rootfs_recorder.cc):
// the FIFO's read end, open before the program starts. At its pause point the
// program opens the FIFO for writing, writes one byte and waits there until
// this end is closed.
class PauseGate {
 public:
  // Makes the FIFO `path` and opens it for reading, which does not wait for a
  // writer when nonblocking (fifo(7)).
  static absl::StatusOr<PauseGate> Make(std::string path);

  const std::string &path() const { return path_; }

  // Waits until the process `pid`, a child not yet waited for, is at its
  // pause point (its byte came) or has ended. An end is an error, so a run
  // that never gets there fails the test at once, not at its timeout.
  absl::Status Wait(pid_t pid);

  // Lets the process go on: the close of the read end.
  absl::Status Release() { return fifo_.Close(); }

 private:
  PauseGate(std::string path, FileDescriptor fifo)
      : path_(std::move(path)), fifo_(std::move(fifo)) {}

  std::string path_;
  FileDescriptor fifo_;
};

}  // namespace dcfs::lane_rootfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_TESTONLY_PAUSE_GATE_H_
