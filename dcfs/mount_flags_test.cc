// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statvfs.h>

#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/proved_test.h"
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner): not in the proof

namespace dcfs {
namespace {

// The dcfs mount has the backing mount's three flags, set or not, and no other
// flag of f_flag changes them.
PROVED_TEST(MountFlagsTest, TheFlagsAreTheBackingMounts) {
  struct statvfs vfs = {};
  vfs.f_flag = Any64("f_flag");
  MountFlags flags = MountFlagsOf(vfs);
  EXPECT_EQ(flags.nosuid, (vfs.f_flag & ST_NOSUID) != 0);
  EXPECT_EQ(flags.nodev, (vfs.f_flag & ST_NODEV) != 0);
  EXPECT_EQ(flags.noexec, (vfs.f_flag & ST_NOEXEC) != 0);
  SOMETIMES(flags.nosuid);
  SOMETIMES(!flags.nosuid);
}

// Each flag, and read-only, is its own bit of the mount call's word, and
// nothing else is set: no flag is forced on (libfuse's start at nosuid,nodev
// is gone with it).
PROVED_TEST(MountFlagsTest, TheWordHasEachFlagAndNothingElse) {
  MountFlags flags = {.nosuid = Either("nosuid"),
                      .nodev = Either("nodev"),
                      .noexec = Either("noexec")};
  bool read_only = Either("read_only");
  uint64_t word = MountFlagWord(flags, read_only);
  EXPECT_EQ((word & MS_RDONLY) != 0, read_only);
  EXPECT_EQ((word & MS_NOSUID) != 0, flags.nosuid);
  EXPECT_EQ((word & MS_NODEV) != 0, flags.nodev);
  EXPECT_EQ((word & MS_NOEXEC) != 0, flags.noexec);
  constexpr uint64_t kAll = MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC;
  EXPECT_EQ(word & ~kAll, 0);
  SOMETIMES(word == 0);
  SOMETIMES(word == kAll);
}

FlagRequest AnyRequest(const void *absl_nonnull name) {
  return static_cast<FlagRequest>(
      Any32UpTo(name, static_cast<uint32_t>(FlagRequest::kLooser)));
}

struct Asked {
  MountFlags backing;
  MountFlagRequest request;
};
Asked AnyAsked() {
  return {.backing = {.nosuid = Either("backing nosuid"),
                      .nodev = Either("backing nodev"),
                      .noexec = Either("backing noexec")},
          .request = {.nosuid = AnyRequest("request nosuid"),
                      .nodev = AnyRequest("request nodev"),
                      .noexec = AnyRequest("request noexec")}};
}

// Whether a flag is asked to be looser than the backing's.
bool Refused(bool backing_has, FlagRequest request) {
  return backing_has && request == FlagRequest::kLooser;
}

// Per flag, the backing's flag against the request (russ, 2026-12-21: "the
// mount helper may apply mount's generic flags to make our mount stricter,
// yes."): nothing asked gives the backing's; the stricter one sets it
// whatever the backing has; the looser one cannot loosen, and where the
// backing has the flag it is refused. Each flag on its own.
PROVED_TEST(ApplyRequestTest, EachFlagIsTheBackingsOrTheStricterOneAsked) {
  Asked asked = AnyAsked();
  const auto &[backing, request] = asked;
  absl::StatusOr<MountFlags> applied = ApplyRequest(backing, request);
  bool refused = Refused(backing.nosuid, request.nosuid) ||
                 Refused(backing.nodev, request.nodev) ||
                 Refused(backing.noexec, request.noexec);
  EXPECT_EQ(applied.ok(), !refused);
  SOMETIMES(applied.ok());
  SOMETIMES(!applied.ok());
  if (!applied.ok()) {
    EXPECT_TRUE(absl::IsInvalidArgument(applied.status()));
    return;
  }
  constexpr FlagRequest kStricter = FlagRequest::kStricter;
  EXPECT_EQ(applied->nosuid, backing.nosuid || request.nosuid == kStricter);
  EXPECT_EQ(applied->nodev, backing.nodev || request.nodev == kStricter);
  EXPECT_EQ(applied->noexec, backing.noexec || request.noexec == kStricter);
}

constexpr std::string_view kSuidRefused =
    "suid is refused: the backing mount is nosuid, and dcfs mounts no looser "
    "than the backing";
constexpr std::string_view kDevRefused =
    "dev is refused: the backing mount is nodev, and dcfs mounts no looser "
    "than the backing";
constexpr std::string_view kExecRefused =
    "exec is refused: the backing mount is noexec, and dcfs mounts no looser "
    "than the backing";

// The refusal itself is what is told, so its text alone.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

bool Says(const absl::StatusOr<MountFlags> &applied, std::string_view text) {
  return !applied.ok() && StatusToString(applied.status()) == text;
}

// The refusal names the first option that is refused, whatever else is asked.
// (A looser option before it is of a backing that is loose already.)
PROVED_TEST(ApplyRequestTest, ARefusalNamesTheOption) {
  auto [backing, request] = AnyAsked();
  uint32_t which = Any32UpTo("which", 2);
  SOMETIMES(which == 2);
  switch (which) {
    case 0:
      backing.nosuid = true;
      request.nosuid = FlagRequest::kLooser;
      EXPECT_TRUE(Says(ApplyRequest(backing, request), kSuidRefused));
      break;
    case 1:
      if (request.nosuid == FlagRequest::kLooser) backing.nosuid = false;
      backing.nodev = true;
      request.nodev = FlagRequest::kLooser;
      EXPECT_TRUE(Says(ApplyRequest(backing, request), kDevRefused));
      break;
    default:
      if (request.nosuid == FlagRequest::kLooser) backing.nosuid = false;
      if (request.nodev == FlagRequest::kLooser) backing.nodev = false;
      backing.noexec = true;
      request.noexec = FlagRequest::kLooser;
      EXPECT_TRUE(Says(ApplyRequest(backing, request), kExecRefused));
      break;
  }
}

}  // namespace
}  // namespace dcfs
