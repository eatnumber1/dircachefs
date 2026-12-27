// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <sys/types.h>

#include <span>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/kernel_proof/credential_calls.h"
#include "tools/parser_proof/real_thread.h"

namespace dcfs {

using ::absl_testing::IsOk;

void SetThread(const CredentialThread &thread) {
  ASSERT_THAT(syscalls::setgroups(std::span(&thread.group, 1)), IsOk());
  syscalls::umask(thread.umask);
  CredentialThread now = ThreadNow();
  EXPECT_EQ(now.fsuid, thread.fsuid);
  EXPECT_EQ(now.fsgid, thread.fsgid);
  EXPECT_EQ(now.effective, thread.effective);
  EXPECT_EQ(now.permitted, thread.permitted);
}

CredentialThread ThreadNow() {
  gid_t group = 0;
  EXPECT_THAT(syscalls::getgroups(1, &group), IsOk());
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  EXPECT_THAT(sets, IsOk());
  mode_t umask = syscalls::umask(0);
  syscalls::umask(umask);
  return {.fsuid = syscalls::fsuid(),
          .fsgid = syscalls::fsgid(),
          .group = group,
          .umask = umask,
          .effective = sets.ok() ? sets->effective.ToKernel() : 0,
          .permitted = sets.ok() ? sets->permitted.ToKernel() : 0};
}

int FirstRefusal() { return 0; }

}  // namespace dcfs
