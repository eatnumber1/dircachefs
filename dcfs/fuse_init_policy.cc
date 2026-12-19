// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Not implemented yet: every offer is refused, so that
// dcfs/fuse_init_policy_test.cc fails first.
#include "dcfs/fuse_init_policy.h"

#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fuse_wire.h"

namespace dcfs {

absl::StatusOr<InitChoice> ChooseInit(const InitOffer & /*offer*/,
                                      uint32_t /*max_backing_stack_depth*/,
                                      uint32_t /*page_size*/) {
  return absl::UnimplementedError("ChooseInit");
}

}  // namespace dcfs
