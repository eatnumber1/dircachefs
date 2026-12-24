// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The four objects that no fsync of their own can make durable: a symbolic
// link, a FIFO, a socket and a device node, as the fsync kernel-facts tests
// make them (docs/plan/notes/fsync-without-spinups-2026-12-23.md).
#ifndef TEST_QEMU_GUEST_SPECIAL_OBJECTS_H_
#define TEST_QEMU_GUEST_SPECIAL_OBJECTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"

namespace dcfs {

struct Special {
  std::string_view name;
  // Makes the object at `path`.
  absl::Status (*absl_nonnull make)(const std::string &path);
};

// The four, each with its `make`.
const std::vector<Special> &Specials();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SPECIAL_OBJECTS_H_
