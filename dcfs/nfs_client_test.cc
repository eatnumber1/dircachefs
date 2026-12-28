// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs_client.h"

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "dcfs/testonly/mount_stats_text.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(RefuseMountOptions, WhatMatchesANativeFileSystemIsTaken) {
  for (std::string_view options :
       {"rw,vers=4.2,rsize=65536,hard,fatal_neterrors=none,sec=sys",
        // Linux v6.12 has no fatal_neterrors.
        "rw,vers=4.1,rsize=65536,hard,proto=tcp,sec=sys,local_lock=none"}) {
    EXPECT_THAT(RefuseMountOptions(options), IsOk()) << options;
  }
}

TEST(RefuseMountOptions, ARefusalNamesTheOptionAndWhatToMountWith) {
  struct Case {
    std::string_view options;
    std::string_view named;
    std::string_view instead;
  };
  for (const Case &c : {
           Case{.options = "rw,vers=3,hard,sec=sys",
                .named = "with vers=3:",
                .instead = "vers=4.2"},
           Case{.options = "rw,vers=4.0,hard,sec=sys",
                .named = "with vers=4.0:",
                .instead = "vers=4.2"},
           Case{.options = "rw,vers=4.,hard,sec=sys",
                .named = "with vers=4.:",
                .instead = "vers=4.2"},
           Case{.options = "rw,hard,sec=sys,mountvers=4.2",
                .named = "with no vers=:",
                .instead = "vers=4.2"},
           Case{.options = "rw,vers=4.2,soft,sec=sys",
                .named = "with soft:",
                .instead = "hard"},
           Case{.options = "rw,vers=4.2,softerr,sec=sys",
                .named = "with softerr:",
                .instead = "hard"},
           Case{.options = "rw,vers=4.2,softreval,hard,sec=sys",
                .named = "with softreval:",
                .instead = "without softreval"},
           Case{.options = "rw,vers=4.2,hard,"
                           "fatal_neterrors=ENETDOWN:ENETUNREACH,sec=sys",
                .named = "with fatal_neterrors=ENETDOWN:ENETUNREACH:",
                .instead = "fatal_neterrors=none, once every other mount"},
           Case{.options = "rw,vers=4.2,hard,sec=krb5p",
                .named = "with sec=krb5p:",
                .instead = "sec=sys"},
           Case{.options = "rw,vers=4.2,hard",
                .named = "with no sec=:",
                .instead = "sec=sys"},
       }) {
    EXPECT_THAT(RefuseMountOptions(c.options),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         AllOf(HasSubstr(c.named), HasSubstr(c.instead))))
        << c.options;
  }
}

TEST(RefuseIdsByName, NumbersAreTakenAndNamesRefused) {
  EXPECT_THAT(RefuseIdsByName("Y\n"), IsOk());
  for (const std::string &text : {"N\n", "", "1\n"}) {
    EXPECT_THAT(
        RefuseIdsByName(text),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 AllOf(HasSubstr("nfs4_disable_idmapping says"),
                       HasSubstr("write Y"), HasSubstr("unmount every mount"))))
        << text;
  }
  EXPECT_THAT(RefuseIdsByName(ErrnoToStatus(ENOENT, "open(the file)")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("cannot be read (")));
}

std::string MountStatsWithCaps(std::string_view caps) {
  return absl::StrCat(
      "device tmpfs mounted on / with fstype tmpfs\n"
      "device server:/ mounted on /nfs with fstype nfs4 statvers=1.1\n"
      "\topts:\trw,vers=4.2,hard,proto=tcp\n\tcaps:\t",
      caps, "\n\tsec:\tflavor=1,pseudoflavor=1\n");
}

// The one bit of the caps decides, whatever else the mount can do.
TEST(RefuseMountWithIdsByName, NumbersAreTakenAndNamesRefused) {
  for (std::string_view caps : {"caps=0x3ffbffff,wtmult=512", "caps=0x8000"}) {
    EXPECT_THAT(RefuseMountWithIdsByName(MountStatsWithCaps(caps)), IsOk());
  }
  for (std::string_view caps : {"caps=0x3ffb7fff,wtmult=512", "caps=0x0"}) {
    EXPECT_THAT(RefuseMountWithIdsByName(MountStatsWithCaps(caps)),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         AllOf(HasSubstr("its mount sends users' names"),
                               HasSubstr("unmount every mount"))))
        << caps;
  }
}

TEST(RefuseMountWithIdsByName, WhatDoesNotSayIsRefused) {
  for (std::string_view caps : {"", "caps=", "caps=all", "0x8000"}) {
    EXPECT_THAT(RefuseMountWithIdsByName(MountStatsWithCaps(caps)),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("shows what the mount can do as: ")))
        << caps;
  }
  EXPECT_THAT(RefuseMountWithIdsByName(MountStatsText(0)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(RefuseMountWithIdsByName(absl::UnavailableError("no text")),
              StatusIs(absl::StatusCode::kUnavailable));
}

TEST(RefuseSquashedRoot, OnlyEaccesTellsOne) {
  auto refuse = [](int error) {
    return RefuseSquashedRoot(ErrnoToStatus(error, "removexattr"));
  };
  EXPECT_THAT(refuse(EACCES), StatusIs(absl::StatusCode::kFailedPrecondition,
                                       AllOf(HasSubstr("with no_root_squash"),
                                             HasSubstr("without all_squash"))));
  for (int error : {ENODATA, EROFS, EPERM, EOPNOTSUPP, EIO}) {
    EXPECT_THAT(refuse(error), IsOk()) << error;
  }
  EXPECT_THAT(RefuseSquashedRoot(absl::OkStatus()), IsOk());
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
