// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef EXAMPLES_LOOPBACK_LOOPBACK_H_
#define EXAMPLES_LOOPBACK_LOOPBACK_H_

// A file system that serves an existing directory and passes every operation
// on to it. It keeps no data and no attributes, so each answer is the served
// directory's own at that moment. It is the example of a file system tested
// by this repository's harness: to write another, replace the operations in
// loopback.cc and keep the shape of the tests.

#include "absl/status/status.h"
#include "examples/loopback/mount_request.h"

namespace loopback {

// Mounts what `request` asks for and serves it until it is unmounted or the
// process gets SIGINT, SIGTERM or SIGHUP. In the background it is a child that
// serves, and the caller exits with status 0 once the file system is mounted.
// A remount returns when it is done. Must run as root, with no other thread.
absl::Status Serve(const MountRequest &request);

}  // namespace loopback

#endif  // EXAMPLES_LOOPBACK_LOOPBACK_H_
