// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FROZEN_REQUEST_H_
#define TEST_QEMU_GUEST_FROZEN_REQUEST_H_

#include <sys/types.h>

#include <string>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Freezes the filesystem mounted at `frozen`, runs `change`, a change through
// the dcfs whose daemon is `daemon`, and calls `while_held` once the freeze
// holds the daemon in that change: in phase 1 when it is the cache's
// filesystem, in phase 2 when it is the backing one. Then thaws the filesystem.
// The outcome of `change`: "ok" or an errno's name. The test has
// //tools/base:testutil in its data.
absl::StatusOr<std::string> OutcomeOfHeldChange(
    const std::string &frozen, pid_t daemon,
    absl::AnyInvocable<absl::Status()> change,
    absl::AnyInvocable<absl::Status()> while_held);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FROZEN_REQUEST_H_
