// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dcfs mount carries the backing mount's nosuid, nodev and noexec, set
// when the backing mount has them and absent when it has not (russ,
// 2026-12-21: "yes we should mirror the backing's no-suid no-dev and
// no-exec"), not libfuse's forced nosuid,nodev. dcfs reads the flags from
// its clone of the backing mount, which has the mount's flags at clone time
// (kernel_facts_clone_test.cc, TheCloneHasTheSourcesMountFlagsAtCloneTime).
// Observed in the mount table (proc_pid_mountinfo(5): the per-mount options
// are the sixth field).

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::UnorderedElementsAreArray;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

// The fields of a mountinfo line (proc_pid_mountinfo(5)): the mount point is
// the fifth, the per-mount options the sixth.
constexpr size_t kMountPointField = 4;
constexpr size_t kOptionsField = 5;
// After the `-` that ends the optional fields: fstype, source, super options.
constexpr size_t kSuperOptionsAfterDash = 3;

// The nosuid, nodev and noexec among the per-mount options of the topmost
// mount at `mountpoint`.
absl::StatusOr<std::vector<std::string>> StrictFlagsOf(
    std::string_view mountpoint) {
  absl::StatusOr<std::string> table = ReadMountinfo();
  if (!table.ok()) return table.status();
  std::vector<std::string> flags;
  bool found = false;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kOptionsField ||
        fields[kMountPointField] != mountpoint) {
      continue;
    }
    found = true;  // The last such line is the topmost mount.
    flags.clear();
    for (std::string_view option : absl::StrSplit(fields[kOptionsField], ',')) {
      if (option == "nosuid" || option == "nodev" || option == "noexec") {
        flags.emplace_back(option);
      }
    }
  }
  if (!found) {
    return absl::NotFoundError(absl::StrCat("no mount at ", mountpoint));
  }
  return flags;
}

// The super options (the last field of mountinfo) of the topmost mount at
// `mountpoint`: what the kernel took of the options dcfs gave libfuse.
absl::StatusOr<std::vector<std::string>> SuperOptionsOf(
    std::string_view mountpoint) {
  absl::StatusOr<std::string> table = ReadMountinfo();
  if (!table.ok()) return table.status();
  std::vector<std::string> options;
  bool found = false;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kOptionsField ||
        fields[kMountPointField] != mountpoint) {
      continue;
    }
    found = true;
    options.clear();
    // The separator `-` ends the optional fields; fstype, source and the
    // super options follow it.
    for (size_t i = kOptionsField + 1;
         i + kSuperOptionsAfterDash < fields.size(); ++i) {
      if (fields[i] != "-") continue;
      for (std::string_view option :
           absl::StrSplit(fields[i + kSuperOptionsAfterDash], ',')) {
        options.emplace_back(option);
      }
    }
  }
  if (!found) {
    return absl::NotFoundError(absl::StrCat("no mount at ", mountpoint));
  }
  return options;
}

// SOURCE bound onto itself with `flags` (a MS_NOSUID, ... mask): a backing
// mount of its own, which dcfs's clone shows.
void BindBackingWith(const std::string &src, uint64_t flags) {
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(BackingMount(src.c_str(), src, nullptr, MS_BIND, nullptr),
              IsOk());
  ASSERT_THAT(BackingMount(nullptr, src, nullptr, MS_REMOUNT | MS_BIND | flags,
                           nullptr),
              IsOk());
}

// A backing mount with `flags`, then a dcfs mount over it that mount(8)'s
// `generic_flags` ask more of: the dcfs mount has `expected`.
void ExpectMirrored(std::string_view name, uint64_t flags,
                    const std::vector<std::string> &generic_flags,
                    const std::vector<std::string> &expected) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  BindBackingWith(src, flags);
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DcfsMount> mount,
        DcfsMount::Start({.source = src,
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                          .generic_flags = generic_flags}));
    EXPECT_THAT(StrictFlagsOf(kMnt),
                absl_testing::IsOkAndHolds(UnorderedElementsAreArray(expected)))
        << name;
    EXPECT_THAT(mount->Unmount(), IsOk());
  }
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
}

// dcfs gives libfuse default_permissions (the kernel checks the permissions
// from the attributes dcfs reports) and allow_other (every user may reach the
// mount): the kernel shows both among the super options.
TEST(MountFlagsMirrorTest, TheMountKeepsDefaultPermissionsAndAllowOther) {
  std::string src = absl::StrCat(TestTmp(), "/mine");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/mine.db")}));
  EXPECT_THAT(SuperOptionsOf(kMnt),
              absl_testing::IsOkAndHolds(testing::IsSupersetOf(
                  {"default_permissions", "allow_other"})));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

TEST(MountFlagsMirrorTest, ABackingWithNoneGivesNone) {
  ExpectMirrored("plain", 0, {}, {});
}

TEST(MountFlagsMirrorTest, ABackingWithAllThreeGivesAllThree) {
  ExpectMirrored("strict", MS_NOSUID | MS_NODEV | MS_NOEXEC, {},
                 {"nosuid", "nodev", "noexec"});
}

TEST(MountFlagsMirrorTest, AMixedBackingGivesTheSameMix) {
  ExpectMirrored("mixed", MS_NODEV | MS_NOEXEC, {}, {"nodev", "noexec"});
  ExpectMirrored("suidonly", MS_NOSUID, {}, {"nosuid"});
}

// russ, 2026-12-21: "the mount helper may apply mount's generic flags to
// make our mount stricter, yes." A permissive backing, a stricter request:
// the dcfs mount has the request's flags, and the backing's where it is
// stricter than the request.
TEST(MountFlagsMirrorTest, AStricterRequestOnAPermissiveBacking) {
  ExpectMirrored("ask", 0, {"nosuid", "noexec"}, {"nosuid", "noexec"});
  ExpectMirrored("askmore", MS_NODEV, {"nosuid", "noexec"},
                 {"nosuid", "nodev", "noexec"});
}

// A request for suid, dev or exec cannot loosen the backing's: where the
// backing has the flag, the helper refuses it by name and mounts nothing;
// where it has not, the request is the backing's own.
TEST(MountFlagsMirrorTest, ALooserRequestIsRefusedByName) {
  std::string src = absl::StrCat(TestTmp(), "/loose");
  BindBackingWith(src, MS_NOSUID);
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount =
      DcfsMount::Start({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/loose.db"),
                        .generic_flags = {"suid"}});
  // A usage error (exit 1), not a failed mount (32), and refused before any
  // state is touched: no cache database was made.
  EXPECT_THAT(mount,
              absl_testing::StatusIs(
                  testing::_,
                  testing::AllOf(testing::HasSubstr("suid is refused"),
                                 testing::HasSubstr("exited with status 1 "))));
  EXPECT_EQ(StatusToErrno(BackingFstatat(DirFd::Cwd(),
                                         absl::StrCat(TestTmp(), "/loose.db"))
                              .status()),
            ENOENT);
  EXPECT_THAT(StrictFlagsOf(kMnt),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
  ExpectMirrored("looseok", 0, {"suid", "dev", "exec"}, {});
}

}  // namespace
}  // namespace dcfs
