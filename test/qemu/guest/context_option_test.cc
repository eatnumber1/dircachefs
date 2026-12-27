// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// context=VALUE (russ, 2026-12-21: "Ok to context= as the one approved
// setting, and refusing the other three."), on the guest's kernel, which has
// no SELinux policy: with securityfs not mounted dcfs cannot tell whether
// SELinux is active, tries the mount, and the kernel's refusal says it was
// made with context=. (The other states of the active modules are
// mount_context_test's; the label itself needs an SELinux kernel and policy:
// row F3031.)
#include <cerrno>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

constexpr std::string_view kMnt = "/mnt";

absl::StatusOr<std::unique_ptr<DaemonMount>> StartWithContext(
    std::string_view name) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  absl::Status made = Mkdir(src);
  if (!made.ok()) return made;
  return StartDcfsMount(
      {.source = src,
       .mountpoint = std::string(kMnt),
       .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
       .flags = {R"(context="system_u:object_r:dcfs_test_t:s0:c1,c2")"}});
}

// securityfs is not mounted in the guest (the label is an MLS range, quoted
// as it is in an fstab line: its comma is part of it): not being able to see
// the active modules is not "inactive", so the mount is tried; the kernel
// without SELinux refuses the unknown `context` option, and the error says so.
TEST(ContextOptionTest, UnreadableModulesTryTheMountAndExplainTheFailure) {
  EXPECT_THAT(
      StartWithContext("unreadable"),
      StatusIs(testing::_, AllOf(HasSubstr("context="),
                                 HasSubstr("could not be confirmed active"))));
}

// A label with a double quote, which the kernel would strip, is a usage error
// (exit 1) before the cache database is made.
TEST(ContextOptionTest, ABadLabelIsRefusedBeforeAnythingIsMade) {
  std::string src = absl::StrCat(TestTmp(), "/bad");
  ASSERT_THAT(Mkdir(src), IsOk());
  EXPECT_THAT(StartDcfsMount({.source = src,
                              .mountpoint = std::string(kMnt),
                              .cache_db = absl::StrCat(TestTmp(), "/bad.db"),
                              .flags = {"context=a\"b"}}),
              StatusIs(testing::_, AllOf(HasSubstr("double quote"),
                                         HasSubstr("exited with status 1 "))));
  EXPECT_EQ(StatusToErrno(
                syscalls::stat(absl::StrCat(TestTmp(), "/bad.db")).status()),
            ENOENT);
}

}  // namespace
}  // namespace dcfs
