// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A FUSE mount made by mount(2) in a mount namespace of its own, kept as a
// detached clone (open_tree) and attached last (move_mount): the facts a
// start that leaves nothing when it fails rests on (row F1453). It is
// mount(2), not fsopen and fsconfig, because fsconfig takes no string of 256
// bytes or more (fs/fsopen.c:SYSCALL_DEFINE5(fsconfig)), and a source may be
// longer. The kernel sends FUSE_INIT as it makes the superblock
// (fs/fuse/inode.c:fuse_fill_super), before the attach; the close of a clone
// never attached unmounts it (fs/namespace.c:dissolve_on_fput), which ends
// the connection (fs/fuse/inode.c:fuse_sb_destroy); the attach asks the
// server nothing (fs/namespace.c:do_move_mount). Each step runs on the thread
// that would have to answer, so a request it waited for would hang the test.
// Kernel citations are path:symbol, read at Linux v6.12, v6.18 and v7.3-rc7;
// the test runs on 6.12, 6.18 and the latest kernel.
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/clone_namespace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr std::string_view kSource = "detached-source";
// chosen: libfuse's default buffer, room for the largest request.
constexpr size_t kRequestBuffer = 1 << 20;

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// A FUSE mount that is attached nowhere, and the device that serves it.
struct Detached {
  FileDescriptor device;
  FileDescriptor mount;
};

// Not blocking: a read that finds no request says EAGAIN.
absl::StatusOr<FileDescriptor> OpenDevice() {
  return BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR | O_NONBLOCK);
}

// The data of dcfs's mount(2): its own options (dcfs/main.cc), then the
// device's.
std::string MountData(const FileDescriptor &device) {
  return absl::StrCat("default_permissions,allow_other,",
                      FuseMountData(device));
}

// `at` is a directory; nothing is mounted there outside the namespace, which
// is gone with its own mount when this returns.
absl::StatusOr<Detached> MountDetachedFuse(std::string_view at,
                                           uint64_t flags = 0,
                                           std::string_view source = kSource) {
  ASSIGN_OR_RETURN(FileDescriptor device, OpenDevice());
  std::string data = MountData(device);
  auto mount_and_clone = [&](ReadFdLink) -> absl::StatusOr<FileDescriptor> {
    RETURN_IF_ERROR(BackingMount(std::string(source).c_str(), at, "fuse.dcfs",
                                 flags, data.c_str()));
    return syscalls::open_tree(DirFd::kCwd, at, OPEN_TREE_CLONE);
  };
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   InPrivateMountNamespace(mount_and_clone));
  return Detached{.device = std::move(device), .mount = std::move(mount)};
}

// The mount's device number, asked of its descriptor for nothing else
// (fs/fuse/dir.c:fuse_update_get_attr sends no request for an empty mask).
absl::StatusOr<uint32_t> ConnectionOf(const FileDescriptor &mount) {
  ASSIGN_OR_RETURN(struct statx root,
                   BackingStatx(mount, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC,
                                /*mask=*/0));
  EXPECT_EQ(root.stx_dev_major, 0);
  return root.stx_dev_minor;
}

std::string Lives(const FileDescriptor &fusectl, uint32_t connection) {
  return Result(BackingFstatat(fusectl, absl::StrCat(connection)).status());
}

// The opcode of the next request, or the errno of the read.
std::string NextRequest(const FileDescriptor &device, uint64_t *unique) {
  std::vector<char> buffer(kRequestBuffer);
  absl::StatusOr<size_t> size =
      BackingRead(device, buffer.data(), buffer.size());
  if (!size.ok()) return Result(size.status());
  auto header = Load<fuse_in_header>(std::span<const char>(buffer));
  *unique = header.unique;
  return absl::StrCat("opcode ", header.opcode);
}

absl::Status AnswerInit(const FileDescriptor &device, uint64_t unique) {
  struct Reply {
    fuse_out_header header;
    fuse_init_out init;
  } reply = {};
  reply.header = {.len = sizeof(Reply), .error = 0, .unique = unique};
  reply.init.major = FUSE_KERNEL_VERSION;
  reply.init.minor = FUSE_KERNEL_MINOR_VERSION;
  return BackingWrite(device, &reply, sizeof(reply)).status();
}

// Reads FUSE_INIT of `mount` and answers it; no other request follows.
void Serve(const Detached &made) {
  uint64_t unique = 0;
  ASSERT_EQ(NextRequest(made.device, &unique),
            absl::StrCat("opcode ", static_cast<int>(FUSE_INIT)));
  ASSERT_THAT(AnswerInit(made.device, unique), IsOk());
  ASSERT_EQ(NextRequest(made.device, &unique), "EAGAIN");
}

// Onto the directory `at` is open on, or what is mounted over it.
absl::Status AttachTo(const FileDescriptor &mount, const FileDescriptor &at) {
  return syscalls::move_mount(
      mount, "", at, "", MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_EMPTY_PATH);
}

absl::StatusOr<FileDescriptor> Hold(std::string_view at) {
  return BackingOpenat(DirFd::kCwd, at, O_PATH | O_DIRECTORY);
}

absl::Status Attach(const FileDescriptor &mount, std::string_view at) {
  ASSIGN_OR_RETURN(FileDescriptor held, Hold(at));
  return AttachTo(mount, held);
}

// mountinfo's line of the mount at `at`, without its ids, its device number
// and its mount point: what is the same for two mounts made alike. Empty if
// nothing is mounted there.
absl::StatusOr<std::string> LineAt(std::string_view at) {
  constexpr size_t kMountPoint = 4;
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kMountPoint || fields[kMountPoint] != at) continue;
    return absl::StrJoin(
        std::span<std::string_view>(fields).subspan(kMountPoint + 1), " ");
  }
  return "";
}

absl::StatusOr<std::string> MakeMountPoint(std::string_view name) {
  std::string path = absl::StrCat(TestTmp(), "/", name);
  RETURN_IF_ERROR(Mkdir(path));
  return path;
}

TEST(DetachedMountFactsTest, InitIsSentAndAnsweredWithNothingAttached) {
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("init"));
  ASSERT_OK_AND_ASSIGN(std::string before, ReadMountinfo());
  ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
  EXPECT_THAT(ReadMountinfo(), IsOkAndHolds(before));
  Serve(made);
  EXPECT_THAT(ReadMountinfo(), IsOkAndHolds(before));
}

// Before and after the INIT is answered. fusectl names the connection by the
// same number (fs/fuse/control.c:fuse_ctl_add_conn).
TEST(DetachedMountFactsTest, TheDeviceNumberIsToldWithNoRequest) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("number"));
  ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
  ASSERT_OK_AND_ASSIGN(uint32_t connection, ConnectionOf(made.mount));
  EXPECT_EQ(Lives(fusectl, connection), "ok");
  Serve(made);
  EXPECT_THAT(ConnectionOf(made.mount), IsOkAndHolds(connection));
  uint64_t unique = 0;
  EXPECT_EQ(NextRequest(made.device, &unique), "EAGAIN");
}

TEST(DetachedMountFactsTest, AMountClosedUnattachedLeavesNothing) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("closed"));
  for (bool served : {false, true}) {
    ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
    ASSERT_OK_AND_ASSIGN(uint32_t connection, ConnectionOf(made.mount));
    if (served) Serve(made);
    ASSERT_EQ(Lives(fusectl, connection), "ok") << served;
    ASSERT_THAT(made.mount.Close(), IsOk());
    EXPECT_EQ(Lives(fusectl, connection), "ENOENT") << served;
    uint64_t unique = 0;
    EXPECT_EQ(NextRequest(made.device, &unique), "ENODEV") << served;
  }
}

// A device number is one mount's until the last descriptor of the mount is
// closed, attached or not: it is taken as the superblock is made, the lowest
// free one (fs/super.c:get_anon_bdev), and is free again only once the
// superblock is shut down (fs/super.c:kill_anon_super), which no open
// descriptor of the mount allows. So no other start uses the lock file's name
// of a start that holds its mount (dcfs/umount_helper.cc,
// PublishDaemonFiles). That the third mount gets the first one's number shows
// that the second had another because the first was held.
TEST(DetachedMountFactsTest, TheDeviceNumberIsKeptUntilTheLastClose) {
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("kept"));
  ASSERT_OK_AND_ASSIGN(Detached first, MountDetachedFuse(at));
  ASSERT_OK_AND_ASSIGN(uint32_t number, ConnectionOf(first.mount));
  ASSERT_OK_AND_ASSIGN(FileDescriptor kept, syscalls::dup(first.mount));
  ASSERT_THAT(first.mount.Close(), IsOk());
  // The end of the connection does not free it either.
  ASSERT_THAT(first.device.Close(), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(Detached second, MountDetachedFuse(at));
    EXPECT_THAT(ConnectionOf(second.mount),
                IsOkAndHolds(::testing::Ne(number)));
  }
  ASSERT_THAT(kept.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(Detached third, MountDetachedFuse(at));
  EXPECT_THAT(ConnectionOf(third.mount), IsOkAndHolds(number));
}

// A failure inside the namespace, after the mount and before the clone, and a
// process killed there: the namespace goes, and the mount with it.
TEST(DetachedMountFactsTest, AMountLeftInTheNamespaceGoesWithIt) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("inside"));
  ASSERT_OK_AND_ASSIGN(std::string before, ReadMountinfo());
  for (bool killed : {false, true}) {
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    auto &[mine, theirs] = ends;
    ASSERT_OK_AND_ASSIGN(FileDescriptor device, OpenDevice());
    std::string data = MountData(device);
    auto mount_and_fail = [&](ReadFdLink) -> absl::StatusOr<FileDescriptor> {
      RETURN_IF_ERROR(BackingMount("inside", at, "fuse.dcfs", 0, data.c_str()));
      ASSIGN_OR_RETURN(
          struct statx root,
          BackingStatx(DirFd::kCwd, at, AT_STATX_DONT_SYNC, /*mask=*/0));
      uint32_t connection = root.stx_dev_minor;
      RETURN_IF_ERROR(
          syscalls::send(theirs, &connection, sizeof(connection), MSG_NOSIGNAL)
              .status());
      if (killed) RETURN_IF_ERROR(syscalls::kill(syscalls::getpid(), SIGKILL));
      return absl::CancelledError("after the mount");
    };
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      absl::Status failed = InPrivateMountNamespace(mount_and_fail).status();
      // The child is alive, and its mount gone already, only if not killed.
      uint32_t connection = 0;
      if (!absl::IsCancelled(failed) ||
          !BackingRead(mine, &connection, sizeof(connection)).ok()) {
        syscalls::_exit(1);
      }
      syscalls::_exit(Lives(fusectl, connection) == "ENOENT" ? 0 : 2);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
    if (killed) {
      EXPECT_TRUE(WIFSIGNALED(wait_status)) << wait_status;
      uint32_t connection = 0;
      ASSERT_THAT(BackingRead(mine, &connection, sizeof(connection)),
                  IsOkAndHolds(sizeof(connection)));
      EXPECT_EQ(Lives(fusectl, connection), "ENOENT");
    } else {
      EXPECT_EQ(wait_status, 0);
    }
    EXPECT_THAT(ReadMountinfo(), IsOkAndHolds(before)) << killed;
  }
}

// The attach runs on the serving thread and sends nothing. A descriptor kept
// after it makes the mount busy, so it is closed before anyone may unmount.
TEST(DetachedMountFactsTest, TheAttachAsksNothingAndAKeptDescriptorIsBusy) {
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("attach"));
  ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
  Serve(made);
  ASSERT_THAT(Attach(made.mount, at), IsOk());
  uint64_t unique = 0;
  EXPECT_EQ(NextRequest(made.device, &unique), "EAGAIN");
  EXPECT_EQ(Result(BackingUmount2(at, 0)), "EBUSY");
  ASSERT_THAT(made.mount.Close(), IsOk());
  EXPECT_THAT(LineAt(at), IsOkAndHolds(::testing::Not("")));
  EXPECT_EQ(NextRequest(made.device, &unique), "EAGAIN");
  EXPECT_THAT(BackingUmount2(at, 0), IsOk());
  EXPECT_EQ(NextRequest(made.device, &unique), "ENODEV");
}

// The mount table shows the same line for the mount mount(2) makes in place
// and for the clone of one: the flags, the options and the source, also one
// that fsconfig would refuse for its length.
TEST(DetachedMountFactsTest, TheMountTableShowsWhatMountShows) {
  constexpr size_t kLongSource = 1000;  // chosen: over 255, under a page
  struct Case {
    std::string_view name;
    uint64_t flags = 0;
    std::string source = std::string(kSource);
  };
  for (const Case &c :
       {Case{.name = "plain"}, Case{.name = "ro", .flags = MS_RDONLY},
        Case{.name = "strict", .flags = MS_NOSUID | MS_NODEV | MS_NOEXEC},
        Case{.name = "long", .source = std::string(kLongSource, 's')}}) {
    ASSERT_OK_AND_ASSIGN(std::string by_mount,
                         MakeMountPoint(absl::StrCat("by_mount_", c.name)));
    ASSERT_OK_AND_ASSIGN(std::string by_attach,
                         MakeMountPoint(absl::StrCat("by_attach_", c.name)));
    ASSERT_OK_AND_ASSIGN(FileDescriptor device, OpenDevice());
    std::string data = MountData(device);
    ASSERT_THAT(BackingMount(c.source.c_str(), by_mount, "fuse.dcfs", c.flags,
                             data.c_str()),
                IsOk());
    ASSERT_OK_AND_ASSIGN(Detached made,
                         MountDetachedFuse(by_attach, c.flags, c.source));
    ASSERT_THAT(Attach(made.mount, by_attach), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string expected, LineAt(by_mount));
    EXPECT_NE(expected, "") << c.name;
    EXPECT_THAT(LineAt(by_attach), IsOkAndHolds(expected)) << c.name;
    ASSERT_THAT(made.mount.Close(), IsOk());
    EXPECT_THAT(BackingUmount2(by_attach, 0), IsOk());
    EXPECT_THAT(BackingUmount2(by_mount, 0), IsOk());
  }
}

// In a shared tree the attach reaches the tree's peer, as mount(2) does.
TEST(DetachedMountFactsTest, AnAttachInASharedTreePropagates) {
  ASSERT_OK_AND_ASSIGN(std::string tree, MakeMountPoint("tree"));
  ASSERT_OK_AND_ASSIGN(std::string peer, MakeMountPoint("peer"));
  ASSERT_THAT(BackingMount("tmpfs", tree, "tmpfs", 0, nullptr), IsOk());
  ASSERT_THAT(BackingMount("", tree, "", MS_SHARED, nullptr), IsOk());
  ASSERT_THAT(BackingMount(tree.c_str(), peer, "", MS_BIND, nullptr), IsOk());
  for (bool detached : {false, true}) {
    std::string name = detached ? "/detached" : "/mounted";
    std::string at = absl::StrCat(tree, name);
    ASSERT_THAT(Mkdir(at), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor device, OpenDevice());
    if (detached) {
      ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
      EXPECT_THAT(LineAt(absl::StrCat(peer, name)), IsOkAndHolds(""));
      ASSERT_THAT(Attach(made.mount, at), IsOk());
      device = std::move(made.device);
    } else {
      std::string data = MountData(device);
      ASSERT_THAT(BackingMount("s", at, "fuse.dcfs", 0, data.c_str()), IsOk());
    }
    EXPECT_THAT(LineAt(at), IsOkAndHolds(::testing::HasSubstr(" shared:")));
    EXPECT_THAT(LineAt(absl::StrCat(peer, name)),
                IsOkAndHolds(::testing::HasSubstr(" shared:")))
        << detached;
    EXPECT_THAT(BackingUmount2(at, 0), IsOk());
    EXPECT_THAT(LineAt(absl::StrCat(peer, name)), IsOkAndHolds("")) << detached;
  }
  EXPECT_THAT(BackingUmount2(peer, 0), IsOk());
  EXPECT_THAT(BackingUmount2(tree, 0), IsOk());
}

// A mount point held from before: what is mounted over it meanwhile is
// attached to, as by mount(2) at its path; one removed meanwhile refuses the
// attach, and the clone then goes with its descriptor.
TEST(DetachedMountFactsTest, AHeldMountPointIsWhatIsAttachedTo) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("held"));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor held, Hold(at));
    ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
    ASSERT_THAT(BackingMount("over", at, "tmpfs", 0, nullptr), IsOk());
    ASSERT_THAT(AttachTo(made.mount, held), IsOk());
    ASSERT_THAT(made.mount.Close(), IsOk());
    ASSERT_THAT(held.Close(), IsOk());
    // The topmost first: FUSE's end is the first unmount's.
    EXPECT_THAT(BackingUmount2(at, 0), IsOk());
    uint64_t unique = 0;
    EXPECT_EQ(NextRequest(made.device, &unique), "ENODEV");
    EXPECT_THAT(BackingUmount2(at, 0), IsOk());
    EXPECT_THAT(LineAt(at), IsOkAndHolds(""));
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor held, Hold(at));
  ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
  ASSERT_OK_AND_ASSIGN(uint32_t connection, ConnectionOf(made.mount));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, at, AT_REMOVEDIR), IsOk());
  EXPECT_EQ(Result(AttachTo(made.mount, held)), "ENOENT");
  EXPECT_EQ(Lives(fusectl, connection), "ok");
  ASSERT_THAT(made.mount.Close(), IsOk());
  EXPECT_EQ(Lives(fusectl, connection), "ENOENT");
}

// A mount sent over a socket lives while it is on its way; whoever takes it
// attaches it, and if its receiver goes without taking it, nothing is left.
TEST(DetachedMountFactsTest, AMountOnASocketIsAttachedByItsReceiverOrGoes) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string at, MakeMountPoint("sent"));
  for (bool taken : {true, false}) {
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    auto &[receiver, sender] = ends;
    ASSERT_OK_AND_ASSIGN(Detached made, MountDetachedFuse(at));
    ASSERT_OK_AND_ASSIGN(uint32_t connection, ConnectionOf(made.mount));
    Serve(made);
    std::array<std::byte, 1> byte = {};
    std::array<const FileDescriptor *, 1> sent = {&made.mount};
    ASSERT_THAT(Sendmsg(sender, byte, sent), IsOkAndHolds(byte.size()));
    ASSERT_THAT(made.mount.Close(), IsOk());
    ASSERT_THAT(sender.Close(), IsOk());
    ASSERT_EQ(Lives(fusectl, connection), "ok") << taken;
    if (taken) {
      ASSERT_OK_AND_ASSIGN(ReceivedMessage message, Recvmsg(receiver, byte, 1));
      ASSERT_EQ(message.fds.size(), 1);
      ASSERT_THAT(Attach(message.fds[0], at), IsOk());
      ASSERT_THAT(message.fds[0].Close(), IsOk());
      EXPECT_EQ(Lives(fusectl, connection), "ok");
      EXPECT_THAT(BackingUmount2(at, 0), IsOk());
    }
    ASSERT_THAT(receiver.Close(), IsOk());
    EXPECT_EQ(Lives(fusectl, connection), "ENOENT") << taken;
  }
}

}  // namespace
}  // namespace dcfs
