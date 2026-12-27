// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An error of dcfs's own with the errno that it has, as another has
// (io_stubs.cc), in place of the engine's, which has none
// (bedrock/proof/proof_only/stubs.cc): for the proofs that say which errno a
// request is answered with.
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/status.h"

namespace bedrock {

absl::Status ProducedErrnoToStatus(int error_number, std::string_view message) {
  return ErrnoToStatus(error_number, message);
}

}  // namespace bedrock
