// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The ioctls that DirCacheFS answers itself, passes on or refuses.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/fscrypt.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_counters.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/spinup_estimate.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;

TEST_F(DirCacheFSTest, IoctlForwardsItsAllowlist) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  int flags = 0;
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  }
  auto output = [](const Reply &reply) {
    return reply.payload.substr(sizeof(struct fuse_ioctl_out));
  };
  // A get: the backing flags (no open needed: by handle).
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int got = 0;
  ASSERT_EQ(output(get).size(), sizeof(got));
  ReadBytes(output(get), got);
  EXPECT_EQ(got, flags);
  // A set: the flags, and the attributes (ctime) refreshed after.
  const int nodump = flags | FS_NODUMP_FL;
  std::string in(reinterpret_cast<const char *>(&nodump), sizeof(nodump));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, in, 0).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  EXPECT_THAT(attr.times,
              Optional(Field(&StatxTimeSet::ctime,
                             absl::FromUnixSeconds(st.st_ctim.tv_sec) +
                                 absl::Nanoseconds(st.st_ctim.tv_nsec))));
  // A directory's (FUSE_IOCTL_DIR), and the generation.
  EXPECT_EQ(Ioctl(d, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_DIR).error,
            0);
  Reply version = Ioctl(f, FS_IOC_GETVERSION, "", sizeof(long));
  ASSERT_EQ(version.error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  uint32_t gen = 0;
  ReadBytes(output(version), gen);
  EXPECT_EQ(gen, attr.backing_gen);
  // Not forwarded: ENOTTY; a set the backing filesystem refuses: its errno.
  EXPECT_EQ(Ioctl(f, FS_IOC_GET_ENCRYPTION_POLICY,
                  std::string(sizeof(struct fscrypt_policy_v1), '\0'), 0)
                .error,
            -ENOTTY);
  EXPECT_EQ(Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_COMPAT).error,
            -ENOTTY);
  const int bogus = -1;
  std::string bad(reinterpret_cast<const char *>(&bogus), sizeof(bogus));
  EXPECT_NE(Ioctl(f, FS_IOC_SETFLAGS, bad, 0).error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(Ioctl(12345, FS_IOC_GETFLAGS, "", sizeof(int)).error, -ESTALE);
  // A change of the casefold flag is refused before the backing
  // filesystem sees it (review M1), whatever it would say.
  const int casefold = got | FS_CASEFOLD_FL;
  std::string cf(reinterpret_cast<const char *>(&casefold), sizeof(casefold));
  EXPECT_EQ(Ioctl(d, FS_IOC_SETFLAGS, cf, 0, FUSE_IOCTL_DIR).error,
            -EOPNOTSUPP);
  // Either way: a directory that has the flag (the backing answers a get
  // with it) loses it no more than one without it gets it.
  FsIoctl() = {
      .enabled = true, .cmd = FS_IOC_GETFLAGS, .in_size = 0, .answer = cf};
  std::string plain(reinterpret_cast<const char *>(&got), sizeof(got));
  EXPECT_EQ(Ioctl(d, FS_IOC_SETFLAGS, plain, 0, FUSE_IOCTL_DIR).error,
            -EOPNOTSUPP);
  // Nor is a set sent if the flags it would change cannot be read.
  FsIoctl() = {.enabled = true, .cmd = FS_IOC_GETFLAGS, .err = EIO};
  EXPECT_EQ(Ioctl(d, FS_IOC_SETFLAGS, plain, 0, FUSE_IOCTL_DIR).error, -EIO);
}

// An ioctl the backing refuses after phase 1 forgot the attributes reads
// them again there and then: the next stat is served from the cache.
TEST_F(DirCacheFSTest, AfterAFailedIoctlAStatReadsNoBacking) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  FsIoctl() = {.enabled = true, .cmd = FS_IOC_SETFLAGS, .err = EPERM};
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, std::string(sizeof(int), '\0'), 0).error,
            -EPERM);
  ASSERT_EQ(FsIoctl().calls, 1) << "the backing was not asked";
  counter_.Reset();
  EXPECT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// The four ioctls the kernel makes itself, for its fileattr calls, each want a
// reply of the struct fuse_ioctl_out and exactly the bytes the request says,
// the whole argument of a get and none of a set: a longer or a shorter one
// fails the caller's call (fs/fuse/ioctl.c:fuse_priv_ioctl, which does not set
// out_argvar, and fs/fuse/dev.c:fuse_copy_out_args (Linux v6.18)).
TEST_F(DirCacheFSTest, TheKernelsOwnIoctlsAreAnsweredWithExactlyTheirBytes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  constexpr size_t kHeader = sizeof(struct fuse_ioctl_out);
  struct Pair {
    unsigned int get;
    unsigned int set;
    uint32_t size;
  };
  for (const Pair &pair : {Pair{.get = FS_IOC_GETFLAGS,
                                .set = FS_IOC_SETFLAGS,
                                .size = sizeof(int)},
                           Pair{.get = FS_IOC_FSGETXATTR,
                                .set = FS_IOC_FSSETXATTR,
                                .size = sizeof(struct fsxattr)}}) {
    SCOPED_TRACE(pair.size);
    Reply get = Ioctl(f, pair.get, "", pair.size);
    ASSERT_EQ(get.error, 0);
    ASSERT_EQ(get.payload.size(), kHeader + pair.size);
    Reply set = Ioctl(f, pair.set, get.payload.substr(kHeader), 0);
    ASSERT_EQ(set.error, 0);
    EXPECT_EQ(set.payload.size(), kHeader);
  }
}

// chosen: a caller without capabilities (FuseRequest::Caller vouches for
// none of a forged request whose uid is not the harness's).
constexpr uid_t kNoCapsUid = 1000;

// chosen: a range none of the filesystems would write back, so that only a
// copy can show it.
constexpr struct fstrim_range kSentRange = {.start = 1, .len = 2, .minlen = 3};

constexpr struct fstrim_range kWroteRange = {
    .start = 7, .len = 11, .minlen = 13};

// chosen: a length below ext4's 4 KiB block, which FITRIM refuses.
constexpr uint64_t kBelowABlock = 512;

// One byte more than ext4 keeps of a label (EXT4_LABEL_MAX, fs/ext4/ext4.h).
constexpr size_t kExt4LabelTooLong = 17;

// The bytes of `value`, as an ioctl's argument.
template <typename T>
std::string ArgBytes(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// A label in the char[FSLABEL_MAX] the label ioctls take, NUL-padded.
std::string LabelArg(std::string_view label) {
  std::string arg(label);
  arg.resize(FSLABEL_MAX, '\0');
  return arg;
}

// An ioctl reply's output, after its fuse_ioctl_out.
std::string IoctlOutput(const Reply &reply) {
  if (reply.payload.size() < sizeof(struct fuse_ioctl_out)) return "";
  return reply.payload.substr(sizeof(struct fuse_ioctl_out));
}

// AsRootWithout of CAP_SYS_ADMIN.
Reply AsRootWithoutCapSysAdmin(absl::FunctionRef<Reply()> request) {
  return AsRootWithout(CAP_SYS_ADMIN, request);
}

// The kernel answers EIO for a reply with more bytes than an ioctl's out_size
// (fs/fuse/ioctl.c:fuse_do_ioctl (Linux v6.12, v6.18 and v7.3-rc7)). So however
// much of its argument the backing filesystem writes, dcfs's reply has no more
// than the request has room for. The ioctls the kernel makes itself are in
// TheKernelsOwnIoctlsAreAnsweredWithExactlyTheirBytes, and FS_IOC_SHUTDOWN is
// answered with no bytes.
TEST_F(DirCacheFSTest, AnIoctlsReplyIsNoLongerThanItsRoom) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // Open, so that dcfs does not open it by its handle, which asks for the
  // generation too (FS_IOC_GETVERSION).
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  struct Written {
    uint32_t cmd;
    size_t bytes;  // of its argument, by the backing filesystem
  };
  for (const Written &written :
       {Written{.cmd = FS_IOC_GETVERSION, .bytes = sizeof(int)},
        Written{.cmd = FITRIM, .bytes = sizeof(struct fstrim_range)},
        Written{.cmd = FS_IOC_GETFSLABEL, .bytes = FSLABEL_MAX}}) {
    for (uint32_t room : {0u, 1u}) {
      for (int err : {0, ENOSPC}) {
        SCOPED_TRACE(absl::StrCat(written.cmd, " ", room, " ", err));
        auto unprobe = ProbeIoctl(written.cmd, err);
        FsIoctl().answer = std::string(written.bytes, 'x');
        Reply reply = Ioctl(f, written.cmd, "", room);
        EXPECT_EQ(IoctlResult(reply), -err);
        EXPECT_EQ(FsIoctl().calls, 1);
        EXPECT_LE(IoctlOutput(reply).size(), room);
      }
    }
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// russ, 2026-12-11: "Behave like the backing". FITRIM, FS_IOC_GETFSLABEL
// and FS_IOC_SETFSLABEL go to a descriptor on the object they are sent on
// (the root directory as fstrim(8) sends them, FUSE_IOCTL_DIR; a file, open
// or not), as the caller: its filesystem uid, and CAP_SYS_ADMIN exactly when
// /proc shows the caller holding it, root included (a root that dropped it
// does not trim with the daemon's). The argument goes down as it came, and
// the backing filesystem's refusal comes back as it is. The backing's
// answer is made up here (FsIoctl()'s err, ENOSPC, which none of them
// gives), so that nothing is trimmed or relabelled.
TEST_F(DirCacheFSTest, TrimAndLabelIoctlsGoToTheObjectAsTheCaller) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat root_st,
                       BackingFstatat(DirFd::Cwd(), source_));
  ASSERT_OK_AND_ASSIGN(struct stat f_st,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  struct fstrim_range range = kSentRange;
  struct Command {
    unsigned int cmd;
    std::string in;
    uint32_t out_size;
  };
  Command commands[] = {
      {.cmd = FITRIM,
       .in = ArgBytes(range),
       .out_size = sizeof(struct fstrim_range)},
      {.cmd = FS_IOC_GETFSLABEL, .in = "", .out_size = FSLABEL_MAX},
      {.cmd = FS_IOC_SETFSLABEL, .in = LabelArg("dcfs"), .out_size = 0},
  };
  struct Target {
    std::string name;
    InodeId id;
    uint32_t flags;
    ino_t ino;
  };
  Target targets[] = {
      {.name = "root",
       .id = kRootInode,
       .flags = FUSE_IOCTL_DIR,
       .ino = root_st.st_ino},
      {.name = "file", .id = f, .flags = 0, .ino = f_st.st_ino},
  };
  for (const Command &c : commands) {
    for (const Target &t : targets) {
      struct Caller {
        std::string name;
        uid_t uid;
        bool holds_cap_sys_admin;
      };
      for (const Caller &caller :
           {Caller{.name = "root", .uid = 0, .holds_cap_sys_admin = true},
            Caller{.name = "root without CAP_SYS_ADMIN",
                   .uid = 0,
                   .holds_cap_sys_admin = false},
            Caller{.name = "user",
                   .uid = kNoCapsUid,
                   .holds_cap_sys_admin = false}}) {
        SCOPED_TRACE(absl::StrCat(c.cmd, " ", t.name, " ", caller.name));
        uid_t uid = caller.uid;
        auto unprobe = ProbeIoctl(c.cmd, ENOSPC);
        FsIoctl().in_size = c.in.size();
        auto request = [&] {
          return Ioctl(t.id, c.cmd, c.in, c.out_size, t.flags, uid, uid);
        };
        Reply reply = uid == 0 && !caller.holds_cap_sys_admin
                          ? AsRootWithoutCapSysAdmin(request)
                          : request();
        EXPECT_EQ(IoctlResult(reply), -ENOSPC);
        EXPECT_EQ(FsIoctl().calls, 1);
        EXPECT_EQ(FsIoctl().in, c.in);
        EXPECT_EQ(FsIoctl().fsuid, uid);
        EXPECT_EQ(FsIoctl().cap_sys_admin, caller.holds_cap_sys_admin);
        EXPECT_EQ(FsIoctl().object.st_ino, t.ino);
        EXPECT_EQ(FsIoctl().object.st_dev, root_st.st_dev);
      }
    }
  }
  // The thread is root again after each.
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// What the backing filesystem answers through dcfs is what it answers
// natively (on this test's ext4): the label it holds, NUL-padded to
// FSLABEL_MAX (ext4 copies out 17 bytes; the rest of the reply is zeros,
// not whatever dcfs's buffer held), the label set through dcfs, a label too
// long (EINVAL), a set by a caller without CAP_SYS_ADMIN (EPERM) where a
// get is answered; and FITRIM's range back, its EINVAL for a length below a
// block and its EPERM without CAP_SYS_ADMIN. A 32-bit caller's are
// forwarded too: their arguments have one layout.
TEST_F(DirCacheFSTest, TrimAndLabelIoctlsAnswerAsTheBacking) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor native,
      BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
  auto native_label = [&]() -> std::string {
    std::string buf(FSLABEL_MAX, '\0');
    CHECK_OK(BackingIoctl<FS_IOC_GETFSLABEL>(native, buf.data()));
    return buf.substr(0, buf.find('\0'));
  };
  std::string set = LabelArg("native");
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFSLABEL>(native, set.data()), IsOk());

  Reply get =
      Ioctl(kRootInode, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, FUSE_IOCTL_DIR);
  ASSERT_EQ(get.error, 0);
  EXPECT_EQ(IoctlOutput(get), LabelArg("native"));
  EXPECT_EQ(Ioctl(kRootInode, FS_IOC_SETFSLABEL, LabelArg("viadcfs"), 0,
                  FUSE_IOCTL_DIR)
                .error,
            0);
  EXPECT_EQ(native_label(), "viadcfs");
  // ext4 keeps 16 bytes (EXT4_LABEL_MAX).
  std::string too_long = LabelArg(std::string(kExt4LabelTooLong, 'L'));
  absl::Status natively =
      BackingIoctl<FS_IOC_SETFSLABEL>(native, too_long.data()).status();
  EXPECT_EQ(StatusToErrno(natively), EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FS_IOC_SETFSLABEL, too_long, 0)), -EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FS_IOC_SETFSLABEL, LabelArg("bob"), 0, 0,
                              kNoCapsUid, kNoCapsUid)),
            -EPERM);
  // A root that dropped CAP_SYS_ADMIN is refused as natively.
  EXPECT_EQ(IoctlResult(AsRootWithoutCapSysAdmin([&] {
              return Ioctl(f, FS_IOC_SETFSLABEL, LabelArg("root"), 0);
            })),
            -EPERM);
  Reply got =
      Ioctl(f, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, 0, kNoCapsUid, kNoCapsUid);
  EXPECT_EQ(got.error, 0);
  EXPECT_EQ(IoctlOutput(got), LabelArg("viadcfs"));
  Reply compat =
      Ioctl(f, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, FUSE_IOCTL_COMPAT);
  EXPECT_EQ(compat.error, 0);
  EXPECT_EQ(IoctlOutput(compat), LabelArg("viadcfs"));

  struct fstrim_range whole = {
      .start = 0, .len = std::numeric_limits<uint64_t>::max(), .minlen = 0};
  Reply trimmed = Ioctl(kRootInode, FITRIM, ArgBytes(whole),
                        sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  ASSERT_EQ(trimmed.error, 0);
  ASSERT_EQ(IoctlOutput(trimmed).size(), sizeof(struct fstrim_range));
  struct fstrim_range back = {};
  ReadBytes(IoctlOutput(trimmed), back);
  EXPECT_EQ(back.start, 0u);
  ASSERT_OK_AND_ASSIGN(struct statvfs vfs, BackingFstatvfs(native));
  EXPECT_LE(back.len, uint64_t{vfs.f_blocks} * vfs.f_frsize);
  struct fstrim_range short_range = {
      .start = 0, .len = kBelowABlock, .minlen = 0};
  struct fstrim_range native_short = short_range;
  EXPECT_EQ(StatusToErrno(BackingIoctl<FITRIM>(native, &native_short).status()),
            EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FITRIM, ArgBytes(short_range),
                              sizeof(struct fstrim_range))),
            -EINVAL);
  EXPECT_EQ(
      IoctlResult(Ioctl(f, FITRIM, ArgBytes(whole), sizeof(struct fstrim_range),
                        0, kNoCapsUid, kNoCapsUid)),
      -EPERM);
  EXPECT_EQ(IoctlResult(AsRootWithoutCapSysAdmin([&] {
              return Ioctl(f, FITRIM, ArgBytes(whole),
                           sizeof(struct fstrim_range));
            })),
            -EPERM);
  EXPECT_EQ(Ioctl(f, FITRIM, ArgBytes(whole), sizeof(struct fstrim_range),
                  FUSE_IOCTL_COMPAT)
                .error,
            0);
  // None of them is a mutation: nothing is dirty, f's attributes are valid.
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(Dirty(), Not(Contains(kRootInode)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
}

// F1442 (russ, 2026-12-11: "For filesystem shutdown on a dcfs mount, yes I
// want it. Behave like the backing."; 2026-12-19: "Read the caller's
// memory"). FS_IOC_SHUTDOWN reaches dcfs as the pointer alone, so dcfs reads
// the flag at it in the caller's memory and sends the backing filesystem
// that flag, unchanged, on the object the ioctl was sent on, as the caller
// with its own CAP_SYS_ADMIN (FilesystemIoctlFd's rule); from a 32-bit
// caller too, whose argument is the same u32. The reply carries no bytes,
// so the caller's u32 stays as it was, as natively. The backing's answer is
// made up here (FsIoctl()'s answer: nothing written, 0), so that nothing is
// stopped.
TEST_F(DirCacheFSTest, AShutdownGoesToTheBackingWithTheCallersOwnFlag) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(struct stat root_st,
                       BackingFstatat(DirFd::Cwd(), source_));
  ASSERT_OK_AND_ASSIGN(struct stat f_st,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  struct Target {
    std::string name;
    InodeId id;
    uint32_t flags;
    ino_t ino;
  };
  Target targets[] = {
      {.name = "root",
       .id = kRootInode,
       .flags = FUSE_IOCTL_DIR,
       .ino = root_st.st_ino},
      {.name = "file", .id = f, .flags = 0, .ino = f_st.st_ino},
  };
  for (uint32_t flag :
       {kShutdownDefault, kShutdownLogflush, kShutdownNologflush}) {
    for (const Target &t : targets) {
      for (uint32_t compat : {0u, static_cast<uint32_t>(FUSE_IOCTL_COMPAT)}) {
        SCOPED_TRACE(
            absl::StrCat("flag ", flag, " ", t.name, " compat ", compat));
        auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
        FsIoctl().in_size = sizeof(uint32_t);
        FsIoctl().answer = "";
        uint32_t value = flag;
        Reply reply = ShutdownIoctl(t.id, &value, t.flags | compat);
        EXPECT_EQ(IoctlResult(reply), 0);
        EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
        EXPECT_EQ(FsIoctl().calls, 1);
        EXPECT_FALSE(FsIoctl().arg_null);
        EXPECT_EQ(FsIoctl().in, ArgBytes(value));
        EXPECT_EQ(FsIoctl().fsuid, 0u);
        EXPECT_TRUE(FsIoctl().cap_sys_admin);
        EXPECT_EQ(FsIoctl().object.st_ino, t.ino);
        EXPECT_EQ(FsIoctl().object.st_dev, root_st.st_dev);
      }
    }
  }
}

// F1442: the shutdown goes as the caller, and the backing's refusal comes
// back as it is, with no bytes: its EPERM, or the ENOTTY of one without the
// ioctl (btrfs before Linux 7.1; kernel_facts_shutdown_test.cc). dcfs reads
// the caller's memory only for a caller holding CAP_SYS_ADMIN, which the
// backing checks first: any other's flag goes down unread, as a null
// pointer (a read may fault in a page of a filesystem that never answers;
// dcfs serves on one thread). /proc vouches for no capability of a caller
// outside dcfs's pid namespace (pid 0). The probe makes up the refusals.
TEST_F(DirCacheFSTest, AShutdownGoesAsTheCallerAndItsRefusalComesBack) {
  Start();
  struct Caller {
    std::string name;
    uid_t uid;
    bool holds_cap_sys_admin;
    bool outside_pid_namespace;
    int refusal;
  };
  for (const Caller &caller :
       {Caller{.name = "root without CAP_SYS_ADMIN",
               .uid = 0,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = false,
               .refusal = EPERM},
        Caller{.name = "user",
               .uid = kNoCapsUid,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = false,
               .refusal = EPERM},
        Caller{.name = "root outside dcfs's pid namespace",
               .uid = 0,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = true,
               .refusal = EPERM},
        Caller{.name = "root on a filesystem without it",
               .uid = 0,
               .holds_cap_sys_admin = true,
               .outside_pid_namespace = false,
               .refusal = ENOTTY}}) {
    SCOPED_TRACE(caller.name);
    auto unprobe =
        ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), caller.refusal);
    FsIoctl().in_size = sizeof(uint32_t);
    uint32_t value = kShutdownNologflush;
    auto request = [&] {
      return ShutdownIoctl(kRootInode, &value, FUSE_IOCTL_DIR, caller.uid);
    };
    if (caller.outside_pid_namespace) request_pid_ = 0;
    Reply reply = caller.uid == 0 && !caller.holds_cap_sys_admin &&
                          !caller.outside_pid_namespace
                      ? AsRootWithoutCapSysAdmin(request)
                      : request();
    request_pid_.reset();
    EXPECT_EQ(IoctlResult(reply), -caller.refusal);
    EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_EQ(FsIoctl().fsuid, caller.uid);
    EXPECT_EQ(FsIoctl().cap_sys_admin, caller.holds_cap_sys_admin);
    EXPECT_EQ(FsIoctl().arg_null, !caller.holds_cap_sys_admin);
  }
}

// F1442: a flag the caller could not read itself goes down as a null
// pointer (process_vm_readv's EFAULT or a short count:
// kernel_facts_test.cc:ProcessVmReadvFactsTest), so the backing answers as
// natively for a bad pointer and stops nothing (it checks the capability,
// then faults: kernel_facts_shutdown_test.cc). The pointers: a PROT_NONE
// page of zeros (a forced read, /proc/<pid>/mem's, would stop the
// filesystem), half-readable bytes, 2^62 (above x86-64's TASK_SIZE_MAX:
// arch/x86/include/asm/page_64_types.h, Linux v7.3-rc7), and the last
// address (a negative off_t). The probe stands in for the backing (EFAULT).
TEST_F(DirCacheFSTest, AShutdownWhoseFlagIsNotThereGoesDownAsANullPointer) {
  Start();
  // x86-64's PAGE_SIZE (arch/x86/include/asm/page_types.h, Linux v7.3-rc7).
  constexpr size_t kPageBytes = 4096;
  // Two pages: the first readable, the second not (mapped over PROT_NONE).
  ASSERT_OK_AND_ASSIGN(
      void *pages,
      syscalls::mmap(nullptr, 2 * kPageBytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, FileDescriptor(), 0));
  auto both = SpanOf(static_cast<std::byte *>(pages), 2 * kPageBytes);
  std::byte *second = &both[kPageBytes];
  ASSERT_THAT(syscalls::mmap(second, kPageBytes, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                             FileDescriptor(), 0)
                  .status(),
              IsOk());
  struct Pointer {
    std::string name;
    uint64_t address;
  };
  for (const Pointer &p :
       {Pointer{.name = "PROT_NONE",
                .address = reinterpret_cast<uint64_t>(second)},
        Pointer{.name = "half readable",
                .address = reinterpret_cast<uint64_t>(&both[kPageBytes - 2])},
        Pointer{.name = "above user space", .address = uint64_t{1} << 62},
        Pointer{.name = "the last address", .address = ~uint64_t{0}}}) {
    SCOPED_TRACE(p.name);
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), EFAULT);
    Reply reply = ShutdownIoctlAt(kRootInode, p.address, FUSE_IOCTL_DIR);
    EXPECT_EQ(IoctlResult(reply), -EFAULT);
    EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_TRUE(FsIoctl().arg_null);
  }
  EXPECT_THAT(syscalls::munmap(pages, 2 * kPageBytes), IsOk());
}

// FITRIM's range goes down as the caller sent it and comes back as the
// backing filesystem wrote it, all of it: here a range no filesystem would
// write (FsIoctl() answers, the real ioctl does not run), so that only a
// copy can show it.
TEST_F(DirCacheFSTest, ATrimsRangeComesBackAsTheBackingWroteIt) {
  Start();
  struct fstrim_range sent = kSentRange;
  struct fstrim_range wrote = kWroteRange;
  auto unprobe = ProbeIoctl(FITRIM);
  FsIoctl().in_size = sizeof(sent);
  FsIoctl().answer = ArgBytes(wrote);
  Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(sent),
                      sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  ASSERT_EQ(reply.error, 0);
  EXPECT_EQ(FsIoctl().in, ArgBytes(sent));
  EXPECT_EQ(IoctlOutput(reply), ArgBytes(wrote));
}

// Records each request's end status and its reply's errno, in order.
class RequestOutcomes : public ProtocolEvents {
 public:
  void RequestEnd(Context &, const absl::Status &status) override {
    ends.push_back(StatusToErrno(status));
  }
  void Replied(Context &, int errnum) override { replies.push_back(errnum); }
  std::vector<int> ends;
  std::vector<int> replies;
};

// A forwarded ioctl that the backing failed is a failed request to the
// protocol events and the request's log, though its reply is ReplyIoctl's
// result with a buffer, not ReplyErrno: the end status and the reply's errno
// (fuse_dispatch.cc's Serve; TraceRecorder's `errno`) are the backing's; a
// success is 0 in both.
TEST_F(DirCacheFSTest, AFailedForwardedIoctlIsAFailedRequest) {
  Start();
  RequestOutcomes outcomes;
  observers_->Add(&outcomes);
  {
    auto unprobe = ProbeIoctl(FITRIM, EOPNOTSUPP);
    EXPECT_EQ(IoctlResult(Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                                sizeof(struct fstrim_range), FUSE_IOCTL_DIR)),
              -EOPNOTSUPP);
  }
  {
    auto unprobe = ProbeIoctl(FITRIM);
    FsIoctl().answer = ArgBytes(kWroteRange);
    EXPECT_EQ(IoctlResult(Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                                sizeof(struct fstrim_range), FUSE_IOCTL_DIR)),
              0);
  }
  observers_->Remove(&outcomes);
  EXPECT_THAT(outcomes.ends, ElementsAre(EOPNOTSUPP, 0));
  EXPECT_THAT(outcomes.replies, ElementsAre(EOPNOTSUPP, 0));
}

// Known limit (docs/design.md, "Discard and the label"): a caller outside
// dcfs's pid namespace comes with pid 0, for which /proc has nothing to vouch
// for (FuseRequest::CallerWithItsCapabilities), so a root there makes FITRIM
// and a label set with no capability, and gets the backing's EPERM where
// natively a root holding CAP_SYS_ADMIN in the init user namespace succeeds.
TEST_F(DirCacheFSTest, ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin) {
  Start();
  request_pid_ = 0;
  auto unprobe = ProbeIoctl(FITRIM, ENOSPC);
  Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                      sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  request_pid_.reset();
  EXPECT_EQ(IoctlResult(reply), -ENOSPC);
  EXPECT_EQ(FsIoctl().calls, 1);
  EXPECT_EQ(FsIoctl().fsuid, 0u);
  EXPECT_FALSE(FsIoctl().cap_sys_admin);
}

// Whether the calling thread's effective set holds CAP_SYS_RESOURCE.
bool HoldsCapSysResource() {
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  return sets.ok() && sets->effective.Has(CAP_SYS_RESOURCE);
}

// An FS_IOC_SETFLAGS carries CAP_SYS_RESOURCE exactly when /proc shows the
// caller holding it, root included (FlagsSetFd): ext4's journal-data
// flag asks for it, and only the backing checks it (docs/design.md, "Caller
// credentials", rule 2). The thread that served it holds it again after.
// The backing's answer is made up (ENOSPC), so no flag changes.
TEST_F(DirCacheFSTest, AFlagsSetCarriesTheCallersOwnCapSysResource) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::string in = ArgBytes(FS_NODUMP_FL);
  struct Caller {
    std::string name;
    uid_t uid;
    bool holds_cap_sys_resource;
  };
  for (const Caller &caller :
       {Caller{.name = "root", .uid = 0, .holds_cap_sys_resource = true},
        Caller{.name = "root without CAP_SYS_RESOURCE",
               .uid = 0,
               .holds_cap_sys_resource = false},
        Caller{.name = "user",
               .uid = kNoCapsUid,
               .holds_cap_sys_resource = false}}) {
    SCOPED_TRACE(caller.name);
    uid_t uid = caller.uid;
    auto unprobe = ProbeIoctl(FS_IOC_SETFLAGS, ENOSPC);
    FsIoctl().in_size = in.size();
    // The reply, and whether the serving thread holds CAP_SYS_RESOURCE
    // again after it.
    auto request = [&] {
      Reply reply = Ioctl(f, FS_IOC_SETFLAGS, in, 0, 0, uid, uid);
      return std::pair(reply, HoldsCapSysResource());
    };
    auto [reply, held_after] = uid == 0 && !caller.holds_cap_sys_resource
                                   ? AsRootWithout(CAP_SYS_RESOURCE, request)
                                   : request();
    EXPECT_EQ(IoctlResult(reply), -ENOSPC);
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_EQ(FsIoctl().fsuid, uid);
    EXPECT_EQ(FsIoctl().cap_sys_resource, caller.holds_cap_sys_resource);
    EXPECT_TRUE(held_after);
  }
}

// Any other call made for a root (here one that reads no more of /proc than its
// Caller) goes without CAP_SYS_RESOURCE only where /proc shows that its
// effective set lacks it: not for a root outside dcfs's pid namespace, of whom
// /proc says nothing.
TEST_F(DirCacheFSTest, ARootShownWithoutCapSysResourceCallsWithoutIt) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::string in = ArgBytes(fsxattr{});
  // Whether the backing call held it, and the serving thread after it.
  auto holds = [&] {
    auto unprobe = ProbeIoctl(FS_IOC_FSSETXATTR, ENOSPC);
    FsIoctl().in_size = in.size();
    EXPECT_EQ(IoctlResult(Ioctl(f, FS_IOC_FSSETXATTR, in, 0)), -ENOSPC);
    EXPECT_EQ(FsIoctl().calls, 1);
    return std::pair(FsIoctl().cap_sys_resource, HoldsCapSysResource());
  };
  EXPECT_EQ(holds(), std::pair(true, true));
  // Its permitted set keeps it.
  EXPECT_EQ(AsRootWithout(CAP_SYS_RESOURCE, holds), std::pair(false, true));
  request_pid_ = 0;
  EXPECT_EQ(AsRootWithout(CAP_SYS_RESOURCE, holds), std::pair(true, true));
  request_pid_.reset();
}

// Known limit (docs/design.md, "Caller credentials", rule 2): as for FITRIM
// (ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin), a root outside
// dcfs's pid namespace comes with pid 0, for which /proc vouches for
// nothing, so its FS_IOC_SETFLAGS goes without CAP_SYS_RESOURCE.
TEST_F(DirCacheFSTest,
       ARootOutsideDcfsPidNamespaceSetsFlagsWithoutCapSysResource) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  request_pid_ = 0;
  auto unprobe = ProbeIoctl(FS_IOC_SETFLAGS, ENOSPC);
  Reply reply = Ioctl(f, FS_IOC_SETFLAGS, ArgBytes(FS_NODUMP_FL), 0);
  request_pid_.reset();
  EXPECT_EQ(IoctlResult(reply), -ENOSPC);
  EXPECT_EQ(FsIoctl().calls, 1);
  EXPECT_EQ(FsIoctl().fsuid, 0u);
  EXPECT_FALSE(FsIoctl().cap_sys_resource);
  EXPECT_TRUE(HoldsCapSysResource());
}

// F1442: on a kernel without CONFIG_CROSS_MEMORY_ATTACH process_vm_readv(2)
// is ENOSYS, so dcfs cannot read a privileged caller's flag: it answers
// ENOTTY, as before it forwarded the ioctl ("not supported here"), stops
// nothing, and says why at WARNING once in the run. A caller without
// CAP_SYS_ADMIN is not read at all, and gets the backing's EPERM through a
// null pointer, as on any kernel. dcfs needs the option for this ioctl alone.
TEST_F(DirCacheFSTest, AShutdownWithoutProcessVmReadvIsEnotty) {
  Start();
  ProcessVmReadvErrno() = ENOSYS;
  WarningCapture warnings;
  uint32_t flag = kShutdownNologflush;
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
    FsIoctl().answer = "";
    EXPECT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)),
              -ENOTTY);
    EXPECT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)),
              -ENOTTY);
    EXPECT_EQ(FsIoctl().calls, 0);
  }
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), EPERM);
    EXPECT_EQ(IoctlResult(
                  ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR, kNoCapsUid)),
              -EPERM);
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_TRUE(FsIoctl().arg_null);
  }
  ProcessVmReadvErrno() = 0;
  EXPECT_THAT(warnings.lines,
              ElementsAre(HasSubstr("CONFIG_CROSS_MEMORY_ATTACH")));
}

// DCFS_IOC_SYNC (dcfs/dcfs_ioctl.h; row F1643): a sync point now, for any
// caller and on any node, from a 32-bit caller too: the backing synced, the
// dirty set cleared, the reply 0 only after.
TEST_F(DirCacheFSTest, TheSyncIoctlIsASyncPointForAnyCaller) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  Start();
  AllLogCapture log;
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_THAT(Dirty(), Not(IsEmpty()));
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR, kNoCapsUid,
                  kNoCapsUid)
                .error,
            0);
  EXPECT_THAT(Dirty(), IsEmpty());
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  EXPECT_EQ(
      Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR | FUSE_IOCTL_COMPAT)
          .error,
      0);
  EXPECT_THAT(Dirty(), IsEmpty());
  // Quiet at INFO: a program may ask any number of times. The line is
  // there at --v=1.
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "sync point: cleared"), 0)
      << log.Dump();
  ScopedVerbosity verbose(1);
  ASSERT_EQ(Mkdir(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "sync point: cleared"), 1)
      << log.Dump();
}

// DCFS_IOC_STATS (dcfs/dcfs_ioctl.h): what the cache answered, for any caller;
// asking for it is not counted.
TEST_F(DirCacheFSTest, TheStatsIoctlAnswersWhatTheCacheDid) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(absl::Time now, ctx_.now().ToStatusOr());
  ctx_.now = [&now]() -> ClockReading { return now; };
  uint64_t disk_ios = 0;
  fs_->spinups().WatchDisks(
      [&disk_ios]() -> absl::StatusOr<DiskIos> {
        return DiskIos{.completed = disk_ios};
      },
      now);
  auto ask = [this] {
    return StatsIn(Ioctl(kRootInode, kDcfsIocStats, "", sizeof(Stats),
                         FUSE_IOCTL_DIR, kNoCapsUid, kNoCapsUid));
  };
  Stats before = ask();
  now += absl::Hours(1);
  ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
  now += absl::Hours(1);
  ++disk_ios;
  ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
  Stats after = ask();
  EXPECT_EQ(after.metadata_requests, before.metadata_requests + 2);
  EXPECT_EQ(after.metadata_requests_from_cache,
            before.metadata_requests_from_cache + 2);
  EXPECT_EQ(after.sees_disks, 1);
  constexpr size_t kTwentyMinutes = 2;
  const Stats::Spindown &row = after.spindowns[kTwentyMinutes];
  EXPECT_EQ(absl::Seconds(row.spindown_seconds),
            kSpindownTimes[kTwentyMinutes]);
  EXPECT_EQ(row.spinups_without_dcfs, 1);
  EXPECT_EQ(row.spinups_with_dcfs, 1);
  EXPECT_EQ(row.left_out, 1);
}

// The cache's durable point failing under the ioctl (the WAL's fsync: an
// I/O error of the cache disk) is answered EIO and logged at once, as a
// periodic one's is (RunDueSyncPoint).
TEST_F(DirCacheFSTest, TheSyncIoctlLogsAFailedDurablePoint) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  AllLogCapture log;
  FsyncFailsFor() = WalInode();
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, -EIO);
  FsyncFailsFor() = 0;
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError, "fsync of the cache's WAL failed"),
      1)
      << log.Dump();
}

// A sync point that fails answers its errno, and keeps the dirty set: here
// a backing that went read-only during the run (SyncfsMadeDurable). Its
// warning is the periodic point's, once while it fails the same way.
TEST_F(DirCacheFSTest, TheSyncIoctlAnswersAFailedSync) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  std::vector<InodeId> dirty = Dirty();
  ASSERT_THAT(dirty, Not(IsEmpty()));
  AllLogCapture log;
  StatvfsReadOnly() = true;
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error,
              -EROFS);
  }
  StatvfsReadOnly() = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "periodic sync of the backing filesystems failed"),
            1)
      << log.Dump();
  EXPECT_THAT(Dirty(), ::testing::UnorderedElementsAreArray(dirty));
}

// A reply to the ioctl the kernel no longer waits for (its write fails with
// ENOENT: the request was interrupted, or the connection aborted) is no
// failure of dcfs: no ERROR, whether the sync point succeeded or failed, as
// for any other reply (FuseRequest::ReplyFailureAndLogIfNotOk).
TEST_F(DirCacheFSTest, TheSyncIoctlsReplyNobodyWaitsForLogsNoError) {
  Start();
  AllLogCapture log;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  StatvfsReadOnly() = true;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error,
            -EROFS);
  StatvfsReadOnly() = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
}

}  // namespace
}  // namespace dcfs
