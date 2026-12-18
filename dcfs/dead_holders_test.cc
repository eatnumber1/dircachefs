// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dead_holders.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/fake_proc.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;

// The flags fdinfo prints for an O_WRONLY open with the kernel's O_LARGEFILE
// (0100000 in include/uapi/asm-generic/fcntl.h), which glibc's O_LARGEFILE
// on a 64-bit system (0) does not name.
constexpr int kLargefileWriteOnly = 0100001;
// chosen: numbers that stand for themselves in the fake /proc below.
constexpr uint64_t kDeadMountId = 30;
constexpr uint64_t kOtherMountId = 31;
constexpr uint32_t kGeneration = 9;
constexpr pid_t kHolder = 10;
constexpr pid_t kOther = 11;
constexpr pid_t kLaterHolder = 12;
constexpr pid_t kExited = 9;
constexpr int kFd = 3;
constexpr uint64_t kNode = 2;
constexpr uint64_t kOtherNode = 5;
// A nodeid above 2^32, so that both halves count.
constexpr uint64_t kHighNode = 0x100000002;

TEST(ParseFdInfoTest, ReadsTheFlagsInOctalAndTheMountId) {
  EXPECT_THAT(
      ParseFdInfo("pos:\t0\nflags:\t0100001\n"
                  "mnt_id:\t42\nino:\t7\n"),
      IsOkAndHolds(::testing::AllOf(Field(&FdInfo::flags, kLargefileWriteOnly),
                                    Field(&FdInfo::mnt_id, uint64_t{42}))));
}

TEST(ParseFdInfoTest, RefusesAMissingOrMalformedLine) {
  for (std::string_view text :
       {"pos:\t0\nmnt_id:\t42\n", "flags:\t02\n", "flags:\t09\nmnt_id:\t1\n",
        "flags:\t02\nmnt_id:\tx\n"}) {
    EXPECT_THAT(ParseFdInfo(text), StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

TEST(ParseFuseHandleTest, ReadsTheNodeidHalvesAndTheGeneration) {
  absl::StatusOr<FuseNode> node =
      ParseFuseHandle(kFuseHandleType, FuseHandleBytes(kHighNode, kGeneration));
  ASSERT_THAT(node, IsOk());
  EXPECT_EQ(node->nodeid, kHighNode);
  EXPECT_EQ(node->generation, kGeneration);
}

TEST(ParseFuseHandleTest, RefusesAnotherType) {
  EXPECT_THAT(ParseFuseHandle(1, FuseHandleBytes(kNode, kGeneration)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseFuseHandle(kFuseHandleType, "12345678"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

FakeFd Open(int flags, uint64_t mnt_id, uint64_t nodeid) {
  return FakeOpen(flags, mnt_id, nodeid, kGeneration);
}

constexpr HeldMount kDead = {.mount_id = kDeadMountId};

TEST(FindDeadHoldersTest, FindsTheWritableOpensOfTheDeadMount) {
  FakeProc proc;
  proc.procs[kHolder][kFd] = Open(O_WRONLY, kDeadMountId, kNode);
  proc.procs[kHolder][kFd + 1] = Open(O_RDWR, kDeadMountId, kOtherNode);
  // Read-only, another mount.
  proc.procs[kOther][kFd] = Open(O_RDONLY, kDeadMountId, kNode);
  proc.procs[kOther][kFd + 1] = Open(O_WRONLY, kOtherMountId, kNode);
  HeldMount mounts[] = {kDead};
  absl::StatusOr<std::vector<DeadHolder>> found = FindDeadHolders(proc, mounts);
  ASSERT_THAT(found, IsOk());
  ASSERT_EQ(found->size(), 2u);
  EXPECT_EQ((*found)[0].pid, kHolder);
  EXPECT_EQ((*found)[0].fd, kFd);
  EXPECT_EQ((*found)[0].node.nodeid, kNode);
  EXPECT_EQ((*found)[0].node.generation, kGeneration);
  EXPECT_EQ((*found)[1].node.nodeid, kOtherNode);
}

// A process that exited, or a descriptor closed, between the reads, and a
// read that fails otherwise or returns what is not a FUSE handle: each is
// skipped, the rest still found.
TEST(FindDeadHoldersTest, SkipsWhatVanishedOrCannotBeRead) {
  FakeProc proc;
  proc.gone = {kExited};
  std::map<int, FakeFd> &fds = proc.procs[kHolder];
  int fd = kFd;
  fds[fd++] = FakeFd{.fdinfo_errno = ENOENT};
  fds[fd++] = FakeFd{.fdinfo_errno = EACCES};
  fds[fd++] = FakeFd{.fdinfo = "garbage"};
  FakeFd handle_gone = Open(O_WRONLY, kDeadMountId, kNode);
  handle_gone.handle_errno = ENOENT;
  fds[fd++] = handle_gone;
  FakeFd handle_refused = Open(O_WRONLY, kDeadMountId, kNode);
  handle_refused.handle_errno = EOPNOTSUPP;
  fds[fd++] = handle_refused;
  FakeFd not_fuse = Open(O_WRONLY, kDeadMountId, kNode);
  not_fuse.handle_type = 1;
  fds[fd++] = not_fuse;
  FakeFd link_gone = Open(O_WRONLY, kDeadMountId, kNode);
  link_gone.link_errno = ENOENT;
  fds[fd++] = link_gone;
  FakeFd link_refused = Open(O_WRONLY, kDeadMountId, kNode);
  link_refused.link_errno = EIO;
  fds[fd++] = link_refused;
  proc.procs[kLaterHolder][kFd] = Open(O_WRONLY, kDeadMountId, kOtherNode);
  HeldMount mounts[] = {kDead};
  EXPECT_THAT(FindDeadHolders(proc, mounts),
              IsOkAndHolds(ElementsAre(Field(&DeadHolder::pid, kLaterHolder))));
}

// F1584: the fdinfo of a file that no path reaches (an epoll's, whose
// read takes the mutex an EPOLL_CTL_ADD holds while it waits for the
// daemon's FUSE_POLL; a socket's) is never read; a path too long for its
// link text (ENAMETOOLONG) is still a path.
TEST(FindDeadHoldersTest, ReadsTheFdinfoOfFilesReachedByAPathOnly) {
  FakeProc proc;
  FakeFd epoll = Open(O_RDWR, kDeadMountId, kNode);
  epoll.link = "anon_inode:[eventpoll]";
  proc.procs[kOther][kFd] = epoll;
  FakeFd socket = Open(O_RDWR, kDeadMountId, kNode);
  socket.link = "socket:[7]";
  proc.procs[kOther][kFd + 1] = socket;
  FakeFd long_path = Open(O_WRONLY, kDeadMountId, kOtherNode);
  long_path.link_errno = ENAMETOOLONG;
  proc.procs[kHolder][kFd] = long_path;
  HeldMount mounts[] = {kDead};
  EXPECT_THAT(FindDeadHolders(proc, mounts),
              IsOkAndHolds(ElementsAre(Field(&DeadHolder::pid, kHolder))));
  EXPECT_THAT(proc.fdinfo_reads, ElementsAre(::testing::Pair(kHolder, kFd)));
}

TEST(FindDeadHoldersTest, NoMountsMeansNoScan) {
  FakeProc proc;
  proc.pids_errno = EIO;
  EXPECT_THAT(FindDeadHolders(proc, {}), IsOkAndHolds(IsEmpty()));
}

TEST(FindDeadHoldersTest, AnUnlistableProcIsAnError) {
  FakeProc proc;
  proc.pids_errno = EIO;
  HeldMount mounts[] = {kDead};
  EXPECT_THAT(FindDeadHolders(proc, mounts), ::testing::Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
