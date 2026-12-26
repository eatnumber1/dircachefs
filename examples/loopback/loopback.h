// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef EXAMPLES_LOOPBACK_LOOPBACK_H_
#define EXAMPLES_LOOPBACK_LOOPBACK_H_

// A file system that serves an existing directory and passes every operation
// on to it. It keeps no data and no attributes, so each answer is the served
// directory's own at that moment. It is the example of a file system tested
// by this repository's harness: to write another, replace the operations in
// loopback.cc and keep the shape of the tests.

#include <string_view>

#include "absl/status/status.h"

namespace loopback {

// Serves `source` at `mountpoint` until it is unmounted or the process gets
// SIGINT, SIGTERM or SIGHUP. Must run as root, with no other thread.
absl::Status Serve(std::string_view source, std::string_view mountpoint);

}  // namespace loopback

#endif  // EXAMPLES_LOOPBACK_LOOPBACK_H_
