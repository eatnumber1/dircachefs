// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A FUSE server can put off the kernel's own removal of security.capability,
// which comes before a change of the file, to that change (F1046):
// security/commoncap.c:cap_inode_killpriv takes EOPNOTSUPP for a success, and
// the change's SETATTR comes next, under the same lock of the inode. It must
// know that no removexattr(2) is asking, which gets that answer. An overlayfs
// makes the change again on its upper, in the caller's thread, so the same
// holds under it; eCryptfs does too (fs/ecryptfs/inode.c:ecryptfs_setattr),
// read and not run. Read at Linux v7.3-rc7, v6.18 and v6.12, and run on each.
#include <fcntl.h>
#include <linux/fuse.h>
#include <sched.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr auto kSameUid = static_cast<uid_t>(-1);
constexpr auto kSameGid = static_cast<gid_t>(-1);
constexpr mode_t kPlainMode = 0755;
constexpr mode_t kSetidMode = 06755;

std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// The changes before which the kernel removes the capability.
enum class Change : uint8_t {
  kChownToNobodyNew,
  kWrite,
  kFallocate,
  kTruncate,
  kFtruncate,
  kOpenTruncating,
};
constexpr Change kChanges[] = {
    Change::kChownToNobodyNew, Change::kWrite,     Change::kFallocate,
    Change::kTruncate,         Change::kFtruncate, Change::kOpenTruncating,
};

absl::Status Make(Change change, const std::string &file) {
  constexpr off_t kShort = 4;
  if (change == Change::kChownToNobodyNew) {
    return BackingFchownat(DirFd::kCwd, file, kSameUid, kSameGid, 0);
  }
  if (change == Change::kTruncate) return BackingTruncate(file, kShort);
  int truncate = change == Change::kOpenTruncating ? O_TRUNC : 0;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, file, O_WRONLY | truncate));
  switch (change) {
    case Change::kWrite:
      return BackingWrite(fd, "w", 1).status();
    case Change::kFallocate:
      return BackingFallocate(fd, 0, 0, kShort);
    case Change::kFtruncate:
      return BackingFtruncate(fd, kShort);
    case Change::kChownToNobodyNew:
    case Change::kTruncate:
    case Change::kOpenTruncating:
      break;
  }
  return absl::OkStatus();
}

// The SETATTR that `change` sends, as Requests shows it.
std::string_view SetattrOf(Change change) {
  switch (change) {
    case Change::kChownToNobodyNew:
    case Change::kWrite:
    case Change::kFallocate:
      return "SETATTR";
    case Change::kTruncate:
    case Change::kFtruncate:
    case Change::kOpenTruncating:
      break;
  }
  return "SETATTR size kill_suidgid";
}

// A SETATTR, by what it sets.
std::string Describe(const SetattrRequest &setattr) {
  const AttrChanges &set = setattr.changes;
  return absl::StrCat("SETATTR", set.mode ? " mode" : "", set.uid ? " uid" : "",
                      set.gid ? " gid" : "", set.size ? " size" : "",
                      set.kill_suidgid ? " kill_suidgid" : "");
}

// The removals and changes of attributes the server read from the `from`th
// message on. Expects them of one thread: the caller's.
std::string Requests(const RawFuse &fuse, size_t from) {
  std::vector<std::string> requests;
  std::optional<uint32_t> thread;
  for (const DecodedRequest &request : fuse.Decoded(from)) {
    if (const auto *removal = std::get_if<RemovexattrRequest>(&request.body)) {
      requests.push_back(absl::StrCat("REMOVEXATTR ", removal->name));
    } else if (const auto *setattr =
                   std::get_if<SetattrRequest>(&request.body)) {
      requests.push_back(Describe(*setattr));
    } else {
      continue;
    }
    EXPECT_EQ(request.header.pid, thread.value_or(request.header.pid));
    thread = request.header.pid;
  }
  return absl::StrJoin(requests, ", ");
}

// A mount whose file "f" is alice's, of mode `mode`.
absl::StatusOr<std::unique_ptr<RawFuse>> MountAlices(std::string_view name,
                                                     mode_t mode) {
  ASSIGN_OR_RETURN(std::unique_ptr<RawFuse> fuse,
                   RawFuse::Mount(name, {.default_permissions = true,
                                         .handle_killpriv_v2 = true}));
  fuse->SetAccess(kFile, kAliceUid, kAliceGid, mode);
  return fuse;
}

Identity Holder(uid_t uid) { return {.uid = uid, .gid = uid, .groups = {}}; }

// What `call` says, made by `uid`, who holds no capability unless root.
absl::StatusOr<std::string> As(uid_t uid, RawFuse &fuse,
                               absl::FunctionRef<absl::Status()> call) {
  return fuse.Serve([&] {
    return InChild(
        [&]() -> absl::StatusOr<std::string> { return Outcome(call()); },
        Holder(uid));
  });
}

// setcap(8), as root: `file`, which is "f" of `fuse` or an overlayfs's name for
// it, has a capability.
absl::Status GiveCapability(RawFuse &fuse, const std::string &file) {
  return fuse.Serve([&] {
    return BackingSetxattr(file, kCapabilityName, BlobOf(kCapabilityValue), 0);
  });
}

TEST(CapabilityRemovalFactsTest, AChangeGoesOnIfTheRemovalIsNotSupported) {
  for (mode_t mode : {kPlainMode, kSetidMode}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                         MountAlices(absl::StrCat("putoff", mode), mode));
    for (Change change : kChanges) {
      SCOPED_TRACE(absl::StrCat(mode, " ", static_cast<int>(change)));
      // Twice: the answer is not remembered, as ENOSYS is.
      for (int i = 0; i < 2; ++i) {
        ASSERT_THAT(GiveCapability(*fuse, fuse->In("f")), IsOk());
        size_t from = fuse->LogSize();
        EXPECT_THAT(
            As(kAliceUid, *fuse, [&] { return Make(change, fuse->In("f")); }),
            IsOkAndHolds("ok"));
        EXPECT_EQ(Requests(*fuse, from),
                  absl::StrCat("REMOVEXATTR security.capability, ",
                               SetattrOf(change)));
      }
    }
  }
}

// The capability never outlives a change made through an overlayfs, though the
// removal the overlayfs passes on is not supported. How many removals come
// before the SETATTR, or after it for a write, is the overlayfs's own.
TEST(CapabilityRemovalFactsTest, AChangeThroughAnOverlayfsSendsTheSetattrToo) {
  for (mode_t mode : {kPlainMode, kSetidMode}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                         MountAlices(absl::StrCat("upperfs", mode), mode));
    std::string merged = absl::StrCat(TestTmp(), "/merged", mode);
    ASSERT_THAT(MountOverlayOn(*fuse, merged), IsOk());
    std::string file = absl::StrCat(merged, "/f");
    for (Change change : kChanges) {
      SCOPED_TRACE(absl::StrCat(mode, " ", static_cast<int>(change)));
      for (int i = 0; i < 2; ++i) {
        ASSERT_THAT(GiveCapability(*fuse, file), IsOk());
        size_t from = fuse->LogSize();
        EXPECT_THAT(As(kAliceUid, *fuse, [&] { return Make(change, file); }),
                    IsOkAndHolds("ok"));
        std::string requests = Requests(*fuse, from);
        EXPECT_THAT(requests,
                    ::testing::StartsWith("REMOVEXATTR security.capability, "));
        EXPECT_FALSE(fuse->HasCapability(kFile)) << requests;
      }
    }
    // The overlayfs refuses these itself, as every filesystem.
    ASSERT_THAT(GiveCapability(*fuse, file), IsOk());
    for (uid_t uid : {kAliceUid, kBobUid}) {
      size_t from = fuse->LogSize();
      EXPECT_THAT(As(uid, *fuse,
                     [&] { return BackingRemovexattr(file, kCapabilityName); }),
                  IsOkAndHolds("EPERM"));
      EXPECT_EQ(Requests(*fuse, from), "");
    }
    // Of a chown to nobody new a non-owner is refused only the set-id bits.
    EXPECT_THAT(As(kBobUid, *fuse,
                   [&] { return Make(Change::kChownToNobodyNew, file); }),
                IsOkAndHolds(mode == kSetidMode ? "EPERM" : "ok"));
    EXPECT_EQ(fuse->HasCapability(kFile), mode == kSetidMode);
    EXPECT_THAT(fuse->Serve([&] { return BackingUmount2(merged, 0); }), IsOk());
  }
}

// A chown that natively the owner's check refuses comes to the server all the
// same, which has to refuse it: bob owns nothing here.
TEST(CapabilityRemovalFactsTest, ANonOwnersChownSendsTheRemovalAndTheChange) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       MountAlices("bobs", kSetidMode));
  ASSERT_THAT(GiveCapability(*fuse, fuse->In("f")), IsOk());
  size_t from = fuse->LogSize();
  EXPECT_THAT(
      As(kBobUid, *fuse,
         [&] { return Make(Change::kChownToNobodyNew, fuse->In("f")); }),
      IsOkAndHolds("ok"));
  EXPECT_EQ(Requests(*fuse, from), "REMOVEXATTR security.capability, SETATTR");
}

// Why not EPERM: it is the change's own outcome, a write's too.
TEST(CapabilityRemovalFactsTest, AnotherErrorOfTheRemovalFailsTheChange) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       MountAlices("eperm", kSetidMode));
  for (Change change : kChanges) {
    SCOPED_TRACE(static_cast<int>(change));
    ASSERT_THAT(GiveCapability(*fuse, fuse->In("f")), IsOk());
    fuse->OnNext(FUSE_REMOVEXATTR, [&](const RequestHeader &header) {
      fuse->Fail(header.unique, ReplyError::Of<EPERM>());
      return true;
    });
    size_t from = fuse->LogSize();
    EXPECT_THAT(
        As(kAliceUid, *fuse, [&] { return Make(change, fuse->In("f")); }),
        IsOkAndHolds("EPERM"));
    EXPECT_EQ(Requests(*fuse, from), "REMOVEXATTR security.capability");
  }
}

// So a REMOVEXATTR of it for a caller without CAP_SETFCAP is no
// removexattr(2), the owner's neither; root's is one, and gets the answer.
TEST(CapabilityRemovalFactsTest, ARemovexattrComesFromAHolderOfCapSetfcap) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       MountAlices("setfcap", kSetidMode));
  ASSERT_THAT(GiveCapability(*fuse, fuse->In("f")), IsOk());
  auto remove = [&] {
    return BackingRemovexattr(fuse->In("f"), kCapabilityName);
  };
  size_t from = fuse->LogSize();
  EXPECT_THAT(As(kAliceUid, *fuse, remove), IsOkAndHolds("EPERM"));
  EXPECT_THAT(As(kBobUid, *fuse, remove), IsOkAndHolds("EPERM"));
  EXPECT_EQ(Requests(*fuse, from), "");
  EXPECT_THAT(As(0, *fuse, remove), IsOkAndHolds("EOPNOTSUPP"));
  EXPECT_EQ(Requests(*fuse, from), "REMOVEXATTR security.capability");
}

// The holder may be of any user namespace that maps the file's owner and group
// (kernel/capability.c:capable_wrt_inode_uidgid): one who lacks it in the
// initial namespace alone has not been shown to lack it.
TEST(CapabilityRemovalFactsTest, ANamespacesHolderSendsARemovexattrToo) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       MountAlices("nsholder", kSetidMode));
  ASSERT_THAT(GiveCapability(*fuse, fuse->In("f")), IsOk());
  auto remove_in = [&](uid_t root_outside) {
    return As(0, *fuse, [&]() -> absl::Status {
      ASSIGN_OR_RETURN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(root_outside));
      RETURN_IF_ERROR(syscalls::setns(userns, CLONE_NEWUSER));
      return BackingRemovexattr(fuse->In("f"), kCapabilityName);
    });
  };
  size_t from = fuse->LogSize();
  EXPECT_THAT(remove_in(kBobUid), IsOkAndHolds("EPERM"));
  EXPECT_EQ(Requests(*fuse, from), "");
  EXPECT_THAT(remove_in(kAliceUid), IsOkAndHolds("EOPNOTSUPP"));
  EXPECT_EQ(Requests(*fuse, from), "REMOVEXATTR security.capability");
}

}  // namespace
}  // namespace dcfs
