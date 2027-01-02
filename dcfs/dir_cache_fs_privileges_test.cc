// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whose rights a request of DirCacheFS uses, and which setuid, setgid and
// capability bits a change of a file takes away.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process_in_call.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/capabilities.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// --- What the server refuses the caller (AskAsCaller) ------------------------

class AskedAsTheCallerTest : public DirCacheFSTest {
 protected:
  static constexpr uid_t kStranger = 4000;
  // <linux/fs.h>:__FMODE_EXEC, an execve(2)'s.
  static constexpr int kForExec = 1 << 5;

  // What a request of `uid`'s is answered.
  template <typename In>
  int As(uid_t uid, uint32_t opcode, InodeId id, const In &in,
         std::string_view name = {}) {
    std::string body;
    AppendBytes(body, in);
    if (!name.empty()) {
      body.append(name);
      body.push_back('\0');
    }
    return Send(opcode, static_cast<uint64_t>(id), body, uid, uid).error;
  }
  int OpenAs(uid_t uid, InodeId id, int flags) {
    struct fuse_open_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    return As(uid, FUSE_OPEN, id, in);
  }
  int TruncateAs(uid_t uid, InodeId id, uint32_t with) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE | with;
    return As(uid, FUSE_SETATTR, id, in);
  }
  int GetxattrAs(uid_t uid, InodeId id, std::string_view name) {
    return As(uid, FUSE_GETXATTR, id, fuse_getxattr_in{}, name);
  }
  int ListxattrAs(uid_t uid, InodeId id) {
    return As(uid, FUSE_LISTXATTR, id, fuse_getxattr_in{});
  }
};

// Where the kernel may let in one whom the server refuses it keeps no name, and
// each LOOKUP asks the server whether its caller may search (row F3093).
TEST_F(AskedAsTheCallerTest, AWalkIsAskedAboutWhereTheKernelMayBeWrong) {
  constexpr uid_t kNobody = 65534;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("closed"), 0700), IsOk());
  WriteFile(Path("closed/f"));
  Start();
  ctx_.filesystem.nfs4_acls = true;
  ctx_.filesystem.checks_the_requester = true;
  auto look_up_as = [&](uid_t uid, InodeId dir, std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return Send(FUSE_LOOKUP, static_cast<uint64_t>(dir), body, uid, uid).error;
  };
  // The list says what the mode does, which the kernel checks itself.
  ASSERT_OK_AND_ASSIGN(InodeId closed, Id("closed"));
  EXPECT_EQ(look_up_as(kStranger, closed, "none"), 0);
  auto [kept, f] = Lookup(closed, "f");
  ASSERT_EQ(kept.error, 0);
  EXPECT_GT(f.entry_valid, 0u);
  EXPECT_GT(Lookup(closed, "none").second.entry_valid, 0u);
  Forget(static_cast<InodeId>(f.nodeid), 1);

  // Of an owner whom the client cannot map, known after the chmod.
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("closed"), kNobody, 0, 0),
              IsOk());
  EXPECT_EQ(Chmod(closed, S_IFDIR | 0700).error, 0);
  EXPECT_EQ(look_up_as(kStranger, closed, "f"), -EACCES);
  EXPECT_EQ(look_up_as(kStranger, closed, "none"), -EACCES);
  auto [found, asked] = Lookup(closed, "f");
  ASSERT_EQ(found.error, 0);
  EXPECT_EQ(asked.entry_valid, 0u);
  EXPECT_EQ(asked.entry_valid_nsec, 0u);
  auto [missed, none] = Lookup(closed, "none");
  ASSERT_EQ(missed.error, 0);
  EXPECT_EQ(none.nodeid, 0u);
  EXPECT_EQ(none.entry_valid, 0u);
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(closed));
  EXPECT_EQ(entries["f"].entry_valid, 0u);
  // The kernel holds the name now, and any error but this one and EINTR has it
  // detach what is mounted there.
  EXPECT_EQ(look_up_as(kStranger, closed, "f"), -ENOMEM);
  EXPECT_EQ(look_up_as(kStranger, closed, "none"), -EACCES);
  // None is so long that the backing would have no such name.
  EXPECT_EQ(look_up_as(kStranger, closed, std::string(ctx_.name_max + 1, 'n')),
            -EACCES);

  // The server lets the owner in, whoever it is.
  EXPECT_EQ(look_up_as(kNobody, closed, "f"), 0);
  EXPECT_EQ(look_up_as(kNobody, closed, "none"), 0);

  // An error of the question detaches them no more than a refusal does, but
  // for an interrupted one, at which the kernel keeps them.
  OpenByHandleFailures() = {EINTR};
  EXPECT_EQ(look_up_as(kStranger, closed, "f"), -EINTR);
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(look_up_as(kStranger, closed, "f"), -ENOMEM);
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(look_up_as(kStranger, closed, "none"), -EIO);

  // With an ACL that cannot be read the kernel may be wrong too.
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("closed"), 0, 0, 0), IsOk());
  EXPECT_EQ(Chmod(closed, S_IFDIR | 0700).error, 0);
  EXPECT_GT(Lookup(closed, "none").second.entry_valid, 0u);
  FakeNfs4Acl() = "no list";
  EXPECT_EQ(Chmod(closed, S_IFDIR | 0700).error, 0);
  EXPECT_EQ(Lookup(closed, "none").second.entry_valid, 0u);
  // As with attributes that are not known.
  FakeNfs4Acl().reset();
  EXPECT_EQ(Chmod(closed, S_IFDIR | 0700).error, 0);
  EXPECT_GT(Lookup(closed, "none").second.entry_valid, 0u);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, closed), IsOk());
  EXPECT_EQ(Lookup(closed, "none").second.entry_valid, 0u);

  // One that is removed is asked about by its descriptor, and what the kernel
  // holds of its names is not known.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("removed"), 0700), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  InodeId removed =
      static_cast<InodeId>(Lookup(kRootInode, "removed").second.nodeid);
  ASSERT_EQ(
      Send(FUSE_RMDIR, static_cast<uint64_t>(kRootInode), NameBody("removed"))
          .error,
      0);
  EXPECT_EQ(look_up_as(kStranger, removed, "none"), -ENOMEM);

  // Of a directory that is gone the walk says so.
  FakeNfs4Acl() = "no list";
  EXPECT_EQ(Chmod(closed, S_IFDIR | 0700).error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("closed/f"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("closed"), AT_REMOVEDIR),
              IsOk());
  EXPECT_EQ(look_up_as(kStranger, closed, "none"), -ESTALE);
}

// So is a walk through a mountpoint that nothing is mounted over, and its
// listing, though it is served as empty (row F4230).
// No proof, and none was tried: the names of the mountpoints are a B-tree, and
// the proofs of whole requests leave mountpoints out (harness_read_request.cc).
TEST_F(AskedAsTheCallerTest, AnUncoveredMountpointIsAskedAboutToo) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0700), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  ctx_.filesystem.nfs4_acls = true;
  ctx_.filesystem.checks_the_requester = true;
  ASSERT_OK_AND_ASSIGN(InodeId mp, Id("mp"));
  auto look_up_as = [&](uid_t uid) {
    return Send(FUSE_LOOKUP, static_cast<uint64_t>(mp), NameBody("none"), uid,
                uid)
        .error;
  };
  EXPECT_EQ(look_up_as(0), -ENOENT);
  EXPECT_EQ(look_up_as(kStranger), -EACCES);
  EXPECT_EQ(As(kStranger, FUSE_OPENDIR, mp, fuse_open_in{}), -EACCES);
  // Neither the server nor the directory answers: the kernel may hold the name,
  // and would detach what is mounted there at any other error.
  OpenByHandleFailures() = {EIO, EIO};
  EXPECT_EQ(look_up_as(kStranger), -ENOMEM);
}

// The kernel let the caller through, by what the server does not know of; the
// file is dcfs's to open, and in the cache.
TEST_F(AskedAsTheCallerTest, WhatTheServerRefusesIsRefused) {
  WriteFile(Path("secret"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("secret"), 0600, 0), IsOk());
  ASSERT_THAT(BackingSetxattr(Path("secret"), "user.k", BlobOf("v"), 0),
              IsOk());
  WriteFile(Path("program"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("program"), 0711, 0), IsOk());
  WriteFile(Path("log"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("log"), 0622, 0), IsOk());
  WriteFile(Path("never"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("never"), 0711, 0), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("closed"), 0700), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId secret, Id("secret"));
  ASSERT_OK_AND_ASSIGN(InodeId program, Id("program"));
  ASSERT_OK_AND_ASSIGN(InodeId log, Id("log"));
  ASSERT_OK_AND_ASSIGN(InodeId closed, Id("closed"));

  // On a disk the kernel's check is the last word.
  EXPECT_EQ(OpenAs(kStranger, secret, O_RDONLY), 0);
  EXPECT_EQ(ListxattrAs(kStranger, secret), 0);

  ctx_.filesystem.checks_the_requester = true;
  EXPECT_EQ(OpenAs(kStranger, secret, O_RDONLY), -EACCES);
  EXPECT_EQ(OpenAs(0, secret, O_RDWR), 0);
  EXPECT_EQ(GetxattrAs(kStranger, secret, "user.k"), -EACCES);
  EXPECT_EQ(GetxattrAs(0, secret, "user.k"), 0);
  EXPECT_EQ(GetxattrAs(kStranger, secret, "security.none"), -ENODATA)
      << "of which nobody asks";
  EXPECT_EQ(ListxattrAs(kStranger, secret), -EACCES);
  EXPECT_EQ(TruncateAs(kStranger, secret, 0), -EACCES);
  EXPECT_EQ(TruncateAs(kStranger, secret, FATTR_FH), 0)
      << "by the descriptor's open";

  // Made by the name, a truncate to the size that the file has may leave its
  // mtime: that of now is then a change of its own.
  constexpr struct timespec kLongAgo[] = {{.tv_sec = 1, .tv_nsec = 0},
                                          {.tv_sec = 1, .tv_nsec = 0}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("secret"), kLongAgo, 0),
              IsOk());
  EXPECT_EQ(TruncateAs(0, secret, FATTR_MTIME | FATTR_MTIME_NOW), 0);
  ASSERT_OK_AND_ASSIGN(struct stat touched,
                       BackingFstatat(DirFd::Cwd(), Path("secret")));
  EXPECT_GT(touched.st_mtim.tv_sec, 1);

  EXPECT_EQ(ListxattrAs(kStranger, program), 0) << "it has no user.* names";

  // Each open asks for what it is for.
  EXPECT_EQ(OpenAs(kStranger, program, O_RDONLY), -EACCES);
  EXPECT_EQ(OpenAs(kStranger, program, O_RDONLY | kForExec), 0);
  EXPECT_EQ(OpenAs(kStranger, log, O_RDONLY), -EACCES);
  EXPECT_EQ(OpenAs(kStranger, log, O_RDWR), -EACCES);
  EXPECT_EQ(OpenAs(kStranger, log, O_WRONLY), 0);

  EXPECT_EQ(As(kStranger, FUSE_OPENDIR, closed, fuse_open_in{}), -EACCES);
  EXPECT_EQ(As(0, FUSE_OPENDIR, closed, fuse_open_in{}), 0);
  struct fuse_link_in link = {.oldnodeid = static_cast<uint64_t>(log)};
  EXPECT_EQ(As(kStranger, FUSE_LINK, closed, link, "l"), -EACCES);
  EXPECT_EQ(As(0, FUSE_LINK, closed, link, "l"), 0);

  // One whose bytes no cache has is read as the caller.
  ctx_.filesystem.checks_the_requester = false;
  ctx_.filesystem.derived_xattrs = "user.";
  EXPECT_EQ(GetxattrAs(kStranger, secret, "user.k"), -EACCES);
  EXPECT_EQ(GetxattrAs(0, secret, "user.k"), 0);
  ctx_.filesystem.derived_xattrs = "";
  ctx_.filesystem.checks_the_requester = true;

  // A server without xattrs is asked for none.
  ctx_.unsupported_xattrs = {"user."};
  EXPECT_EQ(GetxattrAs(kStranger, secret, "user.none"), -EOPNOTSUPP);

  // One that is removed and open is asked by its descriptor.
  ASSERT_NE(Lookup(kRootInode, "secret").second.nodeid, 0u);
  ASSERT_EQ(Unlink(kRootInode, "secret").error, 0);
  EXPECT_EQ(OpenAs(kStranger, secret, O_RDONLY), -EACCES);
  EXPECT_EQ(OpenAs(0, secret, O_RDONLY), 0);
  // As is one that is removed and was never opened.
  auto [found, never] = Lookup(kRootInode, "never");
  ASSERT_EQ(found.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "never").error, 0);
  InodeId removed = static_cast<InodeId>(never.nodeid);
  EXPECT_EQ(OpenAs(kStranger, removed, O_RDONLY), -EACCES);
  EXPECT_EQ(OpenAs(kStranger, removed, O_RDONLY | kForExec), 0);

  // One that is gone from the server cannot be asked about.
  WriteFile(Path("gone"));
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId gone, Id("gone"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), 0), IsOk());
  // Each time: the first takes its row.
  EXPECT_EQ(OpenAs(kStranger, gone, O_RDONLY), -ESTALE);
  EXPECT_EQ(OpenAs(kStranger, gone, O_RDONLY), -ESTALE);
  EXPECT_EQ(ListxattrAs(kStranger, gone), -ESTALE);
  EXPECT_EQ(GetxattrAs(kStranger, gone, "user.k"), -ESTALE);
}

// Where the server's yes is sure nothing is asked, and the cache answers alone;
// a mode that is older than the ACL makes nothing sure.
TEST_F(AskedAsTheCallerTest, WhatIsSureIsNotAsked) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("open"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("group"), 0755), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("open"), 0444, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("group"), 0440, 0), IsOk());
  WriteFile(Path("plain"));
  for (std::string_view name : {"user", "stale"}) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingSetxattr(Path(name), "user.k", BlobOf("v"), 0), IsOk());
  }
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("user"), 0644, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("stale"), 0664, 0), IsOk());
  // Everybody may read, the owner write: as 0644 says, and 0444 of a directory.
  FakeNfs4Acl() = Nfs4AclRefusing({});
  Start();
  ctx_.filesystem.nfs4_acls = true;
  ctx_.filesystem.checks_the_requester = true;
  ASSERT_OK_AND_ASSIGN(InodeId open, Id("open"));
  ASSERT_OK_AND_ASSIGN(InodeId group, Id("group"));
  ASSERT_OK_AND_ASSIGN(InodeId plain, Id("plain"));
  ASSERT_OK_AND_ASSIGN(InodeId user, Id("user"));
  ASSERT_OK_AND_ASSIGN(InodeId stale, Id("stale"));
  for (InodeId id : {plain, user, stale}) EXPECT_EQ(ListxattrAs(0, id), 0);
  // A server that refuses everybody: whoever is refused was asked about.
  for (std::string_view name : {"open", "group", "plain", "user", "stale"}) {
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path(name), 0, 0), IsOk());
  }
  EXPECT_EQ(As(kStranger, FUSE_OPENDIR, open, fuse_open_in{}), 0);
  EXPECT_EQ(As(kStranger, FUSE_OPENDIR, group, fuse_open_in{}), -EACCES);
  // Not for the ACL either, which was read with the xattrs.
  Calls().getxattr.clear();
  EXPECT_EQ(GetxattrAs(kStranger, user, "user.k"), 0);
  EXPECT_THAT(Calls().getxattr, IsEmpty());
  EXPECT_EQ(ListxattrAs(kStranger, user), 0);
  EXPECT_EQ(ListxattrAs(kStranger, plain), 0) << "it has no user.* names";
  EXPECT_EQ(GetxattrAs(kStranger, stale, "user.k"), -EACCES);
  EXPECT_EQ(ListxattrAs(kStranger, stale), -EACCES);
  EXPECT_EQ(OpenAs(kStranger, plain, O_RDONLY), -EACCES) << "asked always";
  // One that cannot be read settles nothing.
  ASSERT_THAT(ctx_.db.Exec("DELETE FROM xattrs WHERE name = "
                           "CAST('system.posix_acl_access' AS BLOB)"),
              IsOk());
  // Root's yes is sure without it.
  Calls().getxattr.clear();
  EXPECT_EQ(GetxattrAs(0, user, "user.k"), 0);
  EXPECT_THAT(Calls().getxattr, IsEmpty());
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(GetxattrAs(kStranger, user, "user.k"), -EACCES);
}

// Attributes that are marked unknown, as after a chown whose outcome could not
// be read, settle nothing: the owner may be another.
TEST_F(AskedAsTheCallerTest, UnknownAttributesSettleNothing) {
  constexpr uid_t kOldOwner = 1000;
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", BlobOf("v"), 0), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("f"), kOldOwner, 0, 0),
              IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 0600, 0), IsOk());
  Start();
  ctx_.filesystem.checks_the_requester = true;
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(GetxattrAs(kOldOwner, f, "user.k"), 0);
  // While a change is on its way nothing that is read is recorded, so the row
  // keeps the old owner.
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, f, {}));
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("f"), 0, 0, 0), IsOk());
  EXPECT_EQ(GetxattrAs(kOldOwner, f, "user.k"), -EACCES);
  EXPECT_EQ(ListxattrAs(kOldOwner, f), -EACCES);
  mutation.End();
}

// The kernel may hold the owner and group from before a chown (docs/design.md,
// "Caller credentials"), and asks nothing before it checks a chmod by them. The
// row is as old here: the chown's record fails.
class ChmodAfterAnUnrecordedChownTest : public DirCacheFSTest {
 protected:
  static constexpr mode_t kBefore = 0644;

  // f, of kThreadFsuid's user and group, given to `uid`:`gid` by root.
  void GiveAway(uid_t uid, gid_t gid) {
    WriteFile(Path("f"));
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), kBefore, 0), IsOk());
    ASSERT_THAT(
        BackingFchownat(DirFd::Cwd(), Path("f"), kThreadFsuid, kThreadFsuid, 0),
        IsOk());
    Start();
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    struct fuse_setattr_in in = {};
    in.valid = FATTR_UID | FATTR_GID;
    in.uid = uid;
    in.gid = gid;
    std::string body;
    AppendBytes(body, in);
    FailCommitsFromTheNextStatx();
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f_), body);
    sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
    ASSERT_EQ(reply.error, 0);
  }

  // A chmod by a thread of `uid`, and the mode the backing has after it.
  std::pair<int, mode_t> ChmodBy(uid_t uid, mode_t mode,
                                 CapFsetid cap_fsetid = CapFsetid::kDropped) {
    ThreadAtFsuid thread(uid, cap_fsetid);
    request_pid_ = thread.tid();
    Reply reply = Chmod(f_, mode, uid);
    request_pid_.reset();
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path("f"));
    EXPECT_THAT(st, IsOk());
    return {reply.error, st.ok() ? st->st_mode & ALLPERMS : 0};
  }

  InodeId f_ = 0;
};

TEST_F(ChmodAfterAnUnrecordedChownTest, TheOldOwnersIsRefused) {
  // chosen: a uid other than the caller's.
  constexpr uid_t kNewOwner = kThreadFsuid + 1;
  constexpr mode_t kAfter = 0600;
  ASSERT_NO_FATAL_FAILURE(GiveAway(kNewOwner, kThreadFsuid));
  EXPECT_THAT(ChmodBy(kThreadFsuid, kAfter), testing::Pair(-EPERM, kBefore));
  EXPECT_THAT(ChmodBy(kNewOwner, kAfter), testing::Pair(0, kAfter));
}

// setgid stays for a member of the file's group, or a holder of CAP_FSETID.
TEST_F(ChmodAfterAnUnrecordedChownTest,
       SetgidOfTheNewGroupIsNotTheOwnersToSet) {
  constexpr gid_t kNewGroup = kThreadFsuid + 1;
  constexpr mode_t kSetgid = 02755;
  constexpr mode_t kWithout = 0755;
  ASSERT_NO_FATAL_FAILURE(GiveAway(kThreadFsuid, kNewGroup));
  EXPECT_THAT(ChmodBy(kThreadFsuid, kSetgid), testing::Pair(0, kWithout));
  EXPECT_THAT(ChmodBy(kThreadFsuid, kSetgid, CapFsetid::kRaised),
              testing::Pair(0, kSetgid));
  EXPECT_THAT(ChmodBy(0, kSetgid), testing::Pair(0, kSetgid));
}

// The owner's group of the file may be a supplementary one that dcfs cannot
// know: the kernel has judged by it, so setgid stays. nfsd's thread shows its
// own credentials in /proc, not its client's.
TEST_F(DirCacheFSTest, ACallerOfUnknownGroupsSetsSetgid) {
  constexpr mode_t kSetgid = 02775;
  constexpr gid_t kSupplementary = kThreadFsuid + 1;
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingFchownat(DirFd::Cwd(), Path("f"), kThreadFsuid, kSupplementary, 0),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // This process's thread, at fsuid 0; a caller of another pid namespace.
  for (pid_t pid : {syscalls::getpid(), pid_t{0}}) {
    SCOPED_TRACE(pid);
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 0644, 0), IsOk());
    request_pid_ = pid;
    EXPECT_EQ(Chmod(f, kSetgid, kThreadFsuid).error, 0);
    // The backing still judges by the owner.
    EXPECT_EQ(Chmod(f, kSetgid, kThreadFsuid + 1).error, -EPERM);
    request_pid_.reset();
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f")));
    EXPECT_EQ(st.st_mode & ALLPERMS, kSetgid);
  }
}

// The kernel has let the caller change the directory, by a group that dcfs
// does not know it to be in.
TEST_F(DirCacheFSTest, ACallerOfUnknownGroupsLinksByTheRightOfAGroup) {
  constexpr mode_t kGroupWrites = 0770;
  constexpr gid_t kSupplementary = kThreadFsuid + 1;
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingFchownat(DirFd::kCwd, Path("f"), kThreadFsuid, kThreadFsuid, 0),
      IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("d"), kGroupWrites), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, Path("d"), 0, kSupplementary, 0),
              IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Path("d"), kGroupWrites, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  struct fuse_link_in in = {};
  in.oldnodeid = static_cast<uint64_t>(f);
  std::string body;
  AppendBytes(body, in);
  request_pid_ = 0;  // a caller of another pid namespace
  EXPECT_EQ(Send(FUSE_LINK, static_cast<uint64_t>(d), body + NameBody("l"),
                 kThreadFsuid, kThreadFsuid)
                .error,
            0);
  request_pid_.reset();
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, Path("d/l")), IsOk());
}

// The same of the calls that an NFS client of dcfs cannot make (nfs_test's
// AMemberOfADirectorysGroupChangesItAsNatively has the others): an O_TMPFILE,
// which keeps setgid, as the kernel has judged that too, and user.* xattrs; and
// both times set to now; and a chgrp of a file of its own to such a group. A
// filesystem that judges the caller itself is asked as the caller alone.
// No proof: tried tools/parser_proof/proof_only/harness_remove_child.cc, which
// proves whom an unlink is made as, and harness_name_call.cc, what TmpfileAt
// adds to that. That the backing filesystem lets such a caller by is its own
// code, which no proof runs.
TEST_F(DirCacheFSTest, ACallerOfUnknownGroupsIsLetByUnlessAServerJudges) {
  constexpr mode_t kGroupWrites = 0770;
  constexpr mode_t kSetgid = S_ISGID | S_IRWXG;
  constexpr gid_t kSupplementary = kThreadFsuid + 1;
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("d"), kGroupWrites), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, Path("d"), 0, kSupplementary, 0),
              IsOk());
  ASSERT_THAT(
      BackingFchmodat(DirFd::kCwd, Path("d"), S_ISGID | kGroupWrites, 0),
      IsOk());
  WriteFile(Path("f"));
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, Path("f"), 0, kSupplementary, 0),
              IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Path("f"), kGroupWrites, 0), IsOk());
  WriteFile(Path("own"));
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, Path("own"), kThreadFsuid, 0, 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId own, Id("own"));
  auto change = [&](InodeId id, const struct fuse_setattr_in &in,
                    uid_t by = kThreadFsuid) {
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body, by, by).error;
  };
  auto give = [&](InodeId id, gid_t group, uid_t by = kThreadFsuid) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_GID;
    in.gid = group;
    return change(id, in, by);
  };
  auto set = [&] { return Setxattr(f, "user.k", "v", kThreadFsuid).error; };
  auto remove = [&] {
    return Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(f), NameBody("user.k"),
                kThreadFsuid, kThreadFsuid)
        .error;
  };
  auto touch = [&] {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_ATIME | FATTR_ATIME_NOW | FATTR_MTIME | FATTR_MTIME_NOW;
    return change(f, in);
  };
  request_pid_ = 0;  // a caller of another pid namespace
  EXPECT_EQ(touch(), 0);
  EXPECT_EQ(set(), 0);
  EXPECT_EQ(remove(), 0);
  Created made = Tmpfile(d, O_RDWR, kSetgid, 0, kThreadFsuid);
  EXPECT_EQ(made.reply.error, 0);
  EXPECT_EQ(Getattr(made.id).second.mode & ALLPERMS, kSetgid);
  EXPECT_EQ(give(own, kSupplementary), 0);
  EXPECT_EQ(Getattr(own).second.gid, kSupplementary);
  EXPECT_EQ(give(f, 0), -EPERM);  // not its own
  EXPECT_EQ(give(own, 0, /*by=*/0), 0);
  EXPECT_EQ(Getattr(own).second.gid, 0u);
  ctx_.filesystem.checks_the_requester = true;
  EXPECT_EQ(give(own, kSupplementary + 1), -EPERM);
  EXPECT_EQ(Tmpfile(d, O_RDWR, kSetgid, 0, kThreadFsuid).reply.error, -EACCES);
  EXPECT_EQ(set(), -EACCES);
  request_pid_.reset();
}

// A SETATTR is of the object that its request names by nodeid, whatever becomes
// of the object's name once dcfs has opened it.
// Pinned: BackingCallsFactsTest.AnEmptyPathIsTheObjectWhateverItsNamesAre
TEST_F(DirCacheFSTest, ASetattrIsOfTheObjectWhateverItsNameIsByThen) {
  constexpr mode_t kBefore = 0644;
  constexpr mode_t kAfter = 0600;
  constexpr int64_t kLongAgo = 1000;
  struct fuse_setattr_in in = {};
  in.valid = FATTR_MODE | FATTR_MTIME;
  in.mode = kAfter;
  in.mtime = kLongAgo;
  std::string body;
  AppendBytes(body, in);
  struct Case {
    std::string_view name;
    bool second_name;
    bool replaced;
  };
  constexpr Case kCases[] = {
      {.name = "replaced", .second_name = false, .replaced = true},
      {.name = "one_of_two", .second_name = true, .replaced = true},
      {.name = "nameless", .second_name = false, .replaced = false},
  };
  for (const Case &c : kCases) {
    WriteFile(Path(c.name));
    WriteFile(Path(absl::StrCat("other_", c.name)));
    if (c.second_name) {
      ASSERT_THAT(BackingLinkat(DirFd::Cwd(), Path(c.name), DirFd::Cwd(),
                                Path(absl::StrCat("second_", c.name)), 0),
                  IsOk());
    }
  }
  Start();
  for (const Case &c : kCases) {
    SCOPED_TRACE(c.name);
    std::string other = Path(absl::StrCat("other_", c.name));
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), other, kBefore, 0), IsOk());
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(c.name));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor object,
        BackingOpenat(DirFd::Cwd(), Path(c.name), O_PATH | O_CLOEXEC));
    // The first statx of a SETATTR is of the descriptor that it changes.
    StatxHook() = [&] {
      EXPECT_THAT(c.replaced ? BackingRenameat2(DirFd::Cwd(), other,
                                                DirFd::Cwd(), Path(c.name), 0)
                             : BackingUnlinkat(DirFd::Cwd(), Path(c.name), 0),
                  IsOk());
    };
    EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(id), body).error, 0);
    EXPECT_FALSE(StatxHook()) << "it did not run";
    ASSERT_OK_AND_ASSIGN(struct stat changed, BackingFstat(object));
    EXPECT_EQ(changed.st_mode & ALLPERMS, kAfter);
    EXPECT_EQ(changed.st_mtim.tv_sec, kLongAgo);
    ASSERT_OK_AND_ASSIGN(
        struct stat bystander,
        BackingFstatat(DirFd::Cwd(), c.replaced ? Path(c.name) : other));
    EXPECT_EQ(bystander.st_mode & ALLPERMS, kBefore);
    EXPECT_NE(bystander.st_mtim.tv_sec, kLongAgo);
  }
}

// A fifo is not opened for it, which could wait for a writer.
TEST_F(DirCacheFSTest, AFifosOwnerChangesItsMode) {
  constexpr mode_t kOwnerOnly = 0600;
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path("fifo"), S_IFIFO | 0644, 0),
              IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("fifo"), kThreadFsuid,
                              kThreadFsuid, 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId fifo, Id("fifo"));
  EXPECT_EQ(Chmod(fifo, kOwnerOnly, kThreadFsuid + 1).error, -EPERM);
  EXPECT_EQ(Chmod(fifo, kOwnerOnly, kThreadFsuid).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("fifo")));
  EXPECT_EQ(st.st_mode & ALLPERMS, kOwnerOnly);
}

// A caller other than root, and a group outside the files' (root's, 0): the
// gid most requests carry for their caller, and the supplementary group of the
// test's thread (WithThreadGroups below), which each ThreadAtFsuid started from
// it inherits. chosen: kThreadFsuid's id.
constexpr uid_t kUser = kThreadFsuid;
constexpr gid_t kGroup = kThreadFsuid;

// The thread's supplementary groups.
std::vector<gid_t> ThreadGroups() {
  // chosen: more than a test's thread has; getgroups(2) fails if not.
  constexpr size_t kRoomyGroups = 64;
  std::vector<gid_t> groups(kRoomyGroups);
  absl::StatusOr<int> n =
      syscalls::getgroups(static_cast<int>(groups.size()), groups.data());
  CHECK_OK(n);
  groups.resize(static_cast<size_t>(*n));
  return groups;
}

// Makes `groups` the supplementary groups of this thread, which
// FuseRequest::Caller reads for every forged request (they carry the
// harness's own pid), until the returned cleanup runs. With {kGroup}, a
// caller forged as kUser:kGroup is outside group 0, the test files' group.
[[nodiscard]] auto WithThreadGroups(const std::vector<gid_t> &groups) {
  std::vector<gid_t> saved = ThreadGroups();
  CHECK_OK(syscalls::setgroups(groups));
  return absl::Cleanup([restored = std::move(saved)] {
    EXPECT_THAT(syscalls::setgroups(restored), IsOk());
  });
}

// The fallocate itself removes no privileges, from root, a group member or a
// caller outside the file's group alike: it runs
// with CAP_FSETID. A caller without CAP_FSETID has the kernel send the
// SETATTR that sets nothing first (file_modified, fs/fuse/file.c:2881
// (Linux v7.3-rc7)), which removes them
// (EmptySetattrOfAFileOpenForWritingDropsSetuidAndSetgidAsAWrite); with no
// SETATTR before it, as here, the caller holds CAP_FSETID or the file
// carries nothing to remove.
TEST_F(DirCacheFSTest, FallocateRemovesNoPrivilegesItself) {
  auto restore_groups = WithThreadGroups({kGroup});

  WriteFile(Path("f_root"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_root"), 02666, 0), IsOk());
  WriteFile(Path("f_grp"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_grp"), 02666, 0), IsOk());
  WriteFile(Path("f_out"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_out"), 02666, 0), IsOk());

  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f_root, Id("f_root"));
  ASSERT_OK_AND_ASSIGN(InodeId f_grp, Id("f_grp"));
  ASSERT_OK_AND_ASSIGN(InodeId f_out, Id("f_out"));

  // Root control: root keeps CAP_FSETID, so setgid is kept.
  {
    auto [open, fh] = Open(f_root, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fallocate(f_root, fh, 0, 0, 4096, /*uid=*/0, /*gid=*/0).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_root")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_root);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_root, fh).error, 0);
  }

  // Group-member control: caller is in the file's group (gid 0), so setgid is
  // kept.
  {
    auto [open, fh] = Open(f_grp, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fallocate(f_grp, fh, 0, 0, 4096, kUser, /*gid=*/0).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_grp")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_grp);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_grp, fh).error, 0);
  }

  // Outside the group: kept too.
  {
    auto [open, fh] = Open(f_out, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fallocate(f_out, fh, 0, 0, 4096, kUser, kGroup).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_out")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_out);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_out, fh).error, 0);
  }
}

// As FallocateRemovesNoPrivilegesItself, for the destination of a
// copy_file_range (file_modified, fs/fuse/file.c:2975 (Linux v7.3-rc7)).
TEST_F(DirCacheFSTest, CopyFileRangeRemovesNoPrivilegesItself) {
  auto restore_groups = WithThreadGroups({kGroup});

  WriteFile(Path("src"), "source data");
  WriteFile(Path("dst_root"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_root"), 02666, 0),
              IsOk());
  WriteFile(Path("dst_grp"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_grp"), 02666, 0), IsOk());
  WriteFile(Path("dst_out"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_out"), 02666, 0), IsOk());

  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_root, Id("dst_root"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_grp, Id("dst_grp"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_out, Id("dst_out"));

  auto [in_open, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in_open.error, 0);

  // Root control: root keeps CAP_FSETID, so setgid is kept.
  {
    auto [out_open, out_fh] = Open(dst_root, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(
        CopyFileRange(src, in_fh, dst_root, out_fh, 1, /*uid=*/0, /*gid=*/0),
        0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_root")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_root);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_root, out_fh).error, 0);
  }

  // Group-member control: caller is in the file's group (gid 0), so setgid is
  // kept.
  {
    auto [out_open, out_fh] = Open(dst_grp, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(CopyFileRange(src, in_fh, dst_grp, out_fh, 1, kUser, /*gid=*/0),
              0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_grp")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_grp);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_grp, out_fh).error, 0);
  }

  // Outside the group: kept too.
  {
    auto [out_open, out_fh] = Open(dst_out, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(CopyFileRange(src, in_fh, dst_out, out_fh, 1, kUser, kGroup), 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_out")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_out);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_out, out_fh).error, 0);
  }

  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// A SETATTR that sets nothing on a file open for writing is a write's removal
// of setuid and setgid, applied by the rule of a writer without CAP_FSETID,
// from a non-owner and from uid 0 too; after a REMOVEXATTR of
// security.capability ("capability" cases) the bits stay where /proc vouches
// for CAP_FSETID (docs/design.md, "Caller credentials", "Setuid and setgid on
// writes").
TEST_F(DirCacheFSTest,
       EmptySetattrOfAFileOpenForWritingDropsSetuidAndSetgidAsAWrite) {
  struct Case {
    std::string name;
    mode_t mode;
    uid_t uid;
    gid_t gid;
    std::vector<gid_t> groups;
    mode_t want;
    // The request comes from a thread without CAP_FSETID, at fsuid `uid`, so
    // that /proc vouches for its absence.
    bool without_cap_fsetid = false;
    // The file carries security.capability, which a REMOVEXATTR from the
    // same caller takes away first.
    bool capability = false;
  };
  Case cases[] = {
      {.name = "outside",
       .mode = S_ISGID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw},
      {.name = "member",
       .mode = S_ISGID | kRw,
       .uid = kUser,
       .gid = 0,
       .groups = {kGroup},
       .want = S_ISGID | kRw},
      {.name = "supplementary",
       .mode = S_ISGID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup, 0},
       .want = S_ISGID | kRw},
      {.name = "root",
       .mode = S_ISGID | kRw,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw},
      {.name = "root_gx",
       .mode = S_ISGID | kRw | S_IXGRP,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw | S_IXGRP},
      {.name = "member_gx",
       .mode = S_ISGID | kRw | S_IXGRP,
       .uid = kUser,
       .gid = 0,
       .groups = {kGroup},
       .want = kRw | S_IXGRP},
      {.name = "outside_suid",
       .mode = S_ISUID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw},
      {.name = "member_suid",
       .mode = S_ISUID | kRw,
       .uid = kUser,
       .gid = 0,
       .groups = {kGroup},
       .want = kRw},
      {.name = "root_suid",
       .mode = S_ISUID | kRw,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw},
      {.name = "outside_suid_sgid",
       .mode = S_ISUID | S_ISGID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw},
      {.name = "member_suid_sgid",
       .mode = S_ISUID | S_ISGID | kRw,
       .uid = kUser,
       .gid = 0,
       .groups = {kGroup},
       .want = S_ISGID | kRw},
      {.name = "member_suid_sgid_gx",
       .mode = S_ISUID | S_ISGID | kRw | S_IXGRP,
       .uid = kUser,
       .gid = 0,
       .groups = {kGroup},
       .want = kRw | S_IXGRP},
      {.name = "root_suid_sgid_gx",
       .mode = S_ISUID | S_ISGID | kRw | S_IXGRP,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw | S_IXGRP},
      {.name = "root_without_cap_fsetid",
       .mode = S_ISUID | S_ISGID | kRw,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw,
       .without_cap_fsetid = true},
      {.name = "root_capability",
       .mode = S_ISGID | kRw,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = S_ISGID | kRw,
       .capability = true},
      {.name = "root_suid_capability",
       .mode = S_ISUID | kRw,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = S_ISUID | kRw,
       .capability = true},
      {.name = "root_suid_sgid_gx_capability",
       .mode = S_ISUID | S_ISGID | kRw | S_IXGRP,
       .uid = 0,
       .gid = kGroup,
       .groups = {kGroup},
       .want = S_ISUID | S_ISGID | kRw | S_IXGRP,
       .capability = true},
      {.name = "outside_suid_capability",
       .mode = S_ISUID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw,
       .capability = true},
      {.name = "without_cap_fsetid_capability",
       .mode = S_ISUID | kRw,
       .uid = kUser,
       .gid = kGroup,
       .groups = {kGroup},
       .want = kRw,
       .without_cap_fsetid = true,
       .capability = true},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
    if (c.capability) {
      CHECK_OK(BackingSetxattr(Path(c.name), "security.capability",
                               kFileCapability, 0));
    }
  }
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [open, fh] = Open(f, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    {
      auto restore_groups = WithThreadGroups(c.groups);
      // Started here, the thread has this thread's groups.
      std::optional<ThreadAtFsuid> thread;
      request_pid_ = c.without_cap_fsetid
                         ? thread.emplace(c.uid, CapFsetid::kDropped).tid()
                         : syscalls::getpid();
      if (c.capability) {
        EXPECT_EQ(Removexattr(f, "security.capability", c.uid, c.gid).error, 0);
      }
      EXPECT_EQ(SetNothing(f, c.uid, c.gid).error, 0);
      request_pid_.reset();
    }
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
    EXPECT_EQ(Release(f, fh).error, 0);
  }
}

// With no writable open the same SETATTR is the caller's
// chown(path, -1, -1), which the backing filesystem refuses a non-owner
// outside a setgid file's group (it would clear the bit, a mode change only
// the owner may make; a read-only open changes nothing) and lets the owner
// make, clearing the bit.
TEST_F(DirCacheFSTest, EmptySetattrOfAFileNotOpenForWritingIsTheCallersChown) {
  auto restore_groups = WithThreadGroups({kGroup});
  WriteFile(Path("others"), "data");
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("others"), 02666, 0));
  WriteFile(Path("own"), "data");
  CHECK_OK(BackingFchownat(DirFd::Cwd(), Path("own"), kUser, 0, 0));
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("own"), 02666, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId others, Id("others"));
  ASSERT_OK_AND_ASSIGN(InodeId own, Id("own"));

  auto [open, fh] = Open(others, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(SetNothing(others, kUser, kGroup).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("others")));
  EXPECT_EQ(st.st_mode & 07777, 02666u);
  auto [ga, attr] = Getattr(others);
  ASSERT_EQ(ga.error, 0);
  EXPECT_EQ(attr.mode & 07777, 02666u);
  EXPECT_EQ(Release(others, fh).error, 0);

  EXPECT_EQ(SetNothing(own, kUser, kGroup).error, 0);
  ASSERT_OK_AND_ASSIGN(st, BackingFstatat(DirFd::Cwd(), Path("own")));
  EXPECT_EQ(st.st_mode & 07777, 0666u);
}

// A chown, of the owner or group or of neither (chown(path, -1, -1)), keeps
// setgid on a file without group execute whose group its caller is outside
// exactly where the caller holds CAP_FSETID, whatever its uid, as natively
// (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)): root without
// it loses the bit (F1047), and a non-root holder's chown(path, -1, -1) of
// root's file succeeds and keeps it (F1048), where the backing filesystem,
// deciding by the capabilities of the fsuid, would keep it for root and
// refuse the non-root holder with EPERM. A holder still may not clear setuid
// from another's file (that needs CAP_FOWNER).
TEST_F(DirCacheFSTest, AChownKeepsSetgidExactlyWhereTheCallerHoldsCapFsetid) {
  enum class Thread { kThisProcess, kWithoutCapFsetid, kWithCapFsetid };
  struct Case {
    std::string name;
    mode_t mode;
    // The ids the request carries for its caller.
    uid_t caller_uid;
    gid_t caller_gid;
    // FATTR_GID to chown the file to its own group, 0 for chown(path, -1,
    // -1).
    uint32_t valid;
    // Where the request comes from: this process (root, every capability), or
    // a thread at fsuid `caller_uid`, so that /proc vouches for it, that lacks
    // or holds CAP_FSETID.
    Thread thread;
    int error;
    mode_t want;
  };
  Case cases[] = {
      {.name = "root",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_gid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = FATTR_GID,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_without_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = kRw},
      {.name = "root_without_cap_fsetid_gid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = FATTR_GID,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = kRw},
      {.name = "root_without_cap_fsetid_member",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = 0,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_gx",
       .mode = S_ISGID | kRw | S_IXGRP,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = kRw | S_IXGRP},
      {.name = "outside_with_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithCapFsetid,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "outside_without_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = -EPERM,
       .want = S_ISGID | kRw},
      {.name = "outside_with_cap_fsetid_suid",
       .mode = S_ISUID | S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithCapFsetid,
       .error = -EPERM,
       .want = S_ISUID | S_ISGID | kRw},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    // Started here, a thread has this thread's groups.
    std::optional<ThreadAtFsuid> thread;
    if (c.thread == Thread::kWithoutCapFsetid) {
      request_pid_ = thread.emplace(c.caller_uid, CapFsetid::kDropped).tid();
    } else if (c.thread == Thread::kWithCapFsetid) {
      request_pid_ = thread.emplace(c.caller_uid, CapFsetid::kRaised).tid();
    }
    struct fuse_setattr_in in = {};
    // The kernel sends a chown of the owner or group with FATTR_KILL_SUIDGID
    // (fs/fuse/dir.c:fuse_do_setattr (Linux v7.3-rc7)).
    in.valid = c.valid == 0 ? 0 : c.valid | FATTR_KILL_SUIDGID;
    in.gid = 0;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, c.caller_uid,
                   c.caller_gid)
                  .error,
              c.error);
    request_pid_.reset();
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & ALLPERMS, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & ALLPERMS, c.want);
  }
}

// What a SETATTR's valid word makes a chown(path, -1, -1) of: FATTR_CTIME
// alone, which cannot be set (an empty word is the case
// "root_without_cap_fsetid" of the test above, so not repeated here). A valid
// bit libfuse
// passes on that names no change dcfs makes (libfuse 3.18.2's
// lib/fuse_lowlevel.c:_do_setattr lets bit 12, FUSE_SET_ATTR_KILL_SGID,
// through into to_set) still makes the request one that sets something, so
// no chown runs: root without CAP_FSETID keeps setgid, which the chown
// would clear (the case "root_without_cap_fsetid" above).
TEST_F(DirCacheFSTest, OnlyANoChangeSetattrRunsTheChown) {
  constexpr int kKillSgidBitNumber = 12;
  constexpr uint32_t kKillSgidBit = uint32_t{1} << kKillSgidBitNumber;
  struct Case {
    std::string name;
    uint32_t valid;
    mode_t want;
  };
  Case cases[] = {
      {.name = "ctime_alone", .valid = FATTR_CTIME, .want = kRw},
      {.name = "unnamed_bit", .valid = kKillSgidBit, .want = S_ISGID | kRw},
      {.name = "unnamed_bit_and_ctime",
       .valid = kKillSgidBit | FATTR_CTIME,
       .want = S_ISGID | kRw},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), S_ISGID | kRw, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    ThreadAtFsuid thread(0, CapFsetid::kDropped);
    request_pid_ = thread.tid();
    struct fuse_setattr_in in = {};
    in.valid = c.valid;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, 0, kGroup).error, 0);
    request_pid_.reset();
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & ALLPERMS, c.want);
  }
}

// The times and the handle of a SETATTR reach the backing as the request
// carries them: "now" for ATIME_NOW and MTIME_NOW, and over an explicit time
// sent with it; an explicit time with its nanoseconds; and a FATTR_FH handle
// that names nothing, which a SETATTR does not consult.
TEST_F(DirCacheFSTest, ASetattrsTimesAndHandleReachTheBackingAsSent) {
  constexpr uint64_t kLongAgo = 100000;
  constexpr uint32_t kNanoseconds = 123456789;
  constexpr uint64_t kExplicitAtime = 200000;
  constexpr uint64_t kExplicitMtime = 300000;
  // A time sent with a *_NOW bit, which wins.
  constexpr uint64_t kOverriddenTime = 12345;
  constexpr uint32_t kOverriddenNanoseconds = 5;
  constexpr uint64_t kUnknownHandle = 999;
  for (std::string_view name : {"atime_now", "mtime_now", "atime_now_wins",
                                "mtime_now_wins", "nanoseconds", "handle"}) {
    WriteFile(Path(name), "data");
    struct timespec long_ago[2] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                                   {.tv_sec = kLongAgo, .tv_nsec = 0}};
    CHECK_OK(BackingUtimensat(DirFd::Cwd(), Path(name), long_ago, 0));
  }
  Start();
  // The fields of a fuse_setattr_in these requests set.
  struct Sent {
    uint32_t valid = 0;
    uint64_t fh = 0;
    uint64_t size = 0;
    uint64_t atime = 0;
    uint64_t mtime = 0;
    uint32_t atimensec = 0;
    uint32_t mtimensec = 0;
  };
  auto set = [&](std::string_view name, const Sent &sent) {
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(name));
    struct fuse_setattr_in in = {};
    in.valid = sent.valid;
    in.fh = sent.fh;
    in.size = sent.size;
    in.atime = sent.atime;
    in.mtime = sent.mtime;
    in.atimensec = sent.atimensec;
    in.mtimensec = sent.mtimensec;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, 0);
  };
  auto stat_of = [&](std::string_view name) {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(name));
    CHECK_OK(st.status());
    return *st;
  };
  set("atime_now", {.valid = FATTR_ATIME_NOW});
  EXPECT_GT(stat_of("atime_now").st_atim.tv_sec, int64_t{kLongAgo});
  EXPECT_EQ(stat_of("atime_now").st_mtim.tv_sec, int64_t{kLongAgo});
  set("mtime_now", {.valid = FATTR_MTIME_NOW});
  EXPECT_GT(stat_of("mtime_now").st_mtim.tv_sec, int64_t{kLongAgo});
  EXPECT_EQ(stat_of("mtime_now").st_atim.tv_sec, int64_t{kLongAgo});
  set("atime_now_wins", {.valid = FATTR_ATIME | FATTR_ATIME_NOW,
                         .atime = kOverriddenTime,
                         .atimensec = kOverriddenNanoseconds});
  EXPECT_GT(stat_of("atime_now_wins").st_atim.tv_sec, int64_t{kLongAgo});
  set("mtime_now_wins", {.valid = FATTR_MTIME | FATTR_MTIME_NOW,
                         .mtime = kOverriddenTime,
                         .mtimensec = kOverriddenNanoseconds});
  EXPECT_GT(stat_of("mtime_now_wins").st_mtim.tv_sec, int64_t{kLongAgo});
  set("nanoseconds", {.valid = FATTR_ATIME | FATTR_MTIME,
                      .atime = kExplicitAtime,
                      .mtime = kExplicitMtime,
                      .atimensec = kNanoseconds - 1,
                      .mtimensec = kNanoseconds});
  struct stat timed = stat_of("nanoseconds");
  EXPECT_EQ(timed.st_atim.tv_sec, int64_t{kExplicitAtime});
  EXPECT_EQ(timed.st_atim.tv_nsec, int64_t{kNanoseconds - 1});
  EXPECT_EQ(timed.st_mtim.tv_sec, int64_t{kExplicitMtime});
  EXPECT_EQ(timed.st_mtim.tv_nsec, int64_t{kNanoseconds});
  set("handle",
      {.valid = FATTR_SIZE | FATTR_FH, .fh = kUnknownHandle, .size = 1});
  EXPECT_EQ(stat_of("handle").st_size, 1);
}

// Only a REMOVEXATTR of security.capability right before it, while the file
// is open for writing, makes a SETATTR that sets nothing the
// write's removal of a writer that may hold CAP_FSETID. After a REMOVEXATTR
// of another name, or one that failed, or one made before the file was
// open for writing (with no open, or a read-only one), or one another
// SETATTR came after, or one made by an earlier writable open, root's
// SETATTR clears setuid as any writer's without CAP_FSETID does.
TEST_F(DirCacheFSTest, OnlyTheCapabilityRemovalRightBeforeTheSetattrCounts) {
  const std::string_view names[] = {"another_name", "failed",
                                    "before_open",  "read_only_open",
                                    "consumed",     "earlier_open"};
  for (std::string_view name : names) {
    WriteFile(Path(name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(name), 04666, 0));
    if (name == "failed") continue;
    CHECK_OK(
        BackingSetxattr(Path(name), "security.capability", kFileCapability, 0));
  }
  const uint8_t v[] = {'v'};
  CHECK_OK(BackingSetxattr(Path("another_name"), "user.x", v, 0));
  Start();
  auto id_of = [&](std::string_view name) {
    absl::StatusOr<InodeId> id = Id(name);
    CHECK_OK(id.status());
    return *id;
  };
  // Root's SETATTR that sets nothing on `name`, open for writing: setuid
  // goes.
  auto expect_cleared = [&](std::string_view name) {
    SCOPED_TRACE(name);
    EXPECT_EQ(SetNothing(id_of(name), 0, 0).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(name)));
    EXPECT_EQ(st.st_mode & 07777, 0666u);
  };

  const InodeId another_name = id_of("another_name");
  auto [another_open, another_fh] = Open(another_name, O_WRONLY);
  ASSERT_EQ(another_open.error, 0);
  EXPECT_EQ(Removexattr(another_name, "user.x").error, 0);
  expect_cleared("another_name");

  const InodeId failed = id_of("failed");
  auto [failed_open, failed_fh] = Open(failed, O_WRONLY);
  ASSERT_EQ(failed_open.error, 0);
  EXPECT_EQ(Removexattr(failed, "security.capability").error, -ENODATA);
  expect_cleared("failed");

  const InodeId before_open = id_of("before_open");
  EXPECT_EQ(Removexattr(before_open, "security.capability").error, 0);
  auto [before_open_open, before_open_fh] = Open(before_open, O_WRONLY);
  ASSERT_EQ(before_open_open.error, 0);
  expect_cleared("before_open");

  const InodeId read_only = id_of("read_only_open");
  auto [read_only_open, read_only_fh] = Open(read_only, O_RDONLY);
  ASSERT_EQ(read_only_open.error, 0);
  EXPECT_EQ(Removexattr(read_only, "security.capability").error, 0);
  auto [read_only_w, read_only_w_fh] = Open(read_only, O_WRONLY);
  ASSERT_EQ(read_only_w.error, 0);
  expect_cleared("read_only_open");

  const InodeId consumed = id_of("consumed");
  auto [consumed_open, consumed_fh] = Open(consumed, O_WRONLY);
  ASSERT_EQ(consumed_open.error, 0);
  EXPECT_EQ(Removexattr(consumed, "security.capability").error, 0);
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 2;
  std::string body;
  AppendBytes(body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(consumed), body).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat truncated,
                       BackingFstatat(DirFd::Cwd(), Path("consumed")));
  EXPECT_EQ(truncated.st_size, 2);
  EXPECT_EQ(truncated.st_mode & 07777, 04666u);
  expect_cleared("consumed");

  // A read-only open keeps the inode's shared descriptor (and its
  // BackingFile) from the first writable open to the second.
  const InodeId earlier = id_of("earlier_open");
  auto [earlier_ro, earlier_ro_fh] = Open(earlier, O_RDONLY);
  ASSERT_EQ(earlier_ro.error, 0);
  auto [earlier_w, earlier_w_fh] = Open(earlier, O_WRONLY);
  ASSERT_EQ(earlier_w.error, 0);
  EXPECT_EQ(Removexattr(earlier, "security.capability").error, 0);
  EXPECT_EQ(Release(earlier, earlier_w_fh).error, 0);
  auto [earlier_w2, earlier_w2_fh] = Open(earlier, O_WRONLY);
  ASSERT_EQ(earlier_w2.error, 0);
  expect_cleared("earlier_open");

  for (auto [id, fh] :
       {std::pair{another_name, another_fh}, std::pair{failed, failed_fh},
        std::pair{before_open, before_open_fh},
        std::pair{read_only, read_only_fh},
        std::pair{read_only, read_only_w_fh}, std::pair{consumed, consumed_fh},
        std::pair{earlier, earlier_ro_fh}, std::pair{earlier, earlier_w2_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// The same for a file unlinked while open for writing, which dcfs serves
// through the descriptor its record holds: root's write of it,
// carrying security.capability, keeps setuid; root's next SETATTR that
// sets nothing, with no removal right before it, clears setuid.
TEST_F(DirCacheFSTest,
       AnUnlinkedFileKeepsTheBitsOnlyAfterTheCapabilityRemoval) {
  WriteFile(Path("f"), "data");
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("f"), 04666, 0));
  CHECK_OK(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  EXPECT_EQ(Removexattr(f, "security.capability").error, 0);
  EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
  auto [kept, kept_attr] = Getattr(f);
  ASSERT_EQ(kept.error, 0);
  EXPECT_EQ(kept_attr.mode & 07777, 04666u);

  EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
  auto [cleared, cleared_attr] = Getattr(f);
  ASSERT_EQ(cleared.error, 0);
  EXPECT_EQ(cleared_attr.mode & 07777, 0666u);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Of a caller without CAP_SETFCAP a REMOVEXATTR of security.capability is the
// kernel's own, before a change that may yet be refused: it removes nothing,
// and the kernel, answered EOPNOTSUPP, sends the change. A write's removal then
// takes the capability, and keeps the bits of a writer that has CAP_FSETID.
TEST_F(DirCacheFSTest, TheKernelsRemovalOfTheCapabilityWaitsForItsChange) {
  WriteFile(Path("f"), "data");
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("f"), 04666, 0));
  CHECK_OK(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  std::string capability(std::begin(kFileCapability),
                         std::end(kFileCapability));
  for (bool unlinked : {false, true}) {
    SCOPED_TRACE(unlinked);
    if (unlinked) ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
    EXPECT_EQ(Setxattr(f, "security.capability", capability).error, 0);
    auto remove = [&] { return Removexattr(f, "security.capability"); };
    EXPECT_EQ(AsRootWithout(CAP_SETFCAP, remove).error, -EOPNOTSUPP);
    EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
    auto write = [&] { return SetNothing(f, 0, 0); };
    EXPECT_EQ(AsRootWithout(CAP_SETFCAP, write).error, 0);
    EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
    auto [kept, attr] = Getattr(f);
    ASSERT_EQ(kept.error, 0);
    EXPECT_EQ(attr.mode & 07777, 04666u);
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// An append-only file takes no removexattr, and loses its capability to a write
// by an fallocate (test/qemu/guest/per_open_flags_test.cc has the setuid bit,
// which not every filesystem gives up there).
// No proof: tried harness_attribute_change.cc, which proves what SetAttrFd does
// there, but not that DirCacheFS's removal of a write gets to it.
TEST_F(DirCacheFSTest, AWriteTakesTheCapabilityOfAnAppendOnlyFile) {
  for (std::string_view name : {"empty", "full"}) {
    WriteFile(Path(name), name == "empty" ? "" : "data");
    CHECK_OK(
        BackingSetxattr(Path(name), "security.capability", kFileCapability, 0));
  }
  Start();
  for (std::string_view name : {"empty", "full"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                         BackingOpenat(DirFd::Cwd(), Path(name), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
    absl::Cleanup unflag = [&] {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
    };
    int append_only = flags | FS_APPEND_FL;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(name));
    auto [open, fh] = Open(f, O_WRONLY | O_APPEND);
    ASSERT_EQ(open.error, 0);
    // Of a holder of CAP_SETFCAP it is taken for a removexattr(2).
    EXPECT_EQ(Removexattr(f, "security.capability").error, -EPERM);
    auto write = [&] { return SetNothing(f, 0, 0); };
    EXPECT_EQ(AsRootWithout(CAP_SETFCAP, write).error, 0);
    EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
    EXPECT_EQ(Getattr(f).second.size, name == "empty" ? 0u : 4u);
    EXPECT_EQ(Release(f, fh).error, 0);
  }
}

// A capability that the backing keeps, here of a file made immutable, fails the
// write that has to take it away. An inode that dcfs doesn't know is stale to
// the kernel's removal as to any other.
TEST_F(DirCacheFSTest, AWriteFailsWhereTheCapabilityStays) {
  WriteFile(Path("f"), "data");
  CHECK_OK(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  auto remove_from = [&](InodeId id) {
    return AsRootWithout(
        CAP_SETFCAP, [&] { return Removexattr(id, "security.capability"); });
  };
  EXPECT_EQ(remove_from(f).error, -EOPNOTSUPP);
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
  // An append-only one loses it by another call, which is refused too.
  for (int more : {0, FS_APPEND_FL}) {
    SCOPED_TRACE(more);
    int immutable = flags | FS_IMMUTABLE_FL | more;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &immutable), IsOk());
    Reply write = SetNothing(f, 0, 0);
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
    EXPECT_EQ(write.error, -EPERM);
  }
  EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
  EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  EXPECT_EQ(Release(f, fh).error, 0);

  constexpr InodeId kUnknown{987654};
  EXPECT_EQ(remove_from(kUnknown).error, -ESTALE);
}

// A SETATTR that sets nothing on a file open for writing is a chown of nobody
// new exactly where the caller waits in one: then the backing decides, as for a
// file that isn't open. A caller that isn't shown is taken for a writer, whose
// write is never refused.
TEST_F(DirCacheFSTest, TheCallersSystemCallTellsAChownFromAWrite) {
  constexpr uint64_t kSame = std::numeric_limits<uint32_t>::max();
  constexpr uid_t kStranger = 1000;
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  std::string capability(std::begin(kFileCapability),
                         std::end(kFileCapability));
  auto make_setuid = [&] {
    EXPECT_EQ(Chmod(f, 04666).error, 0);
    EXPECT_EQ(Setxattr(f, "security.capability", capability).error, 0);
  };
  auto mode = [&] { return Getattr(f).second.mode & ALLPERMS; };
  auto capability_error = [&] {
    return Getxattr(f, "security.capability").error;
  };
  {
    ASSERT_OK_AND_ASSIGN(ProcessInCall chown,
                         ProcessInCall::Start({.number = SYS_fchown,
                                               .args = {0, kSame, kSame}}));
    request_pid_ = chown.pid();
    make_setuid();
    // Of root, who could remove it by removexattr(2).
    EXPECT_EQ(Removexattr(f, "security.capability").error, -EOPNOTSUPP);
    EXPECT_EQ(SetNothing(f, kStranger, kStranger).error, -EPERM);
    EXPECT_EQ(mode(), 04666u);
    EXPECT_EQ(capability_error(), 0);
    EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
    EXPECT_EQ(mode(), 0666u);
    EXPECT_EQ(capability_error(), -ENODATA);
  }
  pid_t gone = 0;
  {
    ASSERT_OK_AND_ASSIGN(ProcessInCall write,
                         ProcessInCall::Start({.number = SYS_write}));
    gone = write.pid();
    request_pid_ = gone;
    make_setuid();
    EXPECT_EQ(SetNothing(f, kStranger, kStranger).error, 0);
    EXPECT_EQ(mode(), 0666u);
    EXPECT_EQ(capability_error(), -ENODATA);
  }
  // One that is gone since, and one of another pid namespace.
  for (pid_t hidden : {gone, 0}) {
    request_pid_.reset();
    make_setuid();
    request_pid_ = hidden;
    EXPECT_EQ(SetNothing(f, kStranger, kStranger).error, 0);
    EXPECT_EQ(mode(), 0666u);
  }
  request_pid_.reset();
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A truncate arrives as a SETATTR of the size, never with a mode, and with
// FATTR_KILL_SUIDGID exactly when the caller lacks CAP_FSETID in the init
// user namespace (fuse_do_setattr's !capable(CAP_FSETID),
// fs/fuse/dir.c:2241-2243 (Linux v7.3-rc7)). The flag decides, whatever the
// uid: with it, a caller outside the group loses both bits and a group member
// setuid alone, as root without CAP_FSETID does (though /proc, this process's,
// shows it); without it, root and a non-root caller holding CAP_FSETID keep
// both.
TEST_F(DirCacheFSTest, TruncateRemovesPrivilegesByTheKernelsFlag) {
  constexpr mode_t kBefore = S_ISUID | S_ISGID | kRw;
  struct Case {
    std::string name;
    uid_t uid;
    gid_t gid;
    uint32_t kill;
    mode_t want;
  };
  Case cases[] = {
      {.name = "outside",
       .uid = kUser,
       .gid = kGroup,
       .kill = FATTR_KILL_SUIDGID,
       .want = kRw},
      {.name = "member",
       .uid = kUser,
       .gid = 0,
       .kill = FATTR_KILL_SUIDGID,
       .want = S_ISGID | kRw},
      {.name = "root", .uid = 0, .gid = kGroup, .kill = 0, .want = kBefore},
      {.name = "root_without_cap_fsetid",
       .uid = 0,
       .gid = kGroup,
       .kill = FATTR_KILL_SUIDGID,
       .want = kRw},
      {.name = "outside_with_cap_fsetid",
       .uid = kUser,
       .gid = kGroup,
       .kill = 0,
       .want = kBefore},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), kBefore, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE | c.kill;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, c.uid, c.gid).error,
        0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    EXPECT_EQ(st.st_size, 2);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
  }

  // A mode alone is applied as asked, setting setgid again.
  ASSERT_OK_AND_ASSIGN(InodeId outside, Id("outside"));
  EXPECT_EQ(Chmod(outside, S_IFREG | 02666).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("outside")));
  EXPECT_EQ(st.st_mode & 07777, 02666u);
}

// Every truncate by a caller without CAP_FSETID carries FATTR_KILL_SUIDGID,
// whatever the file's mode (fs/fuse/dir.c:2241-2243). On a file with neither
// setuid nor setgid it costs nothing over the same truncate without it, from
// root or anyone else: no reopen and fchmod, and no access ACL to read back (a
// chmod that changes only setuid and setgid leaves the ACL as it was,
// fs/posix_acl.c:516-559 (Linux v7.3-rc7), so the clear's is no side effect
// to read back).
TEST_F(DirCacheFSTest, TruncateKillCostsAFileWithoutSetidBitsNothing) {
  const uid_t uids[] = {0, kUser};
  for (uid_t uid : uids) {
    for (std::string_view flag : {"kill", "plain"}) {
      std::string name = absl::StrCat(flag, uid);
      WriteFile(Path(name), "data");
      CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(name), 0666, 0));
    }
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  // The costs of a truncate of `name` from `uid`:kGroup whose valid has
  // `flags`.
  auto costs_of_truncate = [&](const std::string &name, uid_t uid,
                               uint32_t flags) {
    absl::StatusOr<InodeId> f = Id(name);
    CHECK_OK(f.status());
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE | flags;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    counter_.Reset();
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(*f), body, uid, kGroup).error,
        0);
    return counter_.counts();
  };
  for (uid_t uid : uids) {
    SCOPED_TRACE(uid);
    const CostCounter::Counts with =
        costs_of_truncate(absl::StrCat("kill", uid), uid, FATTR_KILL_SUIDGID);
    const CostCounter::Counts without =
        costs_of_truncate(absl::StrCat("plain", uid), uid, 0);
    EXPECT_EQ(with.backing_calls, without.backing_calls);
    EXPECT_EQ(with.steps, without.steps);
  }
}

// A truncate's ftruncate runs as the caller with CAP_FSETID raised again
// from the daemon's permitted set. A daemon thread that dropped it there
// since startup (which refuses a daemon without it) fails the truncate with
// capset's EPERM, and the file is as it was.
TEST_F(DirCacheFSTest, ATruncateFailsWhereTheDaemonLacksCapFsetid) {
  WriteFile(Path("f"), "data");
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::thread([&] {
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
    sets.effective = Without(sets.effective, CAP_FSETID);
    sets.permitted = Without(sets.permitted, CAP_FSETID);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, kUser, kGroup).error,
        -EPERM);
  }).join();
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  EXPECT_EQ(st.st_size, 4);
}

// A write that does not go through passthrough comes after the kernel's own
// removal, as a passthrough write does: fuse_cache_write_iter
// calls kiocb_modified (fs/fuse/file.c:1518 (Linux v7.3-rc7)), which sends
// the SETATTR that sets nothing for a writer without CAP_FSETID. So the
// write itself, run with CAP_FSETID, removes nothing, whoever sends it, and
// whether or not it carries FUSE_WRITE_KILL_SUIDGID (which the pinned
// libfuse 3.18.2 does not hand over). The path that does not go through
// passthrough stays for a backing the kernel refuses it for (ELOOP).
TEST_F(DirCacheFSTest, FallbackWriteRemovesNoPrivilegesItself) {
  constexpr mode_t kBefore = S_ISUID | S_ISGID | kRw;
  struct Case {
    std::string name;
    uid_t uid;
    gid_t gid;
    uint32_t kill;
    mode_t want;
  };
  Case cases[] = {
      {.name = "outside",
       .uid = kUser,
       .gid = kGroup,
       .kill = FUSE_WRITE_KILL_SUIDGID,
       .want = kBefore},
      {.name = "member",
       .uid = kUser,
       .gid = 0,
       .kill = FUSE_WRITE_KILL_SUIDGID,
       .want = kBefore},
      {.name = "outside_with_cap_fsetid",
       .uid = kUser,
       .gid = kGroup,
       .kill = 0,
       .want = kBefore},
      {.name = "root", .uid = 0, .gid = kGroup, .kill = 0, .want = kBefore},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), kBefore, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [open, fh] = Open(f, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Write(f, fh, "x", 0, c.uid, c.gid, c.kill).error, 0);
    EXPECT_EQ(Release(f, fh).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
  }
}

// The credential switch's setgroups fails (EPERM, as in a user
// namespace whose setgroups is denied). The request fails with it before any
// syscall as the caller, the thread is root again (fsgid, set before the
// groups, too), and the process goes on: the next switch works.
TEST_F(DirCacheFSTest, SwitchWhoseSetgroupsFailsFailsTheRequestAsRoot) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("pub"), 0777), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("pub"), 0777, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId pub, Id("pub"));
  std::vector<gid_t> groups = ThreadGroups();

  Setgroups() = {.fail_at = 1, .err = EPERM};
  auto in = static_cast<uint64_t>(pub);
  Reply refused = Send(FUSE_MKDIR, in, MkdirBody("d"), kUser, kGroup);
  Setgroups() = {};
  EXPECT_EQ(refused.error, -EPERM);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("pub/d")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(syscalls::fsgid(), 0u);
  EXPECT_EQ(ThreadGroups(), groups);

  EXPECT_EQ(Send(FUSE_MKDIR, in, MkdirBody("d"), kUser, kGroup).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("pub/d")));
  EXPECT_EQ(st.st_uid, kUser);
}

// An access ACL set on a file, also one with no name left, takes its setgid bit
// only from a caller outside its group without CAP_FSETID, as a native one
// does (fs/posix_acl.c:posix_acl_update_mode).
TEST_F(DirCacheFSTest, AnAclSetOnARemovedFileKeepsSetgidForCapFsetid) {
  constexpr mode_t kSetgid = 02755;
  constexpr gid_t kOther = 1000;  // chosen: not the file's group
  // As kSetgid's permission bits: owner, group, others.
  std::string acl = [] {
    std::string bytes;
    AppendBytes(bytes,
                posix_acl_xattr_header{.a_version = POSIX_ACL_XATTR_VERSION});
    for (auto [tag, perm] :
         {std::pair(ACL_USER_OBJ, 7), std::pair(ACL_GROUP_OBJ, 5),
          std::pair(ACL_OTHER, 5)}) {
      AppendBytes(bytes, posix_acl_xattr_entry{
                             .e_tag = static_cast<uint16_t>(tag),
                             .e_perm = static_cast<uint16_t>(perm),
                             .e_id = static_cast<uint32_t>(ACL_UNDEFINED_ID)});
    }
    return bytes;
  }();
  WriteFile(Path("f"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), kSetgid, 0), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  auto set_acl = [&] {
    auto restore_groups = WithThreadGroups({kOther});
    return Setxattr(f, "system.posix_acl_access", acl, 0, kOther).error;
  };
  EXPECT_EQ(set_acl(), 0);
  EXPECT_EQ(Getattr(f).second.mode & ALLPERMS, kSetgid);
  ThreadAtFsuid thread(0, CapFsetid::kDropped);
  request_pid_ = thread.tid();
  EXPECT_EQ(set_acl(), 0);
  request_pid_.reset();
  EXPECT_EQ(Getattr(f).second.mode & ALLPERMS, kSetgid ^ S_ISGID);
}

}  // namespace
}  // namespace dcfs
