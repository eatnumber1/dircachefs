// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Setuid, setgid and file capabilities through dcfs where the answer turns on
// capabilities rather than on ids: the daemon's own (one without every
// capability, one in a child user namespace) and a caller's in its user
// namespace. Each case runs natively, with dcfs out of the loop, and through
// the mount; where they differ, the case pins the difference that
// docs/design.md, "Caller credentials", lists as a price. The cases
// credentials_test.cc's tables cannot express live here.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>  // FS_IOC_*, FS_*_FL, struct fsxattr
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <linux/prctl.h>
#include <linux/quota.h>
#include <sched.h>
// include-cleaner looks for SIGXFSZ in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/acl_naming.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/trim_label_probes.h"
#include "test/qemu/guest/user_namespace.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";

// The backing directory (on the test's disk) and, inside it, the directory
// dcfs never touches.
const std::string &Src() {
  static const absl::NoDestructor<std::string> kSrc(
      absl::StrCat(TestTmp(), "/src"));
  return *kSrc;
}
const std::string &Native() {
  static const absl::NoDestructor<std::string> kNative(
      absl::StrCat(Src(), "/native"));
  return *kNative;
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// The users credentials_test.cc names (guest.h): alice in group kSharedGroup,
// bob outside it.
Identity Alice() {
  return {
      .uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid, kSharedGroup}};
}
Identity Bob() { return {.uid = kBobUid, .gid = kBobGid, .groups = {kBobGid}}; }

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data,
// include/uapi/linux/capability.h:63-69 (Linux v7.3-rc7)).
vfs_cap_data FileCapability() {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return capability;
}

absl::Status SetFileCapability(std::string_view path) {
  vfs_cap_data capability = FileCapability();
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// `path`'s mode in octal, setuid and setgid included, and whether it carries
// FileCapability(): "4666 cap", or the errno of reading it ("4666 ENODATA").
std::string ModeAndCapability(std::string_view path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Outcome(st.status());
  vfs_cap_data want = FileCapability();
  vfs_cap_data got{};
  absl::StatusOr<size_t> n =
      BackingGetxattr(path, "security.capability", &got, sizeof(got));
  std::string capability;
  if (!n.ok()) {
    capability = Outcome(n.status());
  } else {
    capability = *n == sizeof(want) &&
                         std::bit_cast<std::array<char, sizeof(want)>>(got) ==
                             std::bit_cast<std::array<char, sizeof(want)>>(want)
                     ? "cap"
                     : "another capability";
  }
  return absl::StrFormat("%o %s", st->st_mode & kModeBits, capability);
}

// A file at `path` with contents, owned by `uid`:`gid`, of mode `mode`.
absl::Status MakeFile(std::string_view path, uid_t uid, gid_t gid,
                      mode_t mode) {
  RETURN_IF_ERROR(WriteFile(path, "test-data\n"));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, uid, gid, 0));
  return syscalls::chmod(path, mode);
}

// The caller appends a line to `path`: a write.
absl::Status Append(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_APPEND));
  return BackingWrite(fd, "x\n", 2).status();
}

// chown(path, -1, -1).
absl::Status ChownNothing(std::string_view path) {
  return BackingFchownat(DirFd::kCwd, path, static_cast<uid_t>(-1),
                         static_cast<gid_t>(-1), 0);
}

// What StartDcfsMount of `spec` says: its error, or "mounted" (and then it
// is unmounted).
absl::StatusOr<std::string> StartOutcome(MountSpec spec) {
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount =
      StartDcfsMount(std::move(spec));
  if (!mount.ok()) return absl::StrCat(mount.status());
  RETURN_IF_ERROR((*mount)->Unmount());
  return std::string("mounted");
}

// Removes the cache database `db`, with SQLite's -wal and -shm beside it
// (https://sqlite.org/tempfiles.html), once its daemon is gone: /cache is in
// the guest's initramfs, in memory, so a database left there takes memory
// from every test after it. A file already absent is fine: SQLite removes
// the -wal at its last close, and a refused start makes no database.
void RemoveCacheDb(std::string_view db) {
  for (std::string_view suffix : {"", "-wal", "-shm", "-recorded"}) {
    std::string path = absl::StrCat(db, suffix);
    absl::Status removed = syscalls::unlink(path);
    EXPECT_TRUE(removed.ok() || StatusToErrno(removed) == ENOENT)
        << path << ": " << removed;
  }
}

// A mount of an empty directory of its own, for a daemon the test starts
// beside the environment's. Its cache database is removed (RemoveCacheDb)
// when this dies, so it must outlive the daemon.
class SpareMount {
 public:
  static absl::StatusOr<std::unique_ptr<SpareMount>> Make(
      std::string_view name) {
    MountSpec spec{.source = absl::StrCat(TestTmp(), "/", name, "_src"),
                   .mountpoint = absl::StrCat(TestTmp(), "/", name, "_mnt"),
                   .cache_db = absl::StrCat("/cache/", name, ".db")};
    RETURN_IF_ERROR(Mkdir(spec.source));
    RETURN_IF_ERROR(Mkdir(spec.mountpoint));
    return std::unique_ptr<SpareMount>(new SpareMount(std::move(spec)));
  }

  ~SpareMount() { RemoveCacheDb(spec_.cache_db); }
  SpareMount(const SpareMount &) = delete;
  SpareMount &operator=(const SpareMount &) = delete;
  SpareMount(SpareMount &&) = delete;
  SpareMount &operator=(SpareMount &&) = delete;

  const MountSpec &spec() const { return spec_; }

 private:
  explicit SpareMount(MountSpec spec) : spec_(std::move(spec)) {}

  MountSpec spec_;
};

// bob's chown(path, -1, -1) of root's setuid file with security.capability,
// in a group bob is not in. Natively it fails with EPERM before the
// capability is touched: setuid's removal is a mode change (notify_change),
// which setattr_prepare refuses a non-owner (fs/attr.c) before it removes
// the capability. Through the mount
// fuse_setattr drops that mode change first (fs/fuse/dir.c), so
// setattr_prepare removes the capability with a REMOVEXATTR (all Linux
// v7.3-rc7), which dcfs puts off to the SETATTR that follows.
TEST(CallerCapabilitiesTest, ANonOwnersChownFailsAndLeavesTheCapability) {
  for (const std::string &path :
       {Path(Native(), "capchown"), Path(kMnt, "capchown")}) {
    ASSERT_THAT(MakeFile(path, 0, 2000, 04666), IsOk());
    ASSERT_THAT(SetFileCapability(path), IsOk());
  }
  auto chown_as_bob = [](std::string path) {
    absl::StatusOr<std::string> chowned = InChild(
        [&]() -> absl::StatusOr<std::string> {
          return Outcome(ChownNothing(path));
        },
        Bob());
    return absl::StrCat(chowned.ok() ? *chowned : Outcome(chowned.status()),
                        " ", ModeAndCapability(path));
  };
  EXPECT_EQ(chown_as_bob(Path(Native(), "capchown")), "EPERM 4666 cap");
  EXPECT_EQ(chown_as_bob(Path(kMnt, "capchown")), "EPERM 4666 cap");
  EXPECT_EQ(ModeAndCapability(Path(Src(), "capchown")), "4666 cap");
}

// A user cannot mount: mount.dcfs refuses to start as anyone but root, and
// says so first, before what else a user lacks (dcfs/main.cc's RequireRoot).
TEST(CallerCapabilitiesTest, MountDcfsRefusesAUser) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("user"));
  const MountSpec &spec = spare->spec();
  EXPECT_THAT(InChild([&] { return StartOutcome(spec); }, Bob()),
              IsOkAndHolds(HasSubstr("mount.dcfs must run as root")));
}

// The root of a child user namespace passes the root check, but its
// capabilities, and those its callers' /proc entries show, count only in that
// namespace: mount.dcfs refuses to start (dcfs/main.cc's
// RequireInitUserNamespace).
TEST(CallerCapabilitiesTest, MountDcfsRefusesAChildUserNamespace) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("userns"));
  const MountSpec &spec = spare->spec();
  EXPECT_THAT(InUserNamespace("0 0 1", [&] { return StartOutcome(spec); }),
              IsOkAndHolds(HasSubstr("must run in the init user namespace")));
}

// -N would mount in another mount namespace, which dcfs does not do: the
// helper refuses it as a usage error before it forks (dcfs/main.cc's
// CheckMountRequest).
TEST(CallerCapabilitiesTest, MountDcfsRefusesTheNamespaceOption) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("optn"));
  MountSpec spec = spare->spec();
  spec.helper_flags = {"-N", "1"};
  EXPECT_THAT(StartOutcome(spec),
              IsOkAndHolds(HasSubstr("Option -N is not supported")));
}

// A daemon in a pid namespace of its own whose /proc is still the outer
// namespace's would look a caller's pid up as another process's (FUSE sends
// pids in the daemon's namespace, /proc names them in its own): mount.dcfs
// refuses to start (russ, 2026-12-11: "Refuse to start unless /proc/self is
// the daemon's own pid."). The daemon is the first process of the namespace
// this child unshares.
TEST(CallerCapabilitiesTest, MountDcfsRefusesAProcOfAnotherPidNamespace) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("pidns_proc"));
  const MountSpec &spec = spare->spec();
  EXPECT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                // A mount namespace of its own too, private, so that a mount
                // left by a failed run dies with this child: once the
                // daemon, the namespace's first process, is gone, no
                // `umount -l` can be forked into it.
                RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWPID | CLONE_NEWNS));
                RETURN_IF_ERROR(BackingMount(nullptr, "/", nullptr,
                                             MS_REC | MS_PRIVATE, nullptr));
                return StartOutcome(spec);
              }),
              IsOkAndHolds(HasSubstr("not this pid namespace's")));
}

// A daemon whose bounding set lacks a capability, which an exec as root then
// leaves out of its permitted and effective sets, would serve its callers
// without it: mount.dcfs refuses to start and names it (backing.cc's
// RequireFullPrivileges; docs/design.md, "Caller credentials"). CAP_FSETID
// and CAP_SYS_PTRACE dcfs uses itself; CAP_MKNOD and CAP_SYS_RESOURCE a
// root caller's backing calls carry (a device's mknod, ext4's reserve).
TEST(CallerCapabilitiesTest, MountDcfsRefusesADaemonWithoutEveryCapability) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("notfull"));
  const MountSpec &spec = spare->spec();
  struct Dropped {
    int cap;
    std::string_view name;
  };
  for (Dropped dropped :
       {Dropped{.cap = CAP_FSETID, .name = "CAP_FSETID"},
        Dropped{.cap = CAP_SYS_PTRACE, .name = "CAP_SYS_PTRACE"},
        Dropped{.cap = CAP_MKNOD, .name = "CAP_MKNOD"},
        Dropped{.cap = CAP_SYS_RESOURCE, .name = "CAP_SYS_RESOURCE"}}) {
    EXPECT_THAT(
        InChild([&]() -> absl::StatusOr<std::string> {
          RETURN_IF_ERROR(syscalls::prctl<PR_CAPBSET_DROP>(dropped.cap));
          return StartOutcome(spec);
        }),
        IsOkAndHolds(HasSubstr(
            absl::StrCat("lacks ", dropped.name, " (effective, permitted)"))));
  }
}

// Nor without the event by which dcfs waits for a caller to sleep in its system
// call (ContextSwitches), as a kernel without CONFIG_PERF_EVENTS answers.
TEST(CallerCapabilitiesTest, MountDcfsRefusesAKernelWithoutPerfEvents) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("noperf"));
  EXPECT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                RETURN_IF_ERROR(RefuseSyscall(SYS_perf_event_open, std::nullopt,
                                              ENOSYS, 0));
                return StartOutcome(spare->spec());
              }),
              IsOkAndHolds(HasSubstr("CONFIG_PERF_EVENTS")));
}

volatile std::sig_atomic_t g_told_of_its_limit = 0;

// What each call that makes a file larger than the caller's limit of a file's
// size (RLIMIT_FSIZE) gives in `dir`, and the caller of it: "<call> <errno>",
// with " SIGXFSZ" if it was sent that.
absl::StatusOr<std::string> PastTheCallersLimit(std::string_view dir) {
  constexpr off_t kLimit = 1 << 16;
  std::string path = Path(dir, "limited");
  RETURN_IF_ERROR(WriteFile(path, std::string(kLimit, 'x')));
  return InChild([&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor from, syscalls::open(path, O_RDONLY));
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
    RETURN_IF_ERROR(syscalls::sigaction(
        SIGXFSZ, [](int /*signal*/) { g_told_of_its_limit = 1; }));
    RETURN_IF_ERROR(syscalls::setrlimit(
        RLIMIT_FSIZE, {.rlim_cur = kLimit, .rlim_max = kLimit}));
    std::string done;
    auto note = [&done](std::string_view call, const absl::Status &status) {
      absl::StrAppend(&done, call, " ", Outcome(status),
                      g_told_of_its_limit != 0 ? " SIGXFSZ, " : ", ");
      g_told_of_its_limit = 0;
    };
    note("pwrite", BackingPwrite(fd, "x", 1, kLimit).status());
    note("ftruncate", BackingFtruncate(fd, kLimit + 1));
    note("truncate", BackingTruncate(path, kLimit + 1));
    note("fallocate", BackingFallocate(fd, 0, 0, kLimit + 1));
    note("copy_file_range",
         BackingCopyFileRange(from, 0, fd, kLimit, 1, 0).status());
    note("ftruncate to the limit", BackingFtruncate(fd, kLimit));
    return done;
  });
}

// dcfs started under a limit of a file's size (`ulimit -f`, LimitFSIZE=) lifts
// it: a program without one makes a larger file, where the kernel would else
// kill the daemon (fs/attr.c:inode_newsize_ok, Linux v6.18). A program's own
// limit holds as natively.
// No proof: tried tools/kernel_proof, which has the limit in each call of its
// own, but not the daemon that the signal ends, its start, nor the FUSE side
// (fs/fuse/file.c), which looks at the program's limit before it asks dcfs.
TEST(CallerCapabilitiesTest, OnlyAProgramsOwnLimitOfAFilesSizeHoldsIt) {
  constexpr off_t kLimit = off_t{8} << 20;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SpareMount> spare,
                       SpareMount::Make("limited"));
  const MountSpec &spec = spare->spec();
  EXPECT_THAT(
      InChild([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::setrlimit(
            RLIMIT_FSIZE, {.rlim_cur = kLimit, .rlim_max = kLimit}));
        ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                         StartDcfsMount(spec));
        RETURN_IF_ERROR(syscalls::setrlimit(
            RLIMIT_FSIZE,
            {.rlim_cur = RLIM_INFINITY, .rlim_max = RLIM_INFINITY}));
        std::string path = Path(spec.mountpoint, "large");
        RETURN_IF_ERROR(WriteFile(path));
        std::string done = Outcome(BackingTruncate(path, 2 * kLimit));
        ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
        absl::StrAppend(&done, " ",
                        Outcome(BackingFallocate(fd, 0, 0, 3 * kLimit)));
        fd = FileDescriptor();
        ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
        absl::StrAppend(&done, " ", st.st_size / kLimit);
        RETURN_IF_ERROR(mount->Unmount());
        return done;
      }),
      IsOkAndHolds("ok ok 3"));
  constexpr std::string_view kPast =
      "pwrite EFBIG SIGXFSZ, ftruncate EFBIG SIGXFSZ, truncate EFBIG SIGXFSZ, "
      "fallocate EFBIG SIGXFSZ, copy_file_range EFBIG SIGXFSZ, "
      "ftruncate to the limit ok, ";
  EXPECT_THAT(PastTheCallersLimit(Native()), IsOkAndHolds(kPast));
  EXPECT_THAT(PastTheCallersLimit(kMnt), IsOkAndHolds(kPast));
}

// The root of a user namespace that maps a file's owner (0) and group (2000),
// outside that group, holds CAP_FSETID there but not in the init namespace.
// Natively its truncate and write keep setgid (in_group_or_capable's
// capable_wrt_inode_uidgid, fs/attr.c:42 and fs/inode.c:3040 (Linux
// v7.3-rc7)) and lose setuid; through dcfs they must do the same (F846, russ,
// 2026-11-10: "Fix dcfs to match"), though the kernel's FUSE flag and dcfs's
// /proc check see only the init namespace's CAP_FSETID.
TEST(CallerCapabilitiesTest, ANamespacedCapFsetidHolderKeepsSetgidThroughDcfs) {
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    ASSERT_THAT(MakeFile(Path(dir, "userns-truncate"), 0, 2000, 02666), IsOk());
    ASSERT_THAT(MakeFile(Path(dir, "userns-write"), 0, 2000, 06666), IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(
          "0 0 1\n2000 2000 1\n",
          [&]() -> absl::StatusOr<std::string> {
            std::string done;
            for (std::string_view dir : {std::string_view(Native()), kMnt}) {
              absl::StrAppend(
                  &done,
                  Outcome(BackingTruncate(Path(dir, "userns-truncate"), 4)),
                  " ", Outcome(Append(Path(dir, "userns-write"))), " ");
            }
            return done;
          }),
      IsOkAndHolds("ok ok ok ok "));
  for (std::string_view name : {"userns-truncate", "userns-write"}) {
    EXPECT_EQ(ModeAndCapability(Path(Native(), name)), "2666 ENODATA") << name;
    EXPECT_EQ(ModeAndCapability(Path(kMnt, name)), "2666 ENODATA") << name;
    EXPECT_EQ(ModeAndCapability(Path(Src(), name)), "2666 ENODATA") << name;
  }
}

// The kernel's rule needs the inode's owner mapped as well as its group
// (capable_wrt_inode_uidgid, kernel/capability.c:490-497 (Linux v7.3-rc7)):
// a namespace that maps only group 2000 and root has no CAP_FSETID over a
// file of uid 1000, natively or through dcfs, and loses setgid on both.
TEST(CallerCapabilitiesTest, ANamespaceNotMappingTheOwnerLosesSetgid) {
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    ASSERT_THAT(MakeFile(Path(dir, "userns-owner-truncate"), 1000, 2000, 02777),
                IsOk());
    ASSERT_THAT(MakeFile(Path(dir, "userns-owner-write"), 1000, 2000, 06777),
                IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(
          "0 0 1\n2000 2000 1\n",
          [&]() -> absl::StatusOr<std::string> {
            std::string done;
            for (std::string_view dir : {std::string_view(Native()), kMnt}) {
              absl::StrAppend(
                  &done,
                  Outcome(
                      BackingTruncate(Path(dir, "userns-owner-truncate"), 4)),
                  " ", Outcome(Append(Path(dir, "userns-owner-write"))), " ");
            }
            return done;
          }),
      IsOkAndHolds("ok ok ok ok "));
  for (std::string_view name :
       {"userns-owner-truncate", "userns-owner-write"}) {
    EXPECT_EQ(ModeAndCapability(Path(Native(), name)), "777 ENODATA") << name;
    EXPECT_EQ(ModeAndCapability(Path(kMnt, name)), "777 ENODATA") << name;
    EXPECT_EQ(ModeAndCapability(Path(Src(), name)), "777 ENODATA") << name;
  }
}

// An O_TRUNC open reaches dcfs as the truncate's SETATTR (dcfs leaves
// FUSE_CAP_ATOMIC_O_TRUNC off), so the namespaced holder keeps setgid there
// too.
TEST(CallerCapabilitiesTest,
     ANamespacedCapFsetidHolderKeepsSetgidOnAnOTruncOpen) {
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    ASSERT_THAT(MakeFile(Path(dir, "userns-otrunc"), 0, 2000, 02666), IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(
          "0 0 1\n2000 2000 1\n",
          [&]() -> absl::StatusOr<std::string> {
            std::string done;
            for (std::string_view dir : {std::string_view(Native()), kMnt}) {
              done += Outcome(
                  syscalls::open(Path(dir, "userns-otrunc"), O_WRONLY | O_TRUNC)
                      .status());
              done += ' ';
            }
            return done;
          }),
      IsOkAndHolds("ok ok "));
  EXPECT_EQ(ModeAndCapability(Path(Native(), "userns-otrunc")), "2666 ENODATA");
  EXPECT_EQ(ModeAndCapability(Path(kMnt, "userns-otrunc")), "2666 ENODATA");
  EXPECT_EQ(ModeAndCapability(Path(Src(), "userns-otrunc")), "2666 ENODATA");
}

// An object unlinked with no open file, held only by an O_PATH descriptor
// (which sends no OPEN), is one of dcfs's removed objects; a truncate of it
// by path through /proc/self/fd arrives as a SETATTR by nodeid, which dcfs
// serves through the descriptor it kept. The namespaced holder keeps setgid
// there as natively.
TEST(CallerCapabilitiesTest,
     ANamespacedHolderKeepsSetgidOnATruncateOfARemovedObject) {
  std::vector<FileDescriptor> held;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string path = Path(dir, "userns-removed");
    ASSERT_THAT(MakeFile(path, 0, 2000, 06666), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(path, O_PATH));
    held.push_back(std::move(fd));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
  }
  EXPECT_THAT(
      InUserNamespace("0 0 1\n2000 2000 1\n",
                      [&]() -> absl::StatusOr<std::string> {
                        std::string done;
                        for (const FileDescriptor &fd : held) {
                          done += Outcome(BackingTruncate(ProcFdPath(fd), 4));
                          done += ' ';
                        }
                        return done;
                      }),
      IsOkAndHolds("ok ok "));
  for (size_t i = 0; i < held.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held[i]));
    EXPECT_EQ(st.st_mode & kModeBits, 02666u) << (i == 0 ? "native" : "mount");
  }
}

// A file unlinked while root holds it open stays a live inode with open
// files, so it is served like any other (it retires to dcfs's removed objects
// only at its last release): the namespaced holder's ftruncate through the
// inherited descriptor keeps setgid there as well.
TEST(CallerCapabilitiesTest, ANamespacedHolderKeepsSetgidOnAnUnlinkedOpenFile) {
  std::vector<FileDescriptor> held;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string path = Path(dir, "userns-unlinked");
    ASSERT_THAT(MakeFile(path, 0, 2000, 06666), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(path, O_WRONLY | O_APPEND));
    held.push_back(std::move(fd));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
  }
  EXPECT_THAT(InUserNamespace("0 0 1\n2000 2000 1\n",
                              [&]() -> absl::StatusOr<std::string> {
                                std::string done;
                                for (const FileDescriptor &fd : held) {
                                  done += Outcome(BackingFtruncate(fd, 4));
                                  done += ' ';
                                }
                                return done;
                              }),
              IsOkAndHolds("ok ok "));
  for (size_t i = 0; i < held.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held[i]));
    EXPECT_EQ(st.st_mode & kModeBits, 02666u) << (i == 0 ? "native" : "mount");
  }
}

// The umask of InChildHolding's child: the usual one, group and others
// without write.
constexpr mode_t kUmask = 022;

// What `fn` returns, run in a child as `as` that holds exactly the
// capabilities `caps`, effective and permitted, as `setpriv --reuid --regid
// --init-groups --inh-caps --ambient-caps` would leave a program it runs. The
// saved uid stays 0: a change that leaves no id 0 empties the permitted set
// unless PR_SET_KEEPCAPS is set (capabilities(7), "Effect of user ID changes
// on capabilities"), and syscalls::prctl takes PR_CAPBSET_DROP alone. The
// fsuid is `as.uid` all the same, which is what the FUSE request carries and
// what the kernel's checks ask. The umask is 022, so that what it creates has
// the same mode wherever the test runs.
absl::StatusOr<std::string> InChildHolding(
    const Identity &as, std::span<const int> caps,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  return InChild([&]() -> absl::StatusOr<std::string> {
    syscalls::umask(kUmask);
    RETURN_IF_ERROR(syscalls::setresgid(as.gid, as.gid, as.gid));
    RETURN_IF_ERROR(syscalls::setgroups(as.groups));
    RETURN_IF_ERROR(syscalls::setresuid(as.uid, as.uid, 0));
    syscalls::CapabilitySets sets;
    for (int cap : caps) {
      sets.effective.Add(cap);
      sets.permitted.Add(cap);
    }
    RETURN_IF_ERROR(syscalls::capset(sets));
    return fn();
  });
}

// `path`'s owner, group and mode bits ("1000:1000 444"), or the errno of its
// lstat.
std::string Owner(std::string_view path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrFormat("%d:%d %o", st->st_uid, st->st_gid,
                         st->st_mode & kModeBits);
}

// Owner(path), with the size.
std::string OwnerAndSize(std::string_view path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrFormat("%s size=%d", Owner(path), st->st_size);
}

// OwnerAndSize(path), with the modification time's seconds.
std::string OwnerSizeMtime(std::string_view path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Outcome(st.status());
  return absl::StrFormat("%s mtime=%d", OwnerAndSize(path), st->st_mtim.tv_sec);
}

// The one user.k value the test sets.
constexpr uint8_t kXattrValue[] = {'v'};
// Room for reading it back.
constexpr size_t kXattrValueMax = 16;

absl::Status SetUserXattr(std::string_view path) {
  return BackingSetxattr(path, "user.k", kXattrValue, 0);
}

// Owner(path), and the value of its xattr `name` or the errno of reading it.
std::string OwnerAndXattr(std::string_view path, std::string_view name) {
  char value[kXattrValueMax] = {};
  absl::StatusOr<size_t> n = BackingGetxattr(path, name, value, sizeof(value));
  return absl::StrCat(Owner(path), " ", name, "=",
                      n.ok() ? std::string(value, *n) : Outcome(n.status()));
}

std::string OwnerAndUserXattr(std::string_view path) {
  return OwnerAndXattr(path, "user.k");
}

std::string OwnerAndTrustedXattr(std::string_view path) {
  return OwnerAndXattr(path, "trusted.k");
}

// A directory at `path` owned by `uid`:`gid`, of mode `mode`.
absl::Status MakeDir(std::string_view path, uid_t uid, gid_t gid, mode_t mode) {
  RETURN_IF_ERROR(Mkdir(path));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, uid, gid, 0));
  return syscalls::chmod(path, mode);
}

// Times that no file made by the test has: 1 and 2 seconds after the epoch.
constexpr struct timespec kExplicitTimes[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                               {.tv_sec = 2, .tv_nsec = 0}};

// The overflow uid, nobody's (/proc/sys/kernel/overflowuid's default): an
// owner other than alice, bob and root.
constexpr uid_t kNobody = 65534;
// The modes of what HeldCapabilityCases makes.
constexpr mode_t kReadOnly = 0444;
constexpr mode_t kOwnerWrites = 0644;
constexpr mode_t kOwnerOnly = 0600;
constexpr mode_t kNobodyWrites = 0555;
constexpr mode_t kSticky = 01777;
constexpr mode_t kAnyoneWrites = 0777;
constexpr mode_t kDirMode = 0755;
// A length shorter than MakeFile's contents, "test-data\n", and the bytes
// of it a read takes ("test").
constexpr off_t kShorter = 4;
constexpr size_t kReadSize = 4;

// What a HeldCapabilityCase makes, as root: a file of `uid`:`gid` of mode
// `mode`, or with `dir`, a directory, and in it the file "f" of
// `entry_uid`:`entry_uid` of mode kOwnerWrites unless that is nullopt.
// `user_xattr` puts user.k=v on the base itself.
struct Made {
  uid_t uid;
  gid_t gid;
  mode_t mode;
  bool dir = false;
  std::optional<uid_t> entry_uid = std::nullopt;
  bool user_xattr = false;
};

absl::Status Make(const Made &made, std::string_view base) {
  if (made.dir) {
    RETURN_IF_ERROR(MakeDir(base, made.uid, made.gid, made.mode));
    if (made.entry_uid.has_value()) {
      RETURN_IF_ERROR(MakeFile(Path(base, "f"), *made.entry_uid,
                               *made.entry_uid, kOwnerWrites));
    }
  } else {
    RETURN_IF_ERROR(MakeFile(base, made.uid, made.gid, made.mode));
  }
  if (made.user_xattr) RETURN_IF_ERROR(SetUserXattr(base));
  return absl::OkStatus();
}

// Owner of base's entry "f".
std::string EntryOwner(std::string_view base) { return Owner(Path(base, "f")); }

// The owners of base's entries "f" and "g".
std::string EntryOwners(std::string_view base) {
  return absl::StrCat(Owner(Path(base, "f")), " g=", Owner(Path(base, "g")));
}

absl::StatusOr<std::string> ChownToNobody(std::string_view base) {
  return Outcome(
      BackingFchownat(DirFd::kCwd, base, kNobody, static_cast<gid_t>(-1), 0));
}

absl::StatusOr<std::string> ExplicitTimes(std::string_view base) {
  return Outcome(BackingUtimensat(DirFd::kCwd, base, kExplicitTimes, 0));
}

// One operation by alice holding some capabilities, in base `base`: a file,
// or a directory and its entry "f".
struct HeldCapabilityCase {
  std::string name;
  std::vector<int> caps;
  Made made;
  // The operation, as alice holding `caps`: its outcome, and whatever it
  // reads back itself.
  absl::StatusOr<std::string> (*op)(std::string_view base);
  // What is left afterwards, read as root.
  std::string (*state)(std::string_view base);
  // The outcome and the state, natively; through the mount they must be the
  // same, and in the backing directory the state too.
  std::string want;
};

std::vector<HeldCapabilityCase> HeldCapabilityCases() {
  return {
      // Main's cases (a) and (b): CAP_CHOWN gives the caller's own file away.
      {.name = "chown_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kReadOnly},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:1000 444"},
      {.name = "fchown_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kReadOnly},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(base, O_RDONLY));
         std::string chowned = Outcome(BackingFchownat(
             fd, "", kNobody, static_cast<gid_t>(-1), AT_EMPTY_PATH));
         ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
         return absl::StrCat(chowned, " fstat=", st.st_uid);
       },
       .state = Owner,
       .want = "ok fstat=65534 65534:1000 444"},
      // Without the capability neither may: the control.
      {.name = "chown_no_caps",
       .caps = {},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kReadOnly},
       .op = ChownToNobody,
       .state = Owner,
       .want = "EPERM 1000:1000 444"},
      {.name = "chown_others_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:0 644"},
      // CAP_FOWNER: explicit times and a mode on root's file.
      {.name = "utimes_cap_fowner",
       .caps = {CAP_FOWNER},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = ExplicitTimes,
       .state = OwnerSizeMtime,
       .want = "ok 0:0 644 size=10 mtime=2"},
      {.name = "utimes_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = ExplicitTimes,
       .state = Owner,
       .want = "EPERM 0:0 644"},
      {.name = "chmod_cap_fowner",
       .caps = {CAP_FOWNER},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::chmod(base, kOwnerOnly));
       },
       .state = Owner,
       .want = "ok 0:0 600"},
      // CAP_FOWNER: bob's entry in root's sticky directory, neither of which
      // alice owns.
      {.name = "sticky_unlink_cap_fowner",
       .caps = {CAP_FOWNER},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kSticky,
                .dir = true,
                .entry_uid = kBobUid},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::unlink(Path(base, "f")));
       },
       .state = EntryOwner,
       .want = "ok ENOENT"},
      // CAP_DAC_OVERRIDE: changes to root's directory of mode 0555 and to
      // root's files.
      {.name = "create_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kNobodyWrites, .dir = true},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::open(Path(base, "f"),
                                       O_CREAT | O_WRONLY | O_EXCL,
                                       kOwnerWrites)
                            .status());
       },
       .state = EntryOwner,
       .want = "ok 1000:1000 644"},
      {.name = "mkdir_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kNobodyWrites, .dir = true},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::mkdir(Path(base, "f"), kDirMode));
       },
       .state = EntryOwner,
       .want = "ok 1000:1000 755"},
      {.name = "symlink_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kNobodyWrites, .dir = true},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingSymlinkat("t", DirFd::kCwd, Path(base, "f")));
       },
       .state = EntryOwner,
       .want = "ok 1000:1000 777"},
      {.name = "unlink_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kNobodyWrites,
                .dir = true,
                .entry_uid = 0},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::unlink(Path(base, "f")));
       },
       .state = EntryOwner,
       .want = "ok ENOENT"},
      {.name = "rename_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kNobodyWrites,
                .dir = true,
                .entry_uid = 0},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingRenameat2(DirFd::kCwd, Path(base, "f"),
                                         DirFd::kCwd, Path(base, "g"), 0));
       },
       .state = EntryOwners,
       .want = "ok ENOENT g=0:0 644"},
      {.name = "truncate_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingTruncate(base, kShorter));
       },
       .state = OwnerAndSize,
       .want = "ok 0:0 644 size=4"},
      {.name = "write_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kReadOnly},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(Append(base));
       },
       .state = OwnerAndSize,
       .want = "ok 0:0 444 size=12"},
      {.name = "utimes_now_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingUtimensat(DirFd::kCwd, base, nullptr, 0));
       },
       .state = Owner,
       .want = "ok 0:0 644"},
      {.name = "setxattr_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(SetUserXattr(base));
       },
       .state = OwnerAndUserXattr,
       .want = "ok 0:0 644 user.k=v"},
      {.name = "removexattr_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites, .user_xattr = true},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingRemovexattr(base, "user.k"));
       },
       .state = OwnerAndUserXattr,
       .want = "ok 0:0 644 user.k=ENODATA"},
      // CAP_DAC_READ_SEARCH: a read of root's file of mode 0.
      {.name = "read_cap_dac_read_search",
       .caps = {CAP_DAC_READ_SEARCH},
       .made = {.uid = 0, .gid = 0, .mode = 0},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(base, O_RDONLY));
         char buf[kReadSize] = {};
         ASSIGN_OR_RETURN(size_t n, BackingRead(fd, buf, sizeof(buf)));
         return absl::StrCat("ok ", std::string_view(buf, n));
       },
       .state = Owner,
       .want = "ok test 0:0 0"},
  };
}

// The modes of what SetIdCases makes: a setuid and setgid file that its group
// may execute, one that its group may not, one anyone may write as well, a
// setgid directory anyone may write, and the mode alice asks a create in it
// for.
constexpr mode_t kSetIdExec = 06755;
constexpr mode_t kSetIdNoGroupExec = 06745;
constexpr mode_t kSetIdAnyoneWrites = 06777;
constexpr mode_t kSetgidDir = 02777;
constexpr mode_t kSetgidCreate = 02755;

absl::StatusOr<std::string> CreateSetgid(std::string_view base) {
  return Outcome(syscalls::open(Path(base, "f"), O_CREAT | O_WRONLY | O_EXCL,
                                kSetgidCreate)
                     .status());
}

std::vector<HeldCapabilityCase> SetIdCases() {
  return {
      // A chown always removes setuid, and setgid where the group may
      // execute, whoever the caller is; setgid without group execute stays
      // only for a caller in the file's group or holding CAP_FSETID
      // (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)).
      {.name = "chown_setid_own_group_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kSetIdExec},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:1000 755"},
      {.name = "chown_setid_others_group_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = kAliceUid, .gid = 0, .mode = kSetIdExec},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:0 755"},
      {.name = "chown_setgid_no_exec_others_group_cap_chown",
       .caps = {CAP_CHOWN},
       .made = {.uid = kAliceUid, .gid = 0, .mode = kSetIdNoGroupExec},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:0 745"},
      {.name = "chown_setgid_no_exec_others_group_cap_chown_fsetid",
       .caps = {CAP_CHOWN, CAP_FSETID},
       .made = {.uid = kAliceUid, .gid = 0, .mode = kSetIdNoGroupExec},
       .op = ChownToNobody,
       .state = Owner,
       .want = "ok 65534:0 2745"},
      {.name = "write_setid_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kSetIdAnyoneWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(Append(base));
       },
       .state = OwnerAndSize,
       .want = "ok 0:0 777 size=12"},
      {.name = "write_setid_cap_fsetid",
       .caps = {CAP_FSETID},
       .made = {.uid = 0, .gid = 0, .mode = kSetIdAnyoneWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(Append(base));
       },
       .state = OwnerAndSize,
       .want = "ok 0:0 6777 size=12"},
      // Root's setgid directory of group 0, which alice is not in.
      {.name = "create_in_setgid_dir_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kSetgidDir, .dir = true},
       .op = CreateSetgid,
       .state = EntryOwner,
       .want = "ok 1000:0 755"},
      {.name = "create_in_setgid_dir_cap_fsetid",
       .caps = {CAP_FSETID},
       .made = {.uid = 0, .gid = 0, .mode = kSetgidDir, .dir = true},
       .op = CreateSetgid,
       .state = EntryOwner,
       .want = "ok 1000:0 2755"},
      {.name = "mkdir_in_setgid_dir_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kSetgidDir, .dir = true},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(syscalls::mkdir(Path(base, "f"), kDirMode));
       },
       .state = EntryOwner,
       .want = "ok 1000:0 2755"},
  };
}

absl::StatusOr<std::string> LinkFToG(std::string_view base) {
  return Outcome(BackingLinkat(DirFd::kCwd, Path(base, "f"), DirFd::kCwd,
                               Path(base, "g"), 0));
}

absl::StatusOr<std::string> SetTrustedXattr(std::string_view base) {
  return Outcome(BackingSetxattr(base, "trusted.k", kXattrValue, 0));
}

// /dev/null's device number, 1:3.
constexpr unsigned int kNullMajor = 1;
constexpr unsigned int kNullMinor = 3;

absl::StatusOr<std::string> MknodNull(std::string_view base) {
  return Outcome(BackingMknodat(DirFd::kCwd, Path(base, "f"),
                                S_IFCHR | kOwnerWrites,
                                makedev(kNullMajor, kNullMinor)));
}

std::vector<HeldCapabilityCase> RootOnlyCases() {
  return {
      // A link makes no new inode: the name shares root's file.
      {.name = "link_cap_dac_override",
       .caps = {CAP_DAC_OVERRIDE},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kNobodyWrites,
                .dir = true,
                .entry_uid = 0},
       .op = LinkFToG,
       .state = EntryOwners,
       .want = "ok 0:0 644 g=0:0 644"},
      {.name = "link_no_caps",
       .caps = {},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kNobodyWrites,
                .dir = true,
                .entry_uid = 0},
       .op = LinkFToG,
       .state = EntryOwners,
       .want = "EACCES 0:0 644 g=ENOENT"},
      {.name = "trusted_xattr_cap_sys_admin",
       .caps = {CAP_SYS_ADMIN},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = SetTrustedXattr,
       .state = OwnerAndTrustedXattr,
       .want = "ok 0:0 644 trusted.k=v"},
      {.name = "trusted_xattr_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = SetTrustedXattr,
       .state = OwnerAndTrustedXattr,
       .want = "EPERM 0:0 644 trusted.k=ENODATA"},
      {.name = "file_capability_cap_setfcap",
       .caps = {CAP_SETFCAP},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(SetFileCapability(base));
       },
       .state = ModeAndCapability,
       .want = "ok 644 cap"},
      {.name = "file_capability_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(SetFileCapability(base));
       },
       .state = ModeAndCapability,
       .want = "EPERM 644 ENODATA"},
      {.name = "mknod_cap_mknod",
       .caps = {CAP_MKNOD},
       .made = {.uid = 0, .gid = 0, .mode = kSticky, .dir = true},
       .op = MknodNull,
       .state = EntryOwner,
       .want = "ok 1000:1000 644"},
      {.name = "mknod_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kSticky, .dir = true},
       .op = MknodNull,
       .state = EntryOwner,
       .want = "EPERM ENOENT"},
      // A rename that leaves a whiteout makes an inode, a character device
      // of mode 0 owned by whoever renames (fs/ext4/namei.c:
      // ext4_whiteout_for_rename (Linux v7.3-rc7)); it needs no capability.
      {.name = "rename_whiteout_no_caps",
       .caps = {},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kAnyoneWrites,
                .dir = true,
                .entry_uid = kAliceUid},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(BackingRenameat2(DirFd::kCwd, Path(base, "f"),
                                         DirFd::kCwd, Path(base, "g"),
                                         RENAME_WHITEOUT));
       },
       .state = EntryOwners,
       .want = "ok 1000:1000 0 g=1000:1000 644"},
  };
}

// Cases for the protected_hardlinks and protected_regular sysctls, in root's
// sticky directory that anyone may write.
std::vector<HeldCapabilityCase> ProtectedCases() {
  return {
      // alice may read root's file but not write it: no hard link to it,
      // unless she holds CAP_FOWNER.
      {.name = "protected_link_cap_fowner",
       .caps = {CAP_FOWNER},
       .made =
           {.uid = 0, .gid = 0, .mode = kSticky, .dir = true, .entry_uid = 0},
       .op = LinkFToG,
       .state = EntryOwners,
       .want = "ok 0:0 644 g=0:0 644"},
      {.name = "protected_link_no_caps",
       .caps = {},
       .made =
           {.uid = 0, .gid = 0, .mode = kSticky, .dir = true, .entry_uid = 0},
       .op = LinkFToG,
       .state = EntryOwners,
       .want = "EPERM 0:0 644 g=ENOENT"},
      // An O_CREAT open of bob's file there, which alice could read.
      {.name = "protected_regular_no_caps",
       .caps = {},
       .made = {.uid = 0,
                .gid = 0,
                .mode = kSticky,
                .dir = true,
                .entry_uid = kBobUid},
       .op = [](std::string_view base) -> absl::StatusOr<std::string> {
         return Outcome(
             syscalls::open(Path(base, "f"), O_CREAT | O_RDONLY, kOwnerWrites)
                 .status());
       },
       .state = EntryOwner,
       .want = "EACCES 1001:1001 644"},
  };
}

// As root, allocates past the end of the file at `path` (created if absent)
// every block that statfs(2) shows as available to a caller without
// CAP_SYS_RESOURCE (f_bavail), if any is, so that only root's reserve is left
// free: "available blocks 0, free blocks N".
absl::StatusOr<std::string> FillToTheReserve(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_CREAT | O_WRONLY, kOwnerWrites));
  ASSIGN_OR_RETURN(struct statfs before, BackingFstatfs(fd));
  if (before.f_bavail > 0) {
    ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
    RETURN_IF_ERROR(BackingFallocate(
        fd, 0, st.st_size,
        static_cast<off_t>(before.f_bavail *
                           static_cast<uint64_t>(before.f_bsize))));
  }
  ASSIGN_OR_RETURN(struct statfs after, BackingFstatfs(fd));
  return absl::StrCat("available blocks ", after.f_bavail, ", free blocks ",
                      after.f_bfree > 0 ? "N" : "0");
}

// A write of 4 KiB to a new file at `path`, synced. The size is arbitrary:
// any write past a full disk needs a free block, of whatever size.
constexpr size_t kBlock = 4096;

absl::Status WriteBlock(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_CREAT | O_WRONLY, kOwnerWrites));
  std::string block(kBlock, 'x');
  RETURN_IF_ERROR(BackingWrite(fd, block.data(), block.size()).status());
  return BackingFsync(fd);
}

// The three directories a case runs in: `native` beside the backing
// directory `src`, which a dcfs mount at `mounted` serves.
struct CaseDirs {
  std::string native;
  std::string mounted = {};
  std::string src;
};

// Runs each of `cases` as alice holding its capabilities, natively and
// through the mount, in `dirs` (the environment's mount by default), and
// expects both to give the case's `want` and the backing directory to hold
// what the native run left.
void ExpectAsNatively(const std::vector<HeldCapabilityCase> &cases,
                      const CaseDirs &dirs = {.native = Native(),
                                              .mounted = std::string(kMnt),
                                              .src = Src()}) {
  for (const HeldCapabilityCase &c : cases) {
    SCOPED_TRACE(c.name);
    std::string native = Path(dirs.native, c.name);
    std::string mounted = Path(dirs.mounted, c.name);
    std::string backing = Path(dirs.src, c.name);
    ASSERT_THAT(Make(c.made, native), IsOk());
    ASSERT_THAT(Make(c.made, mounted), IsOk());
    auto run = [&](const std::string &base) {
      absl::StatusOr<std::string> got =
          InChildHolding(Alice(), c.caps, [&] { return c.op(base); });
      return absl::StrCat(got.ok() ? *got : Outcome(got.status()), " ",
                          c.state(base));
    };
    EXPECT_EQ(run(native), c.want) << "natively";
    std::string through = run(mounted);
    EXPECT_EQ(through, c.want) << "through dcfs";
    std::string want_state = c.state(native);
    EXPECT_EQ(c.state(backing), want_state) << "in the backing directory";
  }
}

// The root of a user namespace, there uid 1000 to the init namespace, as a
// rootless container's, changes the mode of a file of another uid of its map
// by its namespace's CAP_FOWNER, also where the file's group is outside the map
// (fs/inode.c:inode_owner_or_capable (Linux v7.3-rc7) asks for the owner
// alone), and not that of a file of a uid outside it.
TEST(CallerCapabilitiesTest, ANamespacedCapFownerHolderChangesTheModeOfItsIds) {
  constexpr uid_t kMapped = 2000;
  constexpr uid_t kUnmapped = 3000;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    ASSERT_THAT(MakeFile(Path(dir, "userns-mapped"), kMapped, 0, kOwnerWrites),
                IsOk());
    ASSERT_THAT(
        MakeFile(Path(dir, "userns-group"), kMapped, kUnmapped, kOwnerWrites),
        IsOk());
    ASSERT_THAT(
        MakeFile(Path(dir, "userns-unmapped"), kUnmapped, 0, kOwnerWrites),
        IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(
          "0 1000 1\n1 2000 1\n", "0 0 1",
          [&]() -> absl::StatusOr<std::string> {
            // Uid 0 there: 1000 to the filesystems.
            RETURN_IF_ERROR(syscalls::setresuid(0, 0, 0));
            std::string done;
            for (std::string_view dir : {std::string_view(Native()), kMnt}) {
              for (std::string_view name :
                   {"userns-mapped", "userns-group", "userns-unmapped"}) {
                absl::StrAppend(
                    &done,
                    Outcome(syscalls::chmod(Path(dir, name), kOwnerOnly)), " ");
              }
            }
            return done;
          },
          [] { return absl::OkStatus(); }),
      IsOkAndHolds("ok ok EPERM ok ok EPERM "));
  for (std::string_view dir :
       {std::string_view(Native()), kMnt, std::string_view(Src())}) {
    EXPECT_EQ(Owner(Path(dir, "userns-mapped")), "2000:0 600") << dir;
    EXPECT_EQ(Owner(Path(dir, "userns-group")), "2000:3000 600") << dir;
    EXPECT_EQ(Owner(Path(dir, "userns-unmapped")), "3000:0 644") << dir;
  }
}

// F1374: a caller other than root that holds a filesystem capability gets
// what it gets natively. The kernel honours the capability on the FUSE side
// (default_permissions), so the request reaches dcfs, whose backing call must
// carry it too.
TEST(CallerCapabilitiesTest, ANonRootCallersCapabilitiesReachTheBacking) {
  ExpectAsNatively(HeldCapabilityCases());
}

// Set-id bits go as they do natively (docs/plan/notes/F1374.md, check 1):
// a chown by a caller holding CAP_CHOWN (fs/open.c:chown_common's
// ATTR_KILL_SUID and fs/attr.c:setattr_should_drop_sgid), a write by a caller
// without CAP_FSETID and by one with it (FUSE_CAP_HANDLE_KILLPRIV_V2), and a
// create in a setgid directory by a caller outside its group
// (fs/inode.c:mode_strip_sgid, from fs/namei.c:vfs_prepare_mode; all Linux
// v7.3-rc7). What a caller creates stays the caller's.
TEST(CallerCapabilitiesTest, SetIdBitsGoAsNatively) {
  ExpectAsNatively(SetIdCases());
}

// Operations whose kernel check differs between root and the caller beyond
// the DAC checks above (docs/plan/notes/F1374.md, check 3): a link, the
// trusted.* xattrs (CAP_SYS_ADMIN, fs/xattr.c:xattr_permission), a file
// capability (CAP_SETFCAP, security/commoncap.c:cap_convert_nscap) and a
// device node (CAP_MKNOD, fs/namei.c:vfs_mknod; all Linux v7.3-rc7).
TEST(CallerCapabilitiesTest, RootOnlyChecksGoAsNatively) {
  ExpectAsNatively(RootOnlyCases());
}

// The protected_hardlinks and protected_regular sysctls (fs/namei.c:
// may_linkat and may_create_in_sticky (Linux v7.3-rc7)) judge the caller's
// fsuid and capabilities; root passes both. The test turns them on for its
// cases and puts back the values it found, however it ends.
TEST(CallerCapabilitiesTest, ProtectedLinksAndFilesGoAsNatively) {
  constexpr std::string_view kSysctls[] = {"/proc/sys/fs/protected_hardlinks",
                                           "/proc/sys/fs/protected_regular"};
  // Each sysctl changed so far, with the value it had.
  std::vector<std::pair<std::string_view, std::string>> found;
  absl::Cleanup restore = [&found] {
    for (const auto &[sysctl, value] : found) {
      EXPECT_THAT(WriteFile(sysctl, value), IsOk()) << sysctl;
    }
  };
  for (std::string_view sysctl : kSysctls) {
    ASSERT_OK_AND_ASSIGN(std::string value, ReadFileToString(sysctl));
    found.emplace_back(sysctl, std::move(value));
    ASSERT_THAT(WriteFile(sysctl, "1"), IsOk()) << sysctl;
  }
  ExpectAsNatively(ProtectedCases());
}

// With protected_hardlinks the root of a user namespace, there uid 1000 to the
// init namespace, links a file of another uid of its map by its namespace's
// CAP_FOWNER, and not one of a uid outside it (fs/namei.c:may_linkat,
// fs/inode.c:inode_owner_or_capable, Linux v6.18). The backing file system
// knows nothing of that namespace.
TEST(CallerCapabilitiesTest, ANamespacedCapFownerHolderLinksTheFilesOfItsIds) {
  constexpr std::string_view kSysctl = "/proc/sys/fs/protected_hardlinks";
  constexpr uid_t kMapped = 2000;
  constexpr uid_t kUnmapped = 3000;
  ASSERT_OK_AND_ASSIGN(std::string found, ReadFileToString(kSysctl));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(WriteFile(kSysctl, found), IsOk());
  };
  ASSERT_THAT(WriteFile(kSysctl, "1"), IsOk());
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string base = Path(dir, "userns-links");
    ASSERT_THAT(MakeDir(base, 0, 0, kAnyoneWrites), IsOk());
    ASSERT_THAT(MakeFile(Path(base, "mapped"), kMapped, 0, kOwnerOnly), IsOk());
    ASSERT_THAT(MakeFile(Path(base, "unmapped"), kUnmapped, 0, kOwnerOnly),
                IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(
          "0 1000 1\n1 2000 1\n", "0 0 1",
          [&]() -> absl::StatusOr<std::string> {
            // Uid 0 there: 1000 to the filesystems.
            RETURN_IF_ERROR(syscalls::setresuid(0, 0, 0));
            std::string done;
            for (std::string_view dir : {std::string_view(Native()), kMnt}) {
              for (std::string_view name : {"mapped", "unmapped"}) {
                std::string file = Path(Path(dir, "userns-links"), name);
                absl::StrAppend(
                    &done,
                    Outcome(BackingLinkat(DirFd::kCwd, file, DirFd::kCwd,
                                          absl::StrCat(file, "-link"), 0)),
                    " ");
              }
            }
            return done;
          },
          [] { return absl::OkStatus(); }),
      IsOkAndHolds("ok EPERM ok EPERM "));
}

// Links, as whoever calls it, what `fd` holds to `path`.
std::string LinkHeld(const FileDescriptor &fd, std::string_view path) {
  return Outcome(BackingLinkat(DirFd::kCwd, ProcFdPath(fd), DirFd::kCwd, path,
                               AT_SYMLINK_FOLLOW));
}

// Links, as whoever calls it, each kind of object that is linked other than by
// its plain path, in the directory `base` with the caller's symlink "s" and
// file "f": the outcomes.
absl::StatusOr<std::string> LinkEachKind(std::string_view base) {
  std::string symlink = Outcome(BackingLinkat(
      DirFd::kCwd, Path(base, "s"), DirFd::kCwd, Path(base, "s2"), 0));
  ASSIGN_OR_RETURN(FileDescriptor held,
                   BackingOpenat(DirFd::kCwd, Path(base, "f"), O_PATH));
  std::string by_path_descriptor = LinkHeld(held, Path(base, "f2"));
  ASSIGN_OR_RETURN(
      FileDescriptor open,
      BackingOpenat(DirFd::kCwd, base, O_TMPFILE | O_RDWR, kOwnerOnly));
  std::string tmpfile = LinkHeld(open, Path(base, "t"));
  // One closed by its writer before it has a name, and held all the same.
  FileDescriptor closed;
  {
    ASSIGN_OR_RETURN(
        FileDescriptor writer,
        BackingOpenat(DirFd::kCwd, base, O_TMPFILE | O_RDWR, kOwnerOnly));
    ASSIGN_OR_RETURN(closed,
                     BackingOpenat(DirFd::kCwd, ProcFdPath(writer), O_PATH));
  }
  return absl::StrCat(symlink, " ", by_path_descriptor, " ", tmpfile, " ",
                      LinkHeld(closed, Path(base, "u")));
}

// A link is of the object itself, a symlink too, whoever owns its directory,
// and its owner and group stay as they are in a setgid directory.
TEST(CallerCapabilitiesTest, AUserLinksEachKindOfObjectAsNatively) {
  constexpr mode_t kSetgidAnyoneWrites = 02777;
  std::string native = Path(Native(), "link-kinds");
  std::string mounted = Path(kMnt, "link-kinds");
  for (const std::string &base : {native, mounted}) {
    SCOPED_TRACE(base);
    ASSERT_THAT(MakeDir(base, 0, 0, kSetgidAnyoneWrites), IsOk());
    ASSERT_THAT(MakeFile(Path(base, "f"), kAliceUid, kAliceGid, kOwnerOnly),
                IsOk());
    ASSERT_THAT(BackingSymlinkat("nowhere", DirFd::kCwd, Path(base, "s")),
                IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, Path(base, "s"), kAliceUid,
                                kAliceGid, AT_SYMLINK_NOFOLLOW),
                IsOk());
    EXPECT_THAT(InChildHolding(Alice(), {}, [&] { return LinkEachKind(base); }),
                IsOkAndHolds("ok ok ok ok"));
    ASSERT_OK_AND_ASSIGN(
        struct stat linked,
        BackingFstatat(DirFd::kCwd, Path(base, "s2"), AT_SYMLINK_NOFOLLOW));
    EXPECT_TRUE(S_ISLNK(linked.st_mode));
    EXPECT_EQ(Owner(Path(base, "f2")), "1000:1000 600");
    // The directory's group, given when the file was made.
    EXPECT_EQ(Owner(Path(base, "t")), "1000:0 600");
    EXPECT_EQ(Owner(Path(base, "u")), "1000:0 600");
  }
}

// One of the test's SCSI disks (test/qemu/BUILD.bazel), a file system of type
// `fstype` mounted with the options `data` (none if empty) at
// TestTmp()/<name>, with alice's directories
// <name>/<name>_src, served by a dcfs mount at TestTmp()/<name>_mnt, and
// <name>/<name>_native beside it. The disk and what is on it outlive a test
// that used it, so every test mounts it under a name of its own.
class DiskUnderDcfs {
 public:
  // `prepare` fills the source directory before dcfs has it.
  static absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> Start(
      const std::string &device, const std::string &fstype,
      const std::string &data, std::string_view name,
      absl::FunctionRef<absl::Status(const std::string &)> prepare =
          [](const std::string &) { return absl::OkStatus(); }) {
    std::string disk = Path(TestTmp(), name);
    RETURN_IF_ERROR(Mkdir(disk));
    RETURN_IF_ERROR(BackingMount(device.c_str(), disk, fstype.c_str(), 0,
                                 data.empty() ? nullptr : data.c_str()));
    // Owns the disk's mount from here on, so that a failure below unmounts it.
    std::unique_ptr<DiskUnderDcfs> mounted(
        new DiskUnderDcfs(disk, Path(disk, absl::StrCat(name, "_native")),
                          Path(disk, absl::StrCat(name, "_src")),
                          absl::StrCat("/cache/", name, ".db")));
    MountSpec spec{.source = mounted->dirs_.src,
                   .mountpoint = absl::StrCat(disk, "_mnt"),
                   .cache_db = mounted->cache_db_};
    for (const std::string &dir : {spec.source, mounted->dirs_.native}) {
      RETURN_IF_ERROR(MakeDir(dir, kAliceUid, kAliceGid, kDirMode));
    }
    RETURN_IF_ERROR(prepare(spec.source));
    RETURN_IF_ERROR(Mkdir(spec.mountpoint));
    mounted->dirs_.mounted = spec.mountpoint;
    ASSIGN_OR_RETURN(mounted->dcfs_, StartDcfsMount(std::move(spec)));
    return mounted;
  }

  // Unmounts dcfs, then the disk, however the test ended, and removes the
  // cache database once the daemon is gone (DaemonMount's destructor kills
  // one that did not unmount).
  ~DiskUnderDcfs() {
    if (dcfs_ != nullptr) EXPECT_THAT(dcfs_->Unmount(), IsOk());
    dcfs_.reset();
    EXPECT_THAT(BackingUmount2(disk_, 0), IsOk());
    RemoveCacheDb(cache_db_);
  }
  DiskUnderDcfs(const DiskUnderDcfs &) = delete;
  DiskUnderDcfs &operator=(const DiskUnderDcfs &) = delete;
  DiskUnderDcfs(DiskUnderDcfs &&) = delete;
  DiskUnderDcfs &operator=(DiskUnderDcfs &&) = delete;

  const std::string &disk() const { return disk_; }
  const std::string &native() const { return dirs_.native; }
  const std::string &mountpoint() const { return dirs_.mounted; }
  const CaseDirs &dirs() const { return dirs_; }

 private:
  DiskUnderDcfs(std::string disk, std::string native, std::string src,
                std::string cache_db)
      : disk_(std::move(disk)),
        dirs_{.native = std::move(native), .src = std::move(src)},
        cache_db_(std::move(cache_db)) {}

  std::string disk_;
  CaseDirs dirs_;
  std::string cache_db_;
  std::unique_ptr<DaemonMount> dcfs_;
};

// The test's xfs and btrfs disks, under dcfs as DiskUnderDcfs.
absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> StartXfs(std::string_view name) {
  return DiskUnderDcfs::Start("/dev/dcfs-scsi/sdb", "xfs", "", name);
}
// A tmpfs (no disk: "tmpfs" is mount(2)'s source) as DiskUnderDcfs.
absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> StartTmpfs(
    std::string_view name) {
  return DiskUnderDcfs::Start("tmpfs", "tmpfs", "", name);
}
absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> StartBtrfs(
    std::string_view name) {
  return DiskUnderDcfs::Start("/dev/dcfs-scsi/sdc", "btrfs", "", name);
}

// sda (mkfs -m 25: a quarter reserved for root) as DiskUnderDcfs, mounted
// nodelalloc so that a write takes its blocks when made, then filled by root
// to the reserve. Every test fills it again (its reserve shrinks a little
// with each). Each test that uses it is one of docs/plan/notes/F1374.md's
// check 2.
absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> StartReserveDisk(
    std::string_view name,
    absl::FunctionRef<absl::Status(const std::string &)> prepare =
        [](const std::string &) { return absl::OkStatus(); }) {
  ASSIGN_OR_RETURN(std::unique_ptr<DiskUnderDcfs> reserve,
                   DiskUnderDcfs::Start("/dev/dcfs-scsi/sda", "ext4",
                                        "nodelalloc", name, prepare));
  ASSIGN_OR_RETURN(std::string filled,
                   FillToTheReserve(Path(reserve->disk(), "fill")));
  if (filled != "available blocks 0, free blocks N") {
    return InternalErrorBuilder()
           << "sda not filled to the reserve: " << filled;
  }
  return reserve;
}

// Pins the gap that remains (dcfs(8), Limitations): a passthrough write
// reaches the backing file with the credentials of the thread that
// registered it (fs/fuse/backing.c:fuse_backing_open's get_current_cred(),
// handed on by fs/fuse/passthrough.c:fuse_passthrough_open and put on by
// fs/backing-file.c:backing_file_write_iter (Linux v7.3-rc7)), and dcfs
// registers as root: fsuid 0, ext4's default resuid, and CAP_SYS_RESOURCE,
// both of which let ext4 use the blocks reserved for root
// (fs/ext4/balloc.c:ext4_has_free_clusters (Linux v7.3-rc7)). alice's block
// is ENOSPC natively but lands in the reserve through dcfs.
TEST(CallerCapabilitiesTest, APassthroughWriteUsesRootsReserve) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartReserveDisk("reserved_passthrough"));
  EXPECT_THAT(
      InChildHolding(Alice(), {},
                     [&]() -> absl::StatusOr<std::string> {
                       return absl::StrCat(
                           "native ",
                           Outcome(WriteBlock(Path(disk->native(), "a"))),
                           ", through dcfs ",
                           Outcome(WriteBlock(Path(disk->mountpoint(), "a"))));
                     }),
      IsOkAndHolds("native ENOSPC, through dcfs ok"));
}

// A fallocate of one block to a new file at `path`.
absl::Status FallocateBlock(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_CREAT | O_WRONLY, kOwnerWrites));
  return BackingFallocate(fd, 0, 0, kBlock);
}

// The backing calls dcfs makes as the caller (as_caller.h's AsCaller) decide
// the reserve as natively: ext4 lets a holder of CAP_SYS_RESOURCE have it
// (fs/ext4/balloc.c:ext4_has_free_clusters (Linux v7.3-rc7)), and dcfs takes
// the capability out of its thread's effective set over the call for a caller
// that lacks it. On sda filled to the reserve, alice without capabilities is
// refused a fallocate and a mkdir (the new directory's first block) natively
// and through dcfs; alice holding CAP_SYS_RESOURCE gets both, both ways.
TEST(CallerCapabilitiesTest, CallsAsTheCallerUseRootsReserveAsNatively) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartReserveDisk("reserved_as_caller"));
  struct ReserveCase {
    std::string name;
    std::vector<int> caps;
    std::string want;
  };
  ReserveCase cases[] = {
      {.name = "no_caps",
       .caps = {},
       .want = "fallocate native ENOSPC, through dcfs ENOSPC; "
               "mkdir native ENOSPC, through dcfs ENOSPC"},
      {.name = "cap_sys_resource",
       .caps = {CAP_SYS_RESOURCE},
       .want = "fallocate native ok, through dcfs ok; "
               "mkdir native ok, through dcfs ok"},
  };
  for (const ReserveCase &c : cases) {
    SCOPED_TRACE(c.name);
    std::string file = absl::StrCat(c.name, "_f");
    std::string dir = absl::StrCat(c.name, "_d");
    EXPECT_THAT(
        InChildHolding(
            Alice(), c.caps,
            [&]() -> absl::StatusOr<std::string> {
              return absl::StrCat(
                  "fallocate native ",
                  Outcome(FallocateBlock(Path(disk->native(), file))),
                  ", through dcfs ",
                  Outcome(FallocateBlock(Path(disk->mountpoint(), file))),
                  "; mkdir native ", Outcome(Mkdir(Path(disk->native(), dir))),
                  ", through dcfs ",
                  Outcome(Mkdir(Path(disk->mountpoint(), dir))));
            }),
        IsOkAndHolds(c.want));
  }
}

// The flags among J (FS_JOURNAL_DATA_FL), d (FS_NODUMP_FL) and i
// (FS_IMMUTABLE_FL) that FS_IOC_GETFLAGS reads from `path` as root: "flags=Jd",
// "flags=-" for none, or the errno.
std::string Flags(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  if (!fd.ok()) return Outcome(fd.status());
  int flags = 0;
  if (absl::Status got = BackingIoctl<FS_IOC_GETFLAGS>(*fd, &flags).status();
      !got.ok()) {
    return Outcome(got);
  }
  std::string letters;
  if ((flags & FS_JOURNAL_DATA_FL) != 0) letters += 'J';
  if ((flags & FS_NODUMP_FL) != 0) letters += 'd';
  if ((flags & FS_IMMUTABLE_FL) != 0) letters += 'i';
  return absl::StrCat("flags=", letters.empty() ? "-" : letters);
}

std::string OwnerAndFlags(std::string_view path) {
  return absl::StrCat(Owner(path), " ", Flags(path));
}

// The outcome of `set` on `base`, and whether stat(2) of `base` right after it
// shows a later ctime than right before it: "ok ctime later", "EPERM ctime
// same". A set that succeeds changes the ctime (ext4_ioctl_setflags and
// xfs_fileattr_set stamp it with inode_set_ctime_current). From Linux 6.13
// the stat before it marks the ctime queried, so the new one is later even
// within one clock tick (fs/inode.c:inode_set_ctime_current; Linux 7.3.9);
// before, on 6.12, the stamp is the coarse clock's and two changes in one
// tick get one time, so the set waits for a tick past the ctime read
// (coarse_clock.h). Through dcfs both stats are what the kernel shows,
// cached attributes included.
absl::StatusOr<std::string> CtimeAround(
    std::string_view base,
    absl::FunctionRef<absl::Status(const FileDescriptor &fd)> set) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(base, O_RDONLY));
  ASSIGN_OR_RETURN(struct stat before, syscalls::stat(base));
  RETURN_IF_ERROR(WaitOutACoarseStamp(before.st_ctim));
  std::string outcome = Outcome(set(fd));
  ASSIGN_OR_RETURN(struct stat after, syscalls::stat(base));
  bool later = std::pair(after.st_ctim.tv_sec, after.st_ctim.tv_nsec) >
               std::pair(before.st_ctim.tv_sec, before.st_ctim.tv_nsec);
  return absl::StrCat(outcome, later ? " ctime later" : " ctime same");
}

// chattr +<flag>: FS_IOC_GETFLAGS, then FS_IOC_SETFLAGS with `flag` added,
// with CtimeAround.
absl::StatusOr<std::string> AddFlag(std::string_view base, int flag) {
  return CtimeAround(base, [flag](const FileDescriptor &fd) -> absl::Status {
    int flags = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
    flags |= flag;
    return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
  });
}

// xfs_io -c 'chattr ...' with nothing changed: FS_IOC_FSGETXATTR, then
// FS_IOC_FSSETXATTR with what it read, with CtimeAround.
absl::StatusOr<std::string> SetSameFsxattr(std::string_view base) {
  return CtimeAround(base, [](const FileDescriptor &fd) -> absl::Status {
    fsxattr attr{};
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attr).status());
    return BackingIoctl<FS_IOC_FSSETXATTR>(fd, &attr).status();
  });
}

// The file attribute ioctls on ext4. The kernel checks the caller on the
// FUSE side before it sends FUSE_IOCTL (fs/file_attr.c:vfs_fileattr_set):
// ownership (inode_owner_or_capable) and, for immutable and append-only,
// CAP_LINUX_IMMUTABLE (fileattr_set_prepare). ext4 checks the rest itself,
// on the backing call: the journal-data flag needs CAP_SYS_RESOURCE
// (fs/ext4/ioctl.c:ext4_ioctl_setflags; all Linux v7.3-rc7).
std::vector<HeldCapabilityCase> Ext4FlagCases() {
  return {
      {.name = "journal_data_no_caps",
       .caps = {},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kOwnerWrites},
       .op =
           [](std::string_view base) {
             return AddFlag(base, FS_JOURNAL_DATA_FL);
           },
       .state = OwnerAndFlags,
       .want = "EPERM ctime same 1000:1000 644 flags=-"},
      {.name = "journal_data_cap_sys_resource",
       .caps = {CAP_SYS_RESOURCE},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kOwnerWrites},
       .op =
           [](std::string_view base) {
             return AddFlag(base, FS_JOURNAL_DATA_FL);
           },
       .state = OwnerAndFlags,
       .want = "ok ctime later 1000:1000 644 flags=J"},
      {.name = "nodump_owner_no_caps",
       .caps = {},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kOwnerWrites},
       .op = [](std::string_view base) { return AddFlag(base, FS_NODUMP_FL); },
       .state = OwnerAndFlags,
       .want = "ok ctime later 1000:1000 644 flags=d"},
      {.name = "nodump_not_owner_no_caps",
       .caps = {},
       .made = {.uid = 0, .gid = 0, .mode = kOwnerWrites},
       .op = [](std::string_view base) { return AddFlag(base, FS_NODUMP_FL); },
       .state = OwnerAndFlags,
       .want = "EPERM ctime same 0:0 644 flags=-"},
      {.name = "immutable_owner_no_caps",
       .caps = {},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kOwnerWrites},
       .op =
           [](std::string_view base) { return AddFlag(base, FS_IMMUTABLE_FL); },
       .state = OwnerAndFlags,
       .want = "EPERM ctime same 1000:1000 644 flags=-"},
  };
}

// A file attribute ioctl on xfs: FS_IOC_FSSETXATTR clears setuid and setgid
// unless the caller holds CAP_FSETID (fs/xfs/xfs_ioctl.c:xfs_fileattr_set
// (Linux v7.3-rc7)), a check xfs makes on the backing call. The mode is read
// with a plain stat(2) right after: through dcfs it must already show the
// cleared bits, as natively.
std::vector<HeldCapabilityCase> XfsFsxattrCases() {
  return {
      {.name = "fssetxattr_setuid_no_caps",
       .caps = {},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kSetIdExec},
       .op = SetSameFsxattr,
       .state = Owner,
       .want = "ok ctime later 1000:1000 755"},
      {.name = "fssetxattr_setuid_cap_fsetid",
       .caps = {CAP_FSETID},
       .made = {.uid = kAliceUid, .gid = kAliceGid, .mode = kSetIdExec},
       .op = SetSameFsxattr,
       .state = Owner,
       .want = "ok ctime later 1000:1000 6755"},
  };
}

// The forwarded file attribute ioctls (DirCacheFS::Ioctl) go as natively:
// the checks the backing file system makes on the caller see the caller's
// capabilities, not the daemon's, and a stat(2) right after a set shows its
// mode and ctime, although the kernel's FUSE side keeps its cached
// attributes after a fileattr set (fs/fuse/ioctl.c:fuse_fileattr_set (Linux
// v7.3-rc7)).
TEST(CallerCapabilitiesTest, FileAttributeIoctlsGoAsNatively) {
  ExpectAsNatively(Ext4FlagCases());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> xfs,
                       StartXfs("fileattr_xfs"));
  ExpectAsNatively(XfsFsxattrCases(), xfs->dirs());
}

// A listxattr(2) of one object into `list` (empty: asking for the size).
using ListXattrs = absl::FunctionRef<absl::StatusOr<size_t>(std::span<char>)>;

// The xattr names `list_xattrs` lists, as a program asks for them: the
// size first (a size of 0), then into a buffer one byte too small, then
// into one of that size. The names sorted and space-separated, "-" for
// none, the size, and what the short buffer got: "trusted.k user.k size=17
// short=ERANGE"; or the errno of a call that failed otherwise.
std::string XattrNames(ListXattrs list_xattrs) {
  absl::StatusOr<size_t> size = list_xattrs({});
  if (!size.ok()) return Outcome(size.status());
  std::string list(*size, '\0');
  std::string too_small = "none";
  if (*size > 0) {
    too_small =
        Outcome(list_xattrs(std::span<char>(list).first(*size - 1)).status());
  }
  absl::StatusOr<size_t> n = list_xattrs(std::span<char>(list));
  if (!n.ok()) return Outcome(n.status());
  std::vector<std::string> names = absl::StrSplit(
      std::string_view(list.data(), *n), '\0', absl::SkipEmpty());
  std::ranges::sort(names);
  return absl::StrCat(names.empty() ? "-" : absl::StrJoin(names, " "),
                      " size=", *size, " short=", too_small);
}

// XattrNames of `path` as alice holding `caps`.
std::string NamesListedBy(std::span<const int> caps, std::string_view path) {
  absl::StatusOr<std::string> got =
      InChildHolding(Alice(), caps, [&]() -> absl::StatusOr<std::string> {
        return XattrNames([&](std::span<char> list) {
          return BackingListxattr(path, list.data(), list.size());
        });
      });
  return got.ok() ? *got : Outcome(got.status());
}

// XattrNames of `path`'s object as alice without capabilities, after root
// opened it and removed its name: through dcfs a request for the removed
// object, which dcfs answers through the descriptor it holds.
std::string NamesOfRemovedListedBy(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  if (!fd.ok()) return Outcome(fd.status());
  if (absl::Status removed = syscalls::unlink(path); !removed.ok()) {
    return Outcome(removed);
  }
  absl::StatusOr<std::string> got =
      InChildHolding(Alice(), {}, [&]() -> absl::StatusOr<std::string> {
        return XattrNames([&](std::span<char> list) {
          return BackingFlistxattr(*fd, list.data(), list.size());
        });
      });
  return got.ok() ? *got : Outcome(got.status());
}

// Root's file of mode 0644 at `path`, with user.k and trusted.k.
absl::Status MakeFileWithTrustedXattr(std::string_view path) {
  RETURN_IF_ERROR(MakeFile(path, 0, 0, kOwnerWrites));
  RETURN_IF_ERROR(SetUserXattr(path));
  return BackingSetxattr(path, "trusted.k", kXattrValue, 0);
}

// The names alice lists on a MakeFileWithTrustedXattr file made in `dir`
// (XattrNames), without capabilities and holding CAP_SYS_ADMIN, the holder
// first if `holder_first` (the order matters through dcfs if a listing is
// cached), what alice without capabilities reads of trusted.k, and what she
// lists once root has removed the file while holding it open.
std::string TrustedListings(std::string_view dir, bool holder_first) {
  std::string path =
      Path(dir, holder_first ? "trusted_holder_first" : "trusted_none_first");
  if (absl::Status made = MakeFileWithTrustedXattr(path); !made.ok()) {
    return Outcome(made);
  }
  constexpr int kSysAdmin[] = {CAP_SYS_ADMIN};
  std::string with;
  if (holder_first) with = NamesListedBy(kSysAdmin, path);
  std::string without = NamesListedBy({}, path);
  if (!holder_first) with = NamesListedBy(kSysAdmin, path);
  absl::StatusOr<std::string> read =
      InChildHolding(Alice(), {}, [&]() -> absl::StatusOr<std::string> {
        return OwnerAndTrustedXattr(path);
      });
  return absl::StrCat("without: ", without, "; CAP_SYS_ADMIN: ", with, "; ",
                      read.ok() ? *read : Outcome(read.status()),
                      "; removed, without: ", NamesOfRemovedListedBy(path));
}

// listxattr(2) lists trusted.* names as the backing filesystem does for the
// caller: ext4 and xfs only to a holder of CAP_SYS_ADMIN
// (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list, through
// fs/ext4/xattr.c:ext4_xattr_prefix; fs/xfs/xfs_xattr.c:xfs_xattr_put_listent),
// tmpfs likewise (fs/xattr.c:simple_xattr_list), btrfs to anyone
// (fs/btrfs/xattr.c:btrfs_listxattr). The VFS filters nothing in a listing
// (fs/xattr.c:vfs_listxattr), so FUSE sends LISTXATTR whoever asks. A
// getxattr(2) of trusted.k without CAP_SYS_ADMIN is ENODATA before any
// filesystem is asked (fs/xattr.c:xattr_permission; all Linux v7.3-rc7), so it
// never reaches dcfs.
TEST(CallerCapabilitiesTest, TrustedXattrNamesAreListedAsNatively) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> xfs,
                       StartXfs("trusted_list_xfs"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> btrfs,
                       StartBtrfs("trusted_list_btrfs"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> tmpfs,
                       StartTmpfs("trusted_list_tmpfs"));
  struct FsCase {
    std::string fs;
    CaseDirs dirs;
    std::string want;
  };
  // "user.k\0" is 7 bytes, with "trusted.k\0" 17.
  std::string filtered =
      "without: user.k size=7 short=ERANGE; "
      "CAP_SYS_ADMIN: trusted.k user.k size=17 short=ERANGE; "
      "0:0 644 trusted.k=ENODATA; "
      "removed, without: user.k size=7 short=ERANGE";
  FsCase cases[] = {
      {.fs = "ext4",
       .dirs = {.native = Native(), .mounted = std::string(kMnt), .src = Src()},
       .want = filtered},
      {.fs = "xfs", .dirs = xfs->dirs(), .want = filtered},
      {.fs = "tmpfs", .dirs = tmpfs->dirs(), .want = filtered},
      {.fs = "btrfs",
       .dirs = btrfs->dirs(),
       .want = "without: trusted.k user.k size=17 short=ERANGE; "
               "CAP_SYS_ADMIN: trusted.k user.k size=17 short=ERANGE; "
               "0:0 644 trusted.k=ENODATA; "
               "removed, without: trusted.k user.k size=17 short=ERANGE"},
  };
  for (const FsCase &c : cases) {
    for (bool holder_first : {false, true}) {
      SCOPED_TRACE(absl::StrCat(c.fs, holder_first ? ", CAP_SYS_ADMIN first"
                                                   : ", no capability first"));
      EXPECT_EQ(TrustedListings(c.dirs.native, holder_first), c.want)
          << "natively";
      EXPECT_EQ(TrustedListings(c.dirs.mounted, holder_first), c.want)
          << "through dcfs";
    }
  }
}

// Which capabilities a uid-0 request carries (follow-up F1471; docs/design.md,
// "Caller credentials"). A check the kernel's FUSE side makes before it sends
// the request has already seen the request's true credentials, so for those
// the backing call keeps the daemon's capabilities, as for every uid-0 call
// (dcfs/fuse_request.cc:FuseRequest::Caller, dcfs/backing.cc:AsCaller). A
// check only the backing makes gets the caller's own capability as /proc
// shows it, root's included: FITRIM, the label and ext4's journal-data flag
// below go as natively for a root that dropped the capability.
//
// Why not the caller's own capabilities everywhere: overlayfs acts on its
// layers with its mounter's credentials inside the calling task
// (fs/overlayfs/copy_up.c:ovl_copy_up_flags and
// fs/overlayfs/inode.c:ovl_fileattr_set, with_ovl_creds (Linux v7.3-rc7)), so
// a request it makes of a layer on dcfs carries uid 0 with the pid of a
// caller that may be root without CAP_SYS_ADMIN, or not root at all, and
// /proc shows that caller, not the mounter.
// test/qemu/guest/overlay_over_dcfs_test.cc (OverlayOverDcfsTest) asserts
// that such requests go as on the disk. The two tests after the journal-data
// one pin where dcfs differs from the backing for a root that dropped a
// capability, and why.

// Root, as InChildHolding runs it: uid 0 holding only the capabilities it
// is given.
Identity Root() { return {.uid = 0, .gid = 0, .groups = {0}}; }

// Every capability but `dropped`, as overlay_over_dcfs_test.cc's
// AllCapabilities counts them: 0 to CAP_LAST_CAP.
std::vector<int> EveryCapabilityBut(int dropped) {
  std::vector<int> caps;
  for (int cap = 0; cap <= CAP_LAST_CAP; ++cap) {
    if (cap != dropped) caps.push_back(cap);
  }
  return caps;
}

// A `dropped` for AsRootWithout that is no capability: root holds them all.
constexpr int kDropsNone = -1;

// How AsRootWithout says the effective set it found held every capability
// but `cap`: "holds all but 24: ", or with kDropsNone every one, "holds all:
// ".
std::string HoldsAllBut(int cap) {
  if (cap == kDropsNone) return "holds all: ";
  return absl::StrCat("holds all but ", cap, ": ");
}

// What AsRootWithout says of `sets`' effective set: "holds all", then " but "
// and the capabilities up to CAP_LAST_CAP it lacks, if any, then " and " and
// those above that it holds, if any.
std::string Holds(const syscalls::CapabilitySets &sets) {
  // A CapabilitySet has 64 bits (capability_set.h).
  constexpr int kCapabilityBits = 64;
  std::vector<int> lacked;
  std::vector<int> beyond;
  for (int cap = 0; cap < kCapabilityBits; ++cap) {
    bool held = sets.effective.Has(cap);
    if (cap <= CAP_LAST_CAP && !held) lacked.push_back(cap);
    if (cap > CAP_LAST_CAP && held) beyond.push_back(cap);
  }
  std::string holds = "holds all";
  if (!lacked.empty()) {
    absl::StrAppend(&holds, " but ", absl::StrJoin(lacked, " "));
  }
  if (!beyond.empty()) {
    absl::StrAppend(&holds, " and ", absl::StrJoin(beyond, " "));
  }
  return holds;
}

// What `fn` returns (or its error's Outcome), run by InChildHolding as
// Root() holding EveryCapabilityBut(`dropped`), after what capget(2) in
// that child shows of its effective set (Holds), "holds all but 24:
// <result>" where it lacks `dropped` alone ("holds all: <result>" where it
// lacks none, for kDropsNone). So the verdict shows the
// scenario ran as intended: a root holding none would show every number.
absl::StatusOr<std::string> AsRootWithout(
    int dropped, absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  return InChildHolding(
      Root(), EveryCapabilityBut(dropped),
      [&]() -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
        absl::StatusOr<std::string> got = fn();
        return absl::StrCat(Holds(sets), ": ",
                            got.ok() ? *got : Outcome(got.status()));
      });
}

// `op` on a file `made` as `name` in `dirs`, run AsRootWithout(`dropped`):
// "native <holds> <outcome> <state>, through dcfs <holds> <outcome>
// <state>, backing <state>", the last the backing directory's file after
// the run through dcfs. It prints the result as a MEASURE line.
std::string AsRootWithoutBothWays(
    std::string_view name, int dropped, const Made &made,
    absl::FunctionRef<absl::StatusOr<std::string>(std::string_view)> op,
    absl::FunctionRef<std::string(std::string_view)> state,
    const CaseDirs &dirs) {
  std::string native = Path(dirs.native, name);
  std::string mounted = Path(dirs.mounted, name);
  for (const std::string &base : {native, mounted}) {
    if (absl::Status got = Make(made, base); !got.ok()) return Outcome(got);
  }
  auto run = [&](const std::string &base) {
    absl::StatusOr<std::string> got =
        AsRootWithout(dropped, [&] { return op(base); });
    return absl::StrCat(got.ok() ? *got : Outcome(got.status()), " ",
                        state(base));
  };
  std::string result =
      absl::StrCat("native ", run(native), ", through dcfs ", run(mounted),
                   ", backing ", state(Path(dirs.src, name)));
  absl::PrintF("MEASURE %s: %s\n", name, result);
  return result;
}

// The chowns of alice's file by a root, and what it can read of the file then:
// "EPERM EACCES 1000:1000 4700".
std::string ChownedByRootHolding(std::string_view path, mode_t mode, uid_t uid,
                                 gid_t gid, std::span<const int> caps) {
  if (absl::Status made = MakeFile(path, kAliceUid, kAliceGid, mode);
      !made.ok()) {
    return Outcome(made);
  }
  absl::StatusOr<std::string> did =
      InChildHolding(Root(), caps, [&]() -> absl::StatusOr<std::string> {
        std::string chowned =
            Outcome(BackingFchownat(DirFd::kCwd, path, uid, gid, 0));
        return absl::StrCat(chowned, " ",
                            Outcome(ReadFileToString(path).status()));
      });
  return absl::StrCat(did.ok() ? *did : Outcome(did.status()), " ",
                      Owner(path));
}

// A root that dropped CAP_FOWNER may not chown another's file where that clears
// setuid or setgid: the kernel's FUSE side does not ask (Pinned:
// FuseSetattrFactsTest.AChownThatClearsSetuidIsNotAskedOfTheCaller), so dcfs
// must. Where the chown clears nothing it is the caller's by CAP_CHOWN alone:
// setgid without group execute stays for a holder of CAP_FSETID
// (fs/attr.c:setattr_should_drop_sgid).
TEST(CallerCapabilitiesTest, ARootWithoutCapFownerChownsAsNatively) {
  constexpr auto kSame = static_cast<uint32_t>(-1);
  struct Chown {
    std::string_view name;
    mode_t mode;
    uid_t uid;
    gid_t gid;
    std::vector<int> caps;
    std::string_view want;
  };
  constexpr mode_t kSetuid = 04700;
  constexpr mode_t kSetgid = 02770;
  constexpr mode_t kLocking = 02600;  // setgid without group execute
  constexpr mode_t kPlain = 0600;
  Chown chowns[] = {
      {.name = "suid-none",
       .mode = kSetuid,
       .uid = kSame,
       .gid = kSame,
       .caps = {CAP_CHOWN},
       .want = "EPERM EACCES 1000:1000 4700"},
      {.name = "suid-uid",
       .mode = kSetuid,
       .uid = 0,
       .gid = kSame,
       .caps = {CAP_CHOWN},
       .want = "EPERM EACCES 1000:1000 4700"},
      {.name = "sgid-gid",
       .mode = kSetgid,
       .uid = kSame,
       .gid = 0,
       .caps = {CAP_CHOWN},
       .want = "EPERM EACCES 1000:1000 2770"},
      {.name = "locking-uid",
       .mode = kLocking,
       .uid = 0,
       .gid = kSame,
       .caps = {CAP_CHOWN},
       .want = "EPERM EACCES 1000:1000 2600"},
      {.name = "locking-held",
       .mode = kLocking,
       .uid = 0,
       .gid = kSame,
       .caps = {CAP_CHOWN, CAP_FSETID},
       .want = "ok ok 0:1000 2600"},
      {.name = "plain-uid",
       .mode = kPlain,
       .uid = 0,
       .gid = kSame,
       .caps = {CAP_CHOWN},
       .want = "ok ok 0:1000 600"},
      {.name = "suid-fowner",
       .mode = kSetuid,
       .uid = 0,
       .gid = kSame,
       .caps = {CAP_CHOWN, CAP_FOWNER},
       .want = "ok ok 0:1000 700"},
  };
  for (const Chown &c : chowns) {
    SCOPED_TRACE(c.name);
    std::string name = absl::StrCat("root-chown-", c.name);
    EXPECT_EQ(ChownedByRootHolding(Path(Native(), name), c.mode, c.uid, c.gid,
                                   c.caps),
              c.want);
    EXPECT_EQ(
        ChownedByRootHolding(Path(kMnt, name), c.mode, c.uid, c.gid, c.caps),
        c.want);
  }
}

// The same root in a user namespace of its own, whose map says whether its
// CAP_FOWNER is one over the file.
TEST(CallerCapabilitiesTest, ANamespacesRootChownsAsNatively) {
  for (auto [map, want] : {std::pair<std::string_view, std::string_view>(
                               "0 0 1\n", "EPERM 1000:1000 4700"),
                           std::pair<std::string_view, std::string_view>(
                               "0 0 1\n1000 1000 1\n", "ok 1000:1000 700")}) {
    SCOPED_TRACE(map);
    for (std::string_view dir : {std::string_view(Native()), kMnt}) {
      std::string path = Path(dir, "userns-chown");
      ASSERT_THAT(MakeFile(path, kAliceUid, kAliceGid, 04700), IsOk());
      absl::StatusOr<std::string> did = InUserNamespace(
          map, map,
          [&]() -> absl::StatusOr<std::string> {
            return Outcome(ChownNothing(path));
          },
          [] { return absl::OkStatus(); });
      EXPECT_EQ(absl::StrCat(did.ok() ? *did : Outcome(did.status()), " ",
                             Owner(path)),
                want)
          << path;
    }
  }
}

// An object with no name left, which dcfs serves by the descriptor it kept.
TEST(CallerCapabilitiesTest, ARootWithoutCapFownerChownsARemovedAsNatively) {
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string path = Path(dir, "root-chown-removed");
    ASSERT_THAT(MakeFile(path, kAliceUid, kAliceGid, 04700), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(path, O_PATH));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
    EXPECT_THAT(InChildHolding(Root(), std::vector<int>{CAP_CHOWN},
                               [&]() -> absl::StatusOr<std::string> {
                                 return Outcome(BackingFchownat(fd, "", 0, 0,
                                                                AT_EMPTY_PATH));
                               }),
                IsOkAndHolds("EPERM"))
        << dir;
  }
}

// FITRIM and a label set make one check, capable(CAP_SYS_ADMIN)
// (fs/ext4/ioctl.c:__ext4_ioctl and ext4_ioctl_setlabel (Linux v7.3-rc7)),
// and the kernel makes none for a FUSE ioctl (fs/fuse/ioctl.c:fuse_do_ioctl),
// so dcfs makes them with the capabilities /proc shows for the caller, root
// included (FilesystemIoctlFd): a root that dropped CAP_SYS_ADMIN is
// refused through dcfs as natively, and the label stays.
std::string LabelOfFile(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC);
  if (!fd.ok()) return Outcome(fd.status());
  absl::StatusOr<std::string> buffer = GetFsLabelBuffer(*fd, '\0');
  if (!buffer.ok()) return Outcome(buffer.status());
  return absl::StrCat("label=", LabelOf(*buffer));
}

TEST(CallerCapabilitiesTest, ARootWithoutCapSysAdminIsRefusedATrimAsNatively) {
  EXPECT_EQ(
      AsRootWithoutBothWays(
          "trim_without_sys_admin", CAP_SYS_ADMIN,
          {.uid = 0, .gid = 0, .mode = kOwnerWrites},
          [](std::string_view base) -> absl::StatusOr<std::string> {
            ASSIGN_OR_RETURN(
                FileDescriptor fd,
                BackingOpenat(DirFd::kCwd, base, O_RDONLY | O_CLOEXEC));
            RETURN_IF_ERROR(Fitrim(fd, kWholeRange).status());
            return "trimmed";
          },
          LabelOfFile,
          {.native = Native(), .mounted = std::string(kMnt), .src = Src()}),
      absl::StrCat("native ", HoldsAllBut(CAP_SYS_ADMIN),
                   "EPERM label=, through dcfs ", HoldsAllBut(CAP_SYS_ADMIN),
                   "EPERM label=, backing label="));
}

TEST(CallerCapabilitiesTest,
     ARootWithoutCapSysAdminIsRefusedALabelSetAsNatively) {
  EXPECT_EQ(
      AsRootWithoutBothWays(
          "label_without_sys_admin", CAP_SYS_ADMIN,
          {.uid = 0, .gid = 0, .mode = kOwnerWrites},
          [](std::string_view base) -> absl::StatusOr<std::string> {
            ASSIGN_OR_RETURN(
                FileDescriptor fd,
                BackingOpenat(DirFd::kCwd, base, O_RDONLY | O_CLOEXEC));
            RETURN_IF_ERROR(SetFsLabel(fd, "dropped"));
            return "set";
          },
          LabelOfFile,
          {.native = Native(), .mounted = std::string(kMnt), .src = Src()}),
      absl::StrCat("native ", HoldsAllBut(CAP_SYS_ADMIN),
                   "EPERM label=, through dcfs ", HoldsAllBut(CAP_SYS_ADMIN),
                   "EPERM label=, backing label="));
}

// ext4's journal-data flag needs CAP_SYS_RESOURCE, a check only the backing
// makes (fs/ext4/ioctl.c:ext4_ioctl_setflags (Linux v7.3-rc7)), so dcfs makes
// an FS_IOC_SETFLAGS with the caller's own CAP_SYS_RESOURCE as /proc shows
// it, root's included: root holding every capability sets the flag, and root
// without it is refused, as natively.
TEST(CallerCapabilitiesTest,
     ARootSetsJournalDataOnlyWithCapSysResourceAsNatively) {
  EXPECT_EQ(
      AsRootWithoutBothWays(
          "journal_data_full_root", kDropsNone,
          {.uid = 0, .gid = 0, .mode = kOwnerWrites},
          [](std::string_view base) {
            return AddFlag(base, FS_JOURNAL_DATA_FL);
          },
          OwnerAndFlags,
          {.native = Native(), .mounted = std::string(kMnt), .src = Src()}),
      absl::StrCat("native ", HoldsAllBut(kDropsNone),
                   "ok ctime later 0:0 644 flags=J, through dcfs ",
                   HoldsAllBut(kDropsNone),
                   "ok ctime later 0:0 644 flags=J, "
                   "backing 0:0 644 flags=J"));
  EXPECT_EQ(
      AsRootWithoutBothWays(
          "journal_data_without_sys_resource", CAP_SYS_RESOURCE,
          {.uid = 0, .gid = 0, .mode = kOwnerWrites},
          [](std::string_view base) {
            return AddFlag(base, FS_JOURNAL_DATA_FL);
          },
          OwnerAndFlags,
          {.native = Native(), .mounted = std::string(kMnt), .src = Src()}),
      absl::StrCat("native ", HoldsAllBut(CAP_SYS_RESOURCE),
                   "EPERM ctime same 0:0 644 flags=-, through dcfs ",
                   HoldsAllBut(CAP_SYS_RESOURCE),
                   "EPERM ctime same 0:0 644 flags=-, "
                   "backing 0:0 644 flags=-"));
}

// A pin of how ext4 gives its reserve, and that dcfs matches it; it passes
// without the journal-data change too, which leaves the reserve alone. ext4
// gives the reserve to the reserved uid as well as to a holder of
// CAP_SYS_RESOURCE (fs/ext4/balloc.c:ext4_has_free_clusters's s_resuid, 0
// unless mkfs or tune2fs chose another (Linux v7.3-rc7)), so root lacking the
// capability gets it natively, as that uid, and through dcfs, whose backing
// calls for a uid-0 request run at fsuid 0. On sda filled to the reserve, its
// fallocate and its mkdir succeed both ways.
TEST(CallerCapabilitiesTest,
     ARootWithoutCapSysResourceGetsTheReserveAsNatively) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartReserveDisk("reserved_root_no_sys_resource"));
  std::string native = disk->native();
  std::string mounted = disk->mountpoint();
  EXPECT_THAT(
      AsRootWithout(
          CAP_SYS_RESOURCE,
          [&]() -> absl::StatusOr<std::string> {
            return absl::StrCat(
                "fallocate native ", Outcome(FallocateBlock(Path(native, "f"))),
                ", through dcfs ", Outcome(FallocateBlock(Path(mounted, "f"))),
                "; mkdir native ", Outcome(Mkdir(Path(native, "d"))),
                ", through dcfs ", Outcome(Mkdir(Path(mounted, "d"))));
          }),
      IsOkAndHolds(absl::StrCat(HoldsAllBut(CAP_SYS_RESOURCE),
                                "fallocate native ok, through dcfs ok; "
                                "mkdir native ok, through dcfs ok")));
}

// Alice's and her group's hard limits: one kilobyte, one object.
struct if_dqblk OneOfEach() {
  struct if_dqblk limit = {};
  limit.dqb_bhardlimit = 1;
  limit.dqb_ihardlimit = 1;
  limit.dqb_valid = QIF_LIMITS;
  return limit;
}

// sdd (mke2fs -O quota) as DiskUnderDcfs, with alice and her group past
// OneOfEach. usrquota and grpquota: the feature alone only counts, the options
// enforce the limits. nodelalloc: a write takes its blocks when it is made.
absl::StatusOr<std::unique_ptr<DiskUnderDcfs>> StartQuotaDisk(
    std::string_view name) {
  return DiskUnderDcfs::Start(
      "/dev/dcfs-scsi/sdd", "ext4", "nodelalloc,usrquota,grpquota", name,
      [](const std::string & /*src*/) -> absl::Status {
        struct if_dqblk limit = OneOfEach();
        RETURN_IF_ERROR(
            syscalls::quotactl(QCMD(Q_SETQUOTA, USRQUOTA), "/dev/dcfs-scsi/sdd",
                               static_cast<int>(kAliceUid), &limit));
        return syscalls::quotactl(QCMD(Q_SETQUOTA, GRPQUOTA),
                                  "/dev/dcfs-scsi/sdd",
                                  static_cast<int>(kAliceGid), &limit);
      });
}

// A fallocate of one block past the first of the file at `path`.
absl::Status FallocateAnother(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
  return BackingFallocate(fd, 0, kBlock, kBlock);
}

// The outcome in `base` of each call that dcfs makes for its caller and that
// takes a block or an object from alice's or her group's quota.
std::string PastTheLimits(const std::string &base) {
  constexpr size_t kPastTheInode = 512;  // chosen: more than an inode has free
  std::string group = Path(base, "group");
  auto copy = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor from,
                     syscalls::open(Path(base, "roots"), O_RDONLY));
    ASSIGN_OR_RETURN(FileDescriptor to,
                     syscalls::open(Path(base, "alices"), O_WRONLY));
    return BackingCopyFileRange(from, 0, to, 2 * kBlock, kBlock, 0).status();
  };
  std::vector<std::pair<std::string_view, absl::Status>> outcomes = {
      {"create",
       syscalls::open(Path(group, "f"), O_CREAT | O_WRONLY, kOwnerWrites)
           .status()},
      {"mkdir", Mkdir(Path(group, "d"))},
      {"mknod", BackingMknodat(DirFd::kCwd, Path(group, "p"),
                               S_IFIFO | kOwnerWrites, 0)},
      {"symlink", BackingSymlinkat("x", DirFd::kCwd, Path(group, "l"))},
      {"fallocate", FallocateAnother(Path(base, "alices"))},
      {"copy", copy()},
      {"setxattr",
       BackingSetxattr(Path(base, "alices"), "user.big",
                       std::vector<uint8_t>(kPastTheInode, 'x'), 0)},
      {"chown", BackingFchownat(DirFd::kCwd, Path(base, "roots"), kAliceUid,
                                kAliceGid, 0)}};
  return absl::StrJoin(
      outcomes, " ", [](std::string *absl_nonnull out, const auto &outcome) {
        absl::StrAppend(out, outcome.first, "=", Outcome(outcome.second));
      });
}

// A quota's hard limit holds root too, unless it has CAP_SYS_RESOURCE
// (fs/quota/dquot.c:ignore_hardlimit (Linux v7.3-rc7)): for the calls dcfs
// makes for its caller that is the caller's own.
TEST(CallerCapabilitiesTest, ARootGoesPastAQuotaWithCapSysResourceAlone) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartQuotaDisk("quota_root"));
  using Case = std::pair<int, std::string_view>;
  for (const auto &[dropped, want] :
       {Case(CAP_SYS_RESOURCE,
             "create=EDQUOT mkdir=EDQUOT mknod=EDQUOT symlink=EDQUOT "
             "fallocate=EDQUOT copy=EDQUOT setxattr=EDQUOT chown=EDQUOT"),
        Case(kDropsNone,
             "create=ok mkdir=ok mknod=ok symlink=ok fallocate=ok "
             "copy=ok setxattr=ok chown=ok")}) {
    for (const std::string &dir : {disk->native(), disk->mountpoint()}) {
      SCOPED_TRACE(absl::StrCat(dir, " without ", dropped));
      std::string base = Path(dir, absl::StrCat("without", dropped));
      ASSERT_THAT(Mkdir(base), IsOk());
      ASSERT_THAT(MakeDir(Path(base, "group"), 0, kAliceGid, 02755), IsOk());
      ASSERT_THAT(MakeFile(Path(base, "alices"), kAliceUid, 0, kOwnerWrites),
                  IsOk());
      ASSERT_THAT(MakeFile(Path(base, "roots"), 0, 0, kOwnerWrites), IsOk());
      EXPECT_THAT(AsRootWithout(dropped,
                                [&]() -> absl::StatusOr<std::string> {
                                  return PastTheLimits(base);
                                }),
                  IsOkAndHolds(absl::StrCat(HoldsAllBut(dropped), want)));
    }
  }
}

// The root of a user namespace holds CAP_SYS_RESOURCE there, which does not
// count: the kernel asks the init namespace's.
TEST(CallerCapabilitiesTest, ANamespacesRootIsHeldByAQuotaAsNatively) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartQuotaDisk("quota_userns"));
  std::string native = Path(disk->native(), "f");
  std::string mounted = Path(disk->mountpoint(), "f");
  for (const std::string &file : {native, mounted}) {
    ASSERT_THAT(MakeFile(file, kAliceUid, 0, 0666), IsOk());
  }
  EXPECT_THAT(InUserNamespace(
                  "0 0 1",
                  [&]() -> absl::StatusOr<std::string> {
                    return absl::StrCat(
                        "native ", Outcome(FallocateAnother(native)),
                        ", through dcfs ", Outcome(FallocateAnother(mounted)));
                  }),
              IsOkAndHolds("native EDQUOT, through dcfs EDQUOT"));
}

// Known gap, undecided (F1471, above): xfs's FS_IOC_FSSETXATTR clears setuid
// and setgid unless the caller holds CAP_FSETID
// (fs/xfs/xfs_ioctl.c:xfs_fileattr_set (Linux v7.3-rc7)). Root without it
// loses both natively, but keeps them through dcfs. The caller's own
// capability would close it, and would make an overlayfs with its upper on
// dcfs over xfs clear them where on xfs itself it keeps them: overlayfs
// forwards an FS_IOC_FSSETXATTR to its upper with its mounter's credentials
// (fs/overlayfs/inode.c:ovl_fileattr_set (Linux v7.3-rc7)).
TEST(CallerCapabilitiesTest, ARootWithoutCapFsetidKeepsSetIdOnXfsThroughDcfs) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> xfs,
                       StartXfs("gap_fsetid_xfs"));
  EXPECT_EQ(AsRootWithoutBothWays("gap_fssetxattr", CAP_FSETID,
                                  {.uid = 0, .gid = 0, .mode = kSetIdExec},
                                  SetSameFsxattr, Owner, xfs->dirs()),
            absl::StrCat("native ", HoldsAllBut(CAP_FSETID),
                         "ok ctime later 0:0 755, through dcfs ",
                         HoldsAllBut(CAP_FSETID),
                         "ok ctime later 0:0 6755, backing 0:0 6755"));
}

// The access ACL user::rw- group::rw- other::rw-, a minimal one
// (include/uapi/linux/posix_acl_xattr.h, posix_acl.h (Linux v7.3-rc7)). It
// names no user or group, so the root of a user namespace that maps neither
// can write it. ext4, xfs and btrfs store it as no xattr: it sets the mode's
// permission bits alone.
absl::Status SetMinimalAcl(std::string_view path) {
  // chosen: the three entries of a minimal ACL.
  constexpr size_t kAclEntries = 3;
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  struct {
    posix_acl_xattr_header header;
    posix_acl_xattr_entry entries[kAclEntries];
  } acl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{.e_tag = ACL_USER_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_GROUP_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_OTHER, .e_perm = kReadWrite, .e_id = kNoId}}};
  return BackingSetxattr(path, "system.posix_acl_access",
                         std::bit_cast<std::array<uint8_t, sizeof(acl)>>(acl),
                         0);
}

absl::StatusOr<std::string> SetMinimalAclOutcome(std::string_view base) {
  return Outcome(SetMinimalAcl(base));
}

// A setgid file without group execute, of root and of group 2000, or of
// group 0, root's own.
constexpr Made kSetgidOfGroup2000 = {.uid = 0, .gid = 2000, .mode = 02666};
constexpr Made kSetgidOfGroup0 = {.uid = 0, .gid = 0, .mode = 02666};

// Setting an access ACL clears setgid for a caller outside the file's group
// without CAP_FSETID over it (fs/posix_acl.c:posix_acl_update_mode (Linux
// v7.3-rc7)). FUSE's own verdict never reaches dcfs (FuseAclFactsTest), so
// the backing setxattr must decide with the caller's CAP_FSETID. Root
// without it, outside group 2000, loses setgid; root holding it keeps it;
// root without it in the file's group keeps it, the group alone deciding.
TEST(CallerCapabilitiesTest, AnAccessAclClearsSetgidAsNativelyForRoot) {
  CaseDirs dirs = {
      .native = Native(), .mounted = std::string(kMnt), .src = Src()};
  EXPECT_EQ(
      AsRootWithoutBothWays("acl_root_without_fsetid", CAP_FSETID,
                            kSetgidOfGroup2000, SetMinimalAclOutcome, Owner,
                            dirs),
      absl::StrCat("native ", HoldsAllBut(CAP_FSETID),
                   "ok 0:2000 666, through dcfs ", HoldsAllBut(CAP_FSETID),
                   "ok 0:2000 666, backing 0:2000 666"));
  EXPECT_EQ(
      AsRootWithoutBothWays("acl_root", kDropsNone, kSetgidOfGroup2000,
                            SetMinimalAclOutcome, Owner, dirs),
      absl::StrCat("native ", HoldsAllBut(kDropsNone),
                   "ok 0:2000 2666, through dcfs ", HoldsAllBut(kDropsNone),
                   "ok 0:2000 2666, backing 0:2000 2666"));
  EXPECT_EQ(
      AsRootWithoutBothWays("acl_root_without_fsetid_in_group", CAP_FSETID,
                            kSetgidOfGroup0, SetMinimalAclOutcome, Owner, dirs),
      absl::StrCat("native ", HoldsAllBut(CAP_FSETID),
                   "ok 0:0 2666, through dcfs ", HoldsAllBut(CAP_FSETID),
                   "ok 0:0 2666, backing 0:0 2666"));
}

// The root of a user namespace holds CAP_FSETID over a file only where the
// namespace maps the file's owner and group
// (kernel/capability.c:capable_wrt_inode_uidgid (Linux v7.3-rc7)): one that
// maps uid and gid 0 alone loses setgid on root's file of group 2000 when it
// sets an access ACL, and one that maps group 2000 too keeps it, natively and
// through dcfs, where both arrive as uid 0.
TEST(CallerCapabilitiesTest,
     AnAccessAclClearsSetgidAsNativelyInAUserNamespace) {
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    ASSERT_THAT(Make(kSetgidOfGroup2000, Path(dir, "userns-acl")), IsOk());
    ASSERT_THAT(Make(kSetgidOfGroup2000, Path(dir, "usernsmapped-acl")),
                IsOk());
  }
  auto set_both = [](std::string_view name) -> absl::StatusOr<std::string> {
    return absl::StrCat(Outcome(SetMinimalAcl(Path(Native(), name))), " ",
                        Outcome(SetMinimalAcl(Path(kMnt, name))));
  };
  EXPECT_THAT(InUserNamespace("0 0 1", [&] { return set_both("userns-acl"); }),
              IsOkAndHolds("ok ok"));
  EXPECT_THAT(InUserNamespace("0 0 1\n2000 2000 1\n",
                              [&] { return set_both("usernsmapped-acl"); }),
              IsOkAndHolds("ok ok"));
  EXPECT_EQ(absl::StrCat(Owner(Path(Native(), "userns-acl")), ", ",
                         Owner(Path(kMnt, "userns-acl")), ", ",
                         Owner(Path(Src(), "userns-acl"))),
            "0:2000 666, 0:2000 666, 0:2000 666");
  EXPECT_EQ(absl::StrCat(Owner(Path(Native(), "usernsmapped-acl")), ", ",
                         Owner(Path(kMnt, "usernsmapped-acl")), ", ",
                         Owner(Path(Src(), "usernsmapped-acl"))),
            "0:2000 2666, 0:2000 2666, 0:2000 2666");
}

// An object unlinked with no open file, held by an O_PATH descriptor alone,
// is one of dcfs's removed objects, whose setxattr dcfs serves through the
// descriptor it kept (DirCacheFS::Setxattr): root without CAP_FSETID loses
// setgid there as natively.
TEST(CallerCapabilitiesTest,
     AnAccessAclOnARemovedObjectClearsSetgidAsNatively) {
  std::vector<FileDescriptor> held;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string path = Path(dir, "acl-removed");
    ASSERT_THAT(Make(kSetgidOfGroup2000, path), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(path, O_PATH));
    held.push_back(std::move(fd));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
  }
  EXPECT_THAT(
      AsRootWithout(CAP_FSETID,
                    [&]() -> absl::StatusOr<std::string> {
                      std::string done;
                      for (const FileDescriptor &fd : held) {
                        absl::StrAppend(
                            &done, Outcome(SetMinimalAcl(ProcFdPath(fd))), " ");
                      }
                      return done;
                    }),
      IsOkAndHolds(absl::StrCat(HoldsAllBut(CAP_FSETID), "ok ok ")));
  for (size_t i = 0; i < held.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held[i]));
    EXPECT_EQ(st.st_mode & kModeBits, 0666u) << (i == 0 ? "native" : "mount");
  }
}

// A decided limit (russ, 2026-12-12; docs/design.md, "Caller credentials",
// rule 3): ext4 and xfs list trusted.* names only to a holder of
// CAP_SYS_ADMIN (TrustedXattrNamesAreListedAsNatively's sources). Root
// without it is listed user.k alone natively, but trusted.k too through dcfs
// (dcfs/dir_cache_fs_reads.cc:ListsTrustedXattrs takes uid 0 as enough), since
// an overlayfs copy-up lists with its mounter's credentials inside the calling
// task (ALowerOnDcfsTrustedXattrIsCopiedUpAsOnTheDisk). Only names: the kernel
// refuses a trusted.* value's get without CAP_SYS_ADMIN before dcfs is asked
// (fs/xattr.c:xattr_permission (Linux v7.3-rc7)).
TEST(CallerCapabilitiesTest,
     ARootWithoutCapSysAdminListsTrustedOnlyThroughDcfs) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> xfs,
                       StartXfs("gap_trusted_xfs"));
  struct FsCase {
    std::string fs;
    CaseDirs dirs;
  };
  FsCase cases[] = {
      {.fs = "ext4",
       .dirs = {.native = Native(),
                .mounted = std::string(kMnt),
                .src = Src()}},
      {.fs = "xfs", .dirs = xfs->dirs()},
  };
  for (const FsCase &c : cases) {
    SCOPED_TRACE(c.fs);
    auto listed = [&](std::string_view dir) {
      std::string path = Path(dir, "gap_trusted");
      if (absl::Status made = MakeFileWithTrustedXattr(path); !made.ok()) {
        return Outcome(made);
      }
      absl::StatusOr<std::string> got =
          AsRootWithout(CAP_SYS_ADMIN, [&]() -> absl::StatusOr<std::string> {
            return XattrNames([&](std::span<char> list) {
              return BackingListxattr(path, list.data(), list.size());
            });
          });
      return got.ok() ? *got : Outcome(got.status());
    };
    std::string result =
        absl::StrCat("native ", listed(c.dirs.native), ", through dcfs ",
                     listed(c.dirs.mounted));
    absl::PrintF("MEASURE gap_trusted %s: %s\n", c.fs, result);
    // "user.k\0" is 7 bytes, with "trusted.k\0" 17.
    EXPECT_EQ(result, absl::StrCat("native ", HoldsAllBut(CAP_SYS_ADMIN),
                                   "user.k size=7 short=ERANGE, through dcfs ",
                                   HoldsAllBut(CAP_SYS_ADMIN),
                                   "trusted.k user.k size=17 short=ERANGE"));
  }
}

// What `listed` says of the backing's `native` path and of `mounted`, the
// same object through dcfs.
std::string NativeAndThroughDcfs(
    std::string_view native, std::string_view mounted,
    absl::FunctionRef<std::string(std::string_view)> listed) {
  return absl::StrCat("native ", listed(native), ", through dcfs ",
                      listed(mounted));
}

// alice's symlink(2) in `dir`, then the link's Owner: "ok 1000:1000 777",
// or the errno of the symlink.
std::string AliceLinksIn(std::string_view dir) {
  std::string link = Path(dir, "link");
  absl::StatusOr<std::string> linked =
      InChildHolding(Alice(), {}, [&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::symlink("target", link));
        return std::string("ok");
      });
  if (!linked.ok()) return Outcome(linked.status());
  return absl::StrCat(*linked, " ", Owner(link));
}

// Covers /proc, in this process's mount namespace, with a tmpfs that holds
// only the daemon `pid`'s own directory (a bind of the real one) and a `self`
// link to it: what the daemon reaches by a /proc/self/fd/<n> path (backing.cc's
// ReopenFd) stays, and every other process's /proc/<pid> is gone. Built at
// `staging`, an empty directory, and moved over /proc whole.
absl::Status CoverProcButFor(pid_t pid, std::string_view staging) {
  RETURN_IF_ERROR(BackingMount("tmpfs", staging, "tmpfs", 0, nullptr));
  std::string own = Path(staging, absl::StrCat(pid));
  RETURN_IF_ERROR(Mkdir(own));
  RETURN_IF_ERROR(BackingMount(absl::StrCat("/proc/", pid).c_str(), own,
                               nullptr, MS_BIND, nullptr));
  RETURN_IF_ERROR(syscalls::symlink(absl::StrCat(pid), Path(staging, "self")));
  return BackingMount(std::string(staging).c_str(), "/proc", nullptr, MS_MOVE,
                      nullptr);
}

// What `run` returns, run in a child with a mount namespace of its own, in
// which a dcfs of the SpareMount `name` serves, made after `make` filled its
// source. `run` covers /proc with the `cover` it is given (CoverProcButFor,
// sparing the daemon), when it chooses; the cover is taken off before the
// unmount, which the umount helper's reads of /proc need. The kernel does not
// send a caller's supplementary groups or capabilities (fuse_ctx has only its
// ids), so dcfs reads them from the caller's /proc entries, which only the
// /proc dcfs opened at startup still has once the cover is on: no path after
// startup (docs/rules/style/no-paths-after-startup.md).
absl::StatusOr<std::string> WithProcCovered(
    std::string_view name,
    absl::FunctionRef<absl::Status(const MountSpec &)> make,
    absl::FunctionRef<absl::StatusOr<std::string>(
        const MountSpec &, absl::FunctionRef<absl::Status()>)>
        run) {
  ASSIGN_OR_RETURN(std::unique_ptr<SpareMount> spare, SpareMount::Make(name));
  const MountSpec &spec = spare->spec();
  RETURN_IF_ERROR(make(spec));
  std::string staging = absl::StrCat(TestTmp(), "/", name, "_cover");
  RETURN_IF_ERROR(Mkdir(staging));
  return InChild([&]() -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
    // The cover, and the dcfs mount, stay in this namespace.
    RETURN_IF_ERROR(
        BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
    ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount, StartDcfsMount(spec));
    ASSIGN_OR_RETURN(pid_t daemon, mount->Running());
    ASSIGN_OR_RETURN(std::string outcomes, run(spec, [&] {
                       return CoverProcButFor(daemon, staging);
                     }));
    RETURN_IF_ERROR(BackingUmount2("/proc", MNT_DETACH));
    RETURN_IF_ERROR(mount->Unmount());
    return outcomes;
  });
}

// alice links in a directory only her supplementary group kSharedGroup may
// write, natively and through a dcfs whose /proc was covered after it
// started (WithProcCovered). Read by a "/proc/..." path, her groups would be
// unreadable, and the link refused with EACCES.
TEST(CallerCapabilitiesTest, ACallersGroupsAreReadThroughTheProcOfStartup) {
  EXPECT_THAT(
      WithProcCovered(
          "proc_covered",
          [](const MountSpec &spec) -> absl::Status {
            for (std::string_view name : {"native", "shared"}) {
              std::string dir = Path(spec.source, name);
              RETURN_IF_ERROR(Mkdir(dir));
              RETURN_IF_ERROR(
                  BackingFchownat(DirFd::kCwd, dir, 0, kSharedGroup, 0));
              RETURN_IF_ERROR(syscalls::chmod(dir, 0770));
            }
            return absl::OkStatus();
          },
          [](const MountSpec &spec, absl::FunctionRef<absl::Status()> cover)
              -> absl::StatusOr<std::string> {
            RETURN_IF_ERROR(cover());
            return NativeAndThroughDcfs(Path(spec.source, "native"),
                                        Path(spec.mountpoint, "shared"),
                                        AliceLinksIn);
          }),
      IsOkAndHolds("native ok 1000:1000 777, through dcfs ok 1000:1000 777"));
}

// alice, holding CAP_CHOWN, gives her own file to nobody, natively and
// through a dcfs whose /proc was covered after it started: dcfs vouches for
// the capability only after it finds her user namespace its own, through the
// /proc of startup (ProcDir::SharesMyUserNamespace). Unvouched, her chown
// would fail with EPERM.
TEST(CallerCapabilitiesTest,
     ACallersCapabilityIsVouchedThroughTheProcOfStartup) {
  EXPECT_THAT(
      WithProcCovered(
          "proc_covered_chown",
          [](const MountSpec &spec) -> absl::Status {
            for (std::string_view name : {"native", "mounted"}) {
              RETURN_IF_ERROR(MakeFile(Path(spec.source, name), kAliceUid,
                                       kAliceGid, kReadOnly));
            }
            return absl::OkStatus();
          },
          [](const MountSpec &spec, absl::FunctionRef<absl::Status()> cover)
              -> absl::StatusOr<std::string> {
            RETURN_IF_ERROR(cover());
            return NativeAndThroughDcfs(
                Path(spec.source, "native"), Path(spec.mountpoint, "mounted"),
                [](std::string_view path) {
                  absl::StatusOr<std::string> chowned =
                      InChildHolding(Alice(), std::vector<int>{CAP_CHOWN},
                                     [&] { return ChownToNobody(path); });
                  return absl::StrCat(
                      chowned.ok() ? *chowned : Outcome(chowned.status()), " ",
                      Owner(path));
                });
          }),
      IsOkAndHolds("native ok 65534:1000 444, through dcfs ok 65534:1000 444"));
}

// The root of a user namespace mapping a file's owner (0) and group (2000)
// truncates it, natively and through a dcfs whose /proc was covered once the
// namespace was mapped, and keeps its setgid bit both ways
// (ANamespacedCapFsetidHolderKeepsSetgidThroughDcfs): dcfs reads the
// namespace's id maps through the /proc of startup
// (ProcDir::MapsUid, MapsGid). Unread, setgid would go through dcfs.
TEST(CallerCapabilitiesTest, ANamespacesIdMapsAreReadThroughTheProcOfStartup) {
  EXPECT_THAT(
      WithProcCovered(
          "proc_covered_userns",
          [](const MountSpec &spec) -> absl::Status {
            for (std::string_view name : {"native", "mounted"}) {
              RETURN_IF_ERROR(
                  MakeFile(Path(spec.source, name), 0, kSharedGroup, 02666));
            }
            return absl::OkStatus();
          },
          [](const MountSpec &spec, absl::FunctionRef<absl::Status()> cover)
              -> absl::StatusOr<std::string> {
            std::string native = Path(spec.source, "native");
            std::string mounted = Path(spec.mountpoint, "mounted");
            ASSIGN_OR_RETURN(
                std::string truncated,
                InUserNamespace(
                    kRootAlone, "0 0 1\n2000 2000 1\n",
                    [&]() -> absl::StatusOr<std::string> {
                      return absl::StrCat(
                          Outcome(BackingTruncate(native, kShorter)), " ",
                          Outcome(BackingTruncate(mounted, kShorter)));
                    },
                    cover));
            return absl::StrCat(truncated, "; native ", Owner(native),
                                ", through dcfs ", Owner(mounted), ", backing ",
                                Owner(Path(spec.source, "mounted")));
          }),
      IsOkAndHolds("ok ok; native 0:2000 2666, through dcfs 0:2000 2666, "
                   "backing 0:2000 2666"));
}

// Root, holding every capability, trims the filesystem natively and through
// a dcfs whose /proc was covered after it started. FITRIM's one check is the
// caller's CAP_SYS_ADMIN (fs/ext4/ioctl.c:__ext4_ioctl (Linux v7.3-rc7)),
// so dcfs makes it with the capabilities /proc shows for the caller, root's
// included (FilesystemIoctlFd), read through the /proc of startup.
// Unread, root would be refused with EPERM.
TEST(CallerCapabilitiesTest, ARootsTrimIsVouchedThroughTheProcOfStartup) {
  EXPECT_THAT(
      WithProcCovered(
          "proc_covered_trim",
          [](const MountSpec &spec) -> absl::Status {
            for (std::string_view name : {"native", "mounted"}) {
              RETURN_IF_ERROR(
                  MakeFile(Path(spec.source, name), 0, 0, kOwnerWrites));
            }
            return absl::OkStatus();
          },
          [](const MountSpec &spec, absl::FunctionRef<absl::Status()> cover)
              -> absl::StatusOr<std::string> {
            RETURN_IF_ERROR(cover());
            return NativeAndThroughDcfs(
                Path(spec.source, "native"), Path(spec.mountpoint, "mounted"),
                [](std::string_view path) {
                  absl::StatusOr<FileDescriptor> fd =
                      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC);
                  if (!fd.ok()) return Outcome(fd.status());
                  return Outcome(Fitrim(*fd, kWholeRange).status());
                });
          }),
      IsOkAndHolds("native ok, through dcfs ok"));
}

class CallerCapabilitiesEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(Prepare(), IsOk()); }

  void TearDown() override {
    // SetUp may have failed before it mounted.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

 private:
  absl::Status Prepare() {
    RETURN_IF_ERROR(Mkdir(Src()));
    RETURN_IF_ERROR(Mkdir(Native()));
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = Src(),
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    return absl::OkStatus();
  }

  std::unique_ptr<DaemonMount> mount_;
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new CallerCapabilitiesEnvironment);

// The entries of the longest ACL whose xattr a 4 KiB page holds: a header of 4
// bytes, then 8 for each (include/uapi/linux/posix_acl_xattr.h).
constexpr size_t kEntriesOfAPage = 511;

absl::Status MakeAlicesFileWithAcl(const std::string &path, size_t entries) {
  RETURN_IF_ERROR(WriteFile(path, "data"));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, kAliceUid, kAliceGid, 0));
  return BackingSetxattr(path, "system.posix_acl_access",
                         AclNaming(kBobUid, entries), 0);
}

// What an open(2) of alice's file at `path` for reading comes to for her, for
// bob, whom its ACL names, for a stranger and for root, and what its ACL's
// getxattr(2) does.
std::string UsesOfAcl(const std::string &path) {
  constexpr uid_t kStranger = 4242;  // chosen: in no list
  auto open_here = [&] {
    return Outcome(BackingOpenat(DirFd::kCwd, path, O_RDONLY).status());
  };
  auto open_as = [&](const Identity &as) {
    absl::StatusOr<std::string> got = InChildHolding(
        as, {}, [&]() -> absl::StatusOr<std::string> { return open_here(); });
    return got.ok() ? *got : got.status().ToString();
  };
  absl::StatusOr<size_t> size =
      BackingGetxattr(path, "system.posix_acl_access", nullptr, 0);
  return absl::StrCat(
      "owner ", open_as(Alice()), ", named ", open_as(Bob()), ", stranger ",
      open_as({.uid = kStranger, .gid = kStranger, .groups = {kStranger}}),
      ", root ", open_here(), ", ACL ",
      size.ok() ? absl::StrCat(*size) : Outcome(size.status()));
}

// A limit of the kernel's FUSE client (dcfs(8), "Limitations"): it asks for an
// ACL with one page of room (fs/fuse/acl.c:__fuse_get_acl (Linux v7.3-rc7)), so
// that one byte more is E2BIG to each check of permissions that needs it,
// root's too. The owner's needs none: the mode answers. xfs and btrfs hold such
// an ACL, which is there before dcfs starts; ext4 holds none, as an inode's
// attributes share a block (without the feature ea_inode).
TEST(CallerCapabilitiesTest, AnAclLongerThanAPageIsE2bigOnlyThroughDcfs) {
  auto prepare = [](const std::string &source) -> absl::Status {
    RETURN_IF_ERROR(
        MakeAlicesFileWithAcl(Path(source, "page"), kEntriesOfAPage));
    return MakeAlicesFileWithAcl(Path(source, "more"), kEntriesOfAPage + 1);
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> xfs,
                       DiskUnderDcfs::Start("/dev/dcfs-scsi/sdb", "xfs", "",
                                            "long_acl_xfs", prepare));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> btrfs,
                       DiskUnderDcfs::Start("/dev/dcfs-scsi/sdc", "btrfs", "",
                                            "long_acl_btrfs", prepare));
  constexpr std::string_view kOpens =
      "owner ok, named ok, stranger EACCES, root ok, ACL ";
  for (const DiskUnderDcfs *disk : {xfs.get(), btrfs.get()}) {
    const CaseDirs &dirs = disk->dirs();
    SCOPED_TRACE(dirs.src);
    EXPECT_EQ(UsesOfAcl(Path(dirs.src, "page")), absl::StrCat(kOpens, "4092"));
    EXPECT_EQ(UsesOfAcl(Path(dirs.src, "more")), absl::StrCat(kOpens, "4100"));
    EXPECT_EQ(UsesOfAcl(Path(dirs.mounted, "page")),
              absl::StrCat(kOpens, "4092"));
    EXPECT_EQ(UsesOfAcl(Path(dirs.mounted, "more")),
              "owner ok, named E2BIG, stranger E2BIG, root E2BIG, ACL E2BIG");
    // Nor is one set through dcfs (fs/fuse/acl.c:fuse_set_acl).
    EXPECT_EQ(Outcome(MakeAlicesFileWithAcl(Path(dirs.mounted, "set"),
                                            kEntriesOfAPage + 1)),
              "E2BIG");
  }
  EXPECT_EQ(Outcome(MakeAlicesFileWithAcl(Path(Native(), "long_acl"),
                                          kEntriesOfAPage + 1)),
            "ENOSPC");
}

// What an open of `path` for reading says to bob.
std::string BobOpens(const std::string &path) {
  absl::StatusOr<std::string> opened =
      InChildHolding(Bob(), {}, [&]() -> absl::StatusOr<std::string> {
        return Outcome(BackingOpenat(DirFd::kCwd, path, O_RDONLY).status());
      });
  return opened.ok() ? *opened : opened.status().ToString();
}

// alice's chmod 0600 of her file at `path`: the file and bob's open of it
// before, what the chmod says, and both again.
std::string ChmodToOwnerOnly(const std::string &path) {
  std::string before = absl::StrCat(Owner(path), " bob ", BobOpens(path));
  absl::StatusOr<std::string> changed =
      InChildHolding(Alice(), {}, [&]() -> absl::StatusOr<std::string> {
        return Outcome(syscalls::chmod(path, kOwnerOnly));
      });
  return absl::StrCat(before, "; ",
                      changed.ok() ? *changed : changed.status().ToString(),
                      "; ", Owner(path), " bob ", BobOpens(path));
}

// A chmod that returns an error can have changed the mode: a file system puts
// the mode into the inode, then changes the ACL, and returns the error of that
// (fs/ext4/inode.c:ext4_setattr's posix_acl_chmod, Linux v6.18; btrfs and xfs
// too). So dcfs has the kernel forget the attributes after one that failed.
//
// Here the disk is full, and the ACL, which is too long for the inode, is in
// one block for both files that have it (fs/ext4/xattr.c:ext4_xattr_block_set):
// a change of one's takes a new block.
TEST(CallerCapabilitiesTest, AChmodThatFailsCanHaveChangedTheMode) {
  auto prepare = [](const std::string &dir) -> absl::Status {
    constexpr size_t kEntries = 64;  // chosen: 516 bytes, of a block's 4096
    RETURN_IF_ERROR(MakeAlicesFileWithAcl(Path(dir, "changed"), kEntries));
    return MakeAlicesFileWithAcl(Path(dir, "other"), kEntries);
  };
  // Made before dcfs starts: the kernel keeps no attributes of a file that
  // was written through dcfs.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartReserveDisk("failed_chmod", prepare));
  ASSERT_THAT(prepare(disk->native()), IsOk());
  constexpr std::string_view kWant =
      "1000:1000 660 bob ok; ENOSPC; 1000:1000 600 bob EACCES";
  EXPECT_EQ(ChmodToOwnerOnly(Path(disk->native(), "changed")), kWant);
  EXPECT_EQ(ChmodToOwnerOnly(Path(disk->mountpoint(), "changed")), kWant);
}

// Links alice's file in `dir`, as her holding `caps`, to names of 200 bytes in
// its directory "links" until one fails: how many went, and what the last one
// said. The names are the number of `caps`' own.
std::string LinkUntilRefused(const std::string &dir,
                             std::span<const int> caps) {
  // The directory's one block of 4096 bytes holds 19 of these names.
  constexpr int kLinks = 100;
  constexpr size_t kLongName = 200;
  absl::StatusOr<std::string> made =
      InChildHolding(Alice(), caps, [&]() -> absl::StatusOr<std::string> {
        int links = 0;
        absl::Status last = absl::OkStatus();
        while (links < kLinks && last.ok()) {
          std::string name = absl::StrCat(dir, "/links/", caps.size(), "-",
                                          links, std::string(kLongName, 'n'));
          last = BackingLinkat(DirFd::kCwd, Path(dir, "linked"), DirFd::kCwd,
                               name, 0);
          if (last.ok()) ++links;
        }
        return absl::StrCat(links, " links, then ", Outcome(last));
      });
  return made.ok() ? *made : made.status().ToString();
}

// A new name can need a block of the directory, which ext4 gives out of root's
// reserve to root alone (fs/ext4/balloc.c:ext4_has_free_clusters, Linux v6.18):
// so dcfs makes a link as the caller.
TEST(CallerCapabilitiesTest, ALinkUsesRootsReserveAsNatively) {
  auto prepare = [](const std::string &dir) -> absl::Status {
    RETURN_IF_ERROR(WriteFile(Path(dir, "linked"), "data"));
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, Path(dir, "linked"), kAliceUid,
                                    kAliceGid, 0));
    return MakeDir(Path(dir, "links"), kAliceUid, kAliceGid, kDirMode);
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DiskUnderDcfs> disk,
                       StartReserveDisk("reserved_link", prepare));
  ASSERT_THAT(prepare(disk->native()), IsOk());
  constexpr std::string_view kWant = "19 links, then ENOSPC";
  EXPECT_EQ(LinkUntilRefused(disk->native(), {}), kWant);
  EXPECT_EQ(LinkUntilRefused(disk->mountpoint(), {}), kWant);
  // The capabilities that dcfs's call has whoever the caller is (LinkFd).
  EXPECT_EQ(LinkUntilRefused(
                disk->native(),
                std::array{CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH, CAP_FOWNER}),
            "0 links, then ENOSPC");
}

}  // namespace
}  // namespace dcfs
