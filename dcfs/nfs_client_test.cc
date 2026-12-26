// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs_client.h"

#include <cerrno>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(SpeaksNfs4, IsWhatTheVersionSays) {
  EXPECT_FALSE(SpeaksNfs4("rw,vers=3,rsize=65536,hard"));
  EXPECT_TRUE(SpeaksNfs4("rw,vers=4.2,rsize=65536,hard"));
  EXPECT_TRUE(SpeaksNfs4("rw,vers=4.0"));
  EXPECT_TRUE(SpeaksNfs4("rw,mountvers=3"));
}

TEST(RefuseDirectoryDelegations, AClientThatTakesNoneIsTaken) {
  EXPECT_THAT(RefuseDirectoryDelegations("N\n", absl::OkStatus()), IsOk());
}

TEST(RefuseDirectoryDelegations, AKernelWithoutTheParameterIsTaken) {
  EXPECT_THAT(RefuseDirectoryDelegations(ErrnoToStatus(ENOENT, "open"),
                                         absl::OkStatus()),
              IsOk());
}

// The file is missing there too, in a container without /sys, say.
TEST(RefuseDirectoryDelegations, WithoutSysfsNothingIsKnown) {
  absl::Status none = ErrnoToStatus(ENOENT, "open");
  EXPECT_THAT(RefuseDirectoryDelegations(none, none),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("mount sysfs on /sys"),
                             Not(HasSubstr("write N")))));
}

TEST(RefuseDirectoryDelegations, TheRefusalSaysWhatToDo) {
  EXPECT_THAT(RefuseDirectoryDelegations("Y\n", absl::OkStatus()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("/sys/module/nfsv4/parameters/"
                                       "directory_delegations says \"Y\""),
                             HasSubstr("options nfsv4 directory_delegations=N"),
                             HasSubstr("unmount every mount of that export"))));
}

TEST(RefuseDirectoryDelegations, AnythingButNIsRefused) {
  for (const std::string &text : {"", "\n", "0\n", "n\n", "NN\n"}) {
    EXPECT_THAT(
        RefuseDirectoryDelegations(text, absl::OkStatus()),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("not N")))
        << text;
  }
}

TEST(RefuseDirectoryDelegations, AFileThatCannotBeReadIsRefused) {
  EXPECT_THAT(RefuseDirectoryDelegations(
                  ErrnoToStatus(EACCES, "open(the file)"), absl::OkStatus()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("cannot be read ("),
                             HasSubstr("open(the file)"))));
}

}  // namespace
}  // namespace dcfs
