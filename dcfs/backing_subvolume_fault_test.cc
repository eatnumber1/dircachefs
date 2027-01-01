// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FindSubvolume and SubvolumeParent (the decode of a subvolume's
// nodeid, the plan's slice S5b) when one of their calls fails: each is
// wrapped by its mangled name (--wrap in dcfs/BUILD.bazel, as
// clone_source_test does) and failed on demand with EIO, which comes back
// unchanged: a failure to read is no evidence that the subvolume is gone,
// so it is not turned into ESTALE.

#include <fcntl.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/backing_fixture.h"
#include "dcfs/testonly/btrfs_source_fixture.h"
#include "dcfs/testonly/list_and_probe.h"
#include "fusewire/interrupts.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The wrapped call that fails next, after `skip` of its calls succeed, and
// its errno.
struct Fault {
  std::string_view call;
  int skip = 0;
  int err = EIO;
};
Fault g_fault;

// Whether this call of `call` is the one to fail.
bool FailsNow(std::string_view call) {
  if (g_fault.call != call) return false;
  if (g_fault.skip-- > 0) return false;
  g_fault.call = "";
  return true;
}

// chosen: a tree id at 2^62, the first DeriveSubvolumeIdentity refuses.
constexpr uint64_t kTreeIdPastTheBound = uint64_t{1} << 62;

absl::Status Injected(std::string_view call) {
  return dcfs::ErrnoToStatus(g_fault.err,
                             absl::StrCat(call, " (failed by the test)"));
}

}  // namespace

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<struct statx>
RealStatx(DirFd, std::string_view, int, unsigned int) asm(
    "__real__ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<struct statx>
WrapStatx(DirFd dirfd, std::string_view path, int flags, unsigned int mask) asm(
    "__wrap__ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<struct statx> WrapStatx(DirFd dirfd, std::string_view path,
                                       int flags, unsigned int mask) {
  if (FailsNow("statx")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_"
            "viewIcNS1_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("statx");
  }
  return RealStatx(dirfd, path, flags, mask);
}

// MountFds::Get, a const member: `this` is its argument.
absl::StatusOr<const FileDescriptor *> RealGet(const MountFds *) asm(
    "__real__ZNK4dcfs8MountFds3GetEv");
absl::StatusOr<const FileDescriptor *> WrapGet(const MountFds *mounts) asm(
    "__wrap__ZNK4dcfs8MountFds3GetEv");
absl::StatusOr<const FileDescriptor *> WrapGet(const MountFds *mounts) {
  if (FailsNow("Get")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZNK4dcfs8MountFds3GetEv"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("Get");
  }
  return RealGet(mounts);
}

absl::StatusOr<SubvolumeInfo> RealGetSubvolumeInfo(const FileDescriptor &) asm(
    "__real__ZN4dcfs16GetSubvolumeInfoERKN7bedrock14FileDescriptorE");
absl::StatusOr<SubvolumeInfo>
WrapGetSubvolumeInfo(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs16GetSubvolumeInfoERKN7bedrock14FileDescriptorE");
absl::StatusOr<SubvolumeInfo> WrapGetSubvolumeInfo(const FileDescriptor &fd) {
  if (FailsNow("GetSubvolumeInfo")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs16GetSubvolumeInfoERKN7bedrock14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("GetSubvolumeInfo");
  }
  absl::StatusOr<SubvolumeInfo> info = RealGetSubvolumeInfo(fd);
  if (info.ok() && FailsNow("tree id")) info->tree_id = kTreeIdPastTheBound;
  return info;
}

absl::StatusOr<FileDescriptor>
RealOpenByHandleAt(const FileDescriptor &, const file_handle &, int) asm(
    "__real__ZN7bedrock21BackingOpenByHandleAtERK"
    "NS_14FileDescriptorERK11fi"
    "le_handlei");
absl::StatusOr<FileDescriptor>
WrapOpenByHandleAt(const FileDescriptor &mount, const file_handle &handle, int flags) asm(
    "__wrap__ZN7bedrock21BackingOpenByHandleAtERK"
    "NS_14FileDescriptorERK11fi"
    "le_handlei");
absl::StatusOr<FileDescriptor> WrapOpenByHandleAt(const FileDescriptor &mount,
                                                  const file_handle &handle,
                                                  int flags) {
  if (FailsNow("open_by_handle_at")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock21BackingOpenByHandleAtERKNS_14FileDescriptorE"
            "RK11file_handlei"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("open_by_handle_at");
  }
  return RealOpenByHandleAt(mount, handle, flags);
}

absl::StatusOr<FileDescriptor>
RealOpenat(DirFd, std::string_view, int, mode_t) asm(
    "__real__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor>
WrapOpenat(DirFd dirfd, std::string_view path, int flags, mode_t mode) asm(
    "__wrap__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor> WrapOpenat(DirFd dirfd, std::string_view path,
                                          int flags, mode_t mode) {
  if (FailsNow("openat")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_string"
            "_viewIcNS1_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("openat");
  }
  return RealOpenat(dirfd, path, flags, mode);
}

absl::StatusOr<FileHandle> RealFromFd(const FileDescriptor &) asm(
    "__real__ZN4dcfs10FileHandle6FromFdERKN7bedrock14FileDescriptorE");
absl::StatusOr<FileHandle> WrapFromFd(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs10FileHandle6FromFdERKN7bedrock14FileDescriptorE");
absl::StatusOr<FileHandle> WrapFromFd(const FileDescriptor &fd) {
  if (FailsNow("FromFd")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs10FileHandle6FromFdERKN7bedrock14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("FromFd");
  }
  return RealFromFd(fd);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Field;

class SubvolumeFaultTest : public BtrfsSourceTest {
 protected:
  void TearDown() override {
    g_fault = Fault{};
    BtrfsSourceTest::TearDown();
  }

  // The errno of a decode of `id` whose `skip`+1th call of `call` fails
  // with `err`.
  int FindErrnoFailing(InodeId id, std::string_view call, int skip = 0,
                       int err = EIO) {
    g_fault = Fault{.call = call, .skip = skip, .err = err};
    int got = FindErrno(id);
    EXPECT_EQ(g_fault.call, "") << call << " was not called";
    return got;
  }
};

struct FailedCall {
  std::string_view name;
  std::string_view call;
  // The calls of it that work first.
  int skip;
  int err;
  // The errno the decode answers.
  int returned;
};

class SubvolumeFailedCallTest : public SubvolumeFaultTest,
                                public testing::WithParamInterface<FailedCall> {
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SubvolumeFailedCallTest, IsReturned) {
  EXPECT_EQ(FindErrnoFailing(StubId(Boundary()), GetParam().call,
                             GetParam().skip, GetParam().err),
            GetParam().returned);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SubvolumeFailedCallTest,
    testing::Values(
        FailedCall{"TheMountFdNotFound", "Get", 0, EIO, EIO},

        // The decode's statx calls, in order: SOURCE's, the subvolume root's,
        // its "..".
        FailedCall{"TheSourcesStatx", "statx", 0, EIO, EIO},
        FailedCall{"TheRootsStatx", "statx", 1, EIO, EIO},
        FailedCall{"TheHoldersStatx", "statx", 2, EIO, EIO},
        FailedCall{"GetSubvolumeInfo", "GetSubvolumeInfo", 0, EIO, EIO},

        // A tree id DeriveSubvolumeIdentity refuses (2^62 up, past the
        // subvolume nodeids) is its ENOTSUP. btrfs hands none out; the wrap
        // reports one.
        FailedCall{"ATreeIdPastTheBound", "tree id", 0, EIO, ENOTSUP},

        // Only ESTALE from open_by_handle_at and ENOENT from ".." mean the
        // subvolume is not below SOURCE: a descriptor table that is full
        // (EMFILE) says nothing of it, and comes back as it is, so an NFS
        // client does not drop a live subvolume's handle.
        FailedCall{"OpenByHandleAt", "open_by_handle_at", 0, EMFILE, EMFILE},
        FailedCall{"TheHoldersOpen", "openat", 0, EMFILE, EMFILE}),
    bedrock::CaseName());

// Every request interrupted (fusewire/interrupts.h).
class AlwaysInterrupted final : public Interrupts {
 public:
  bool Interrupted() override { return true; }
};

// Counts the fills of a parent begun (ParentOf's and SubvolumeParent's).
class ParentLookups final : public ProtocolEvents {
 public:
  void ParentLookupStarted(Context &, Ino) override { ++started; }
  int started = 0;
};

// No interrupt ends a decode, nor the look for a subvolume's parent: each goes
// on to its statx, and tells what that said.
TEST_F(SubvolumeFaultTest, AnInterruptedDecodeIsMade) {
  InodeId id = StubId(Boundary());
  AlwaysInterrupted interrupted;
  ParentLookups lookups;
  static_cast<Request &>(request_).interrupts = &interrupted;
  ctx_.events = &lookups;
  for (bool parent : {false, true}) {
    SCOPED_TRACE(parent ? "SubvolumeParent" : "FindSubvolume");
    g_fault = Fault{.call = "statx"};
    absl::Status status = parent ? Parent(id).status() : Find(id).status();
    EXPECT_EQ(StatusToErrno(status), EIO) << status;
    EXPECT_EQ(g_fault.call, "") << "no statx ran";
    EXPECT_THAT(parent ? Parent(id).status() : Find(id).status(), IsOk());
  }
  EXPECT_EQ(lookups.started, 2);
}

// The parent of a subvolume in a directory is recorded as a row, with its
// handle: a failure to take it comes back.
TEST_F(SubvolumeFaultTest, TheHoldersHandleFailureIsReturned) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir, OpenDirectory(Path("dir")));
  ASSERT_OK_AND_ASSIGN(InodeId id, MakeSubvolume(dir, "sub"));
  g_fault = Fault{.call = "FromFd"};
  EXPECT_EQ(StatusToErrno(Parent(id).status()), EIO);
  EXPECT_EQ(g_fault.call, "");
  EXPECT_THAT(Parent(id), IsOk()) << "once the fault is spent";
}

// So does a pin's, of the stub's root.
TEST_F(SubvolumeFaultTest, ThePinnedRootsHandleFailureIsReturned) {
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeRow stub,
                       GetSubvolume(ctx_, StubId(Boundary())));
  g_fault = Fault{.call = "FromFd"};
  EXPECT_EQ(StatusToErrno(PinBoundary(ctx_, request_, stub).status()), EIO);
  EXPECT_EQ(g_fault.call, "");
  EXPECT_THAT(PinBoundary(ctx_, request_, stub), IsOk())
      << "once the fault is spent";
}

// A pin asks which subvolume a stub's name holds. When that cannot be read
// the failure comes back as it is, and the name is not marked unknown: a
// failure to read is no evidence that the subvolume has moved (as for the
// decode above). The same pin made once the fault is spent succeeds.
TEST_F(SubvolumeFaultTest,
       APinThatCannotIdentifyItsSubvolumeReturnsTheFailure) {
  ASSERT_OK_AND_ASSIGN(InodeId id,
                       SetRefused(ctx_, kRootInode, "boundary",
                                  StatPath(Path("boundary")), Boundary()));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow stub, GetSubvolume(ctx_, id));
  g_fault = Fault{.call = "GetSubvolumeInfo"};
  EXPECT_EQ(StatusToErrno(PinBoundary(ctx_, request_, stub).status()), EIO);
  EXPECT_EQ(g_fault.call, "");
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "boundary"),
              IsOkAndHolds(Field("kind", &LookupResult::kind,
                                 LookupResult::Kind::kRefused)));
  EXPECT_THAT(PinBoundary(ctx_, request_, stub), IsOk())
      << "once the fault is spent";
}

}  // namespace
}  // namespace dcfs
