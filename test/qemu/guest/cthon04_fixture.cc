// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The destructors of guest/cthon04_test.h's classes, out of line so that one
// translation unit holds their vtables.
#include <string>

#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "test/qemu/guest/cthon04_test.h"

namespace dcfs {

using ::absl_testing::IsOk;

Serving::~Serving() = default;

LocalServing::~LocalServing() = default;

// NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
NfsServing::~NfsServing() {
  if (mounted_) {
    EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kNfs)}), IsOk());
  }
}

Cthon04Test::~Cthon04Test() = default;

}  // namespace dcfs
