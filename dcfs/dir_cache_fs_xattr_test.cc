// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The extended attributes that DirCacheFS caches, derives and passes on: file
// capabilities and NFSv4 ACLs among them.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/globals.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::UnorderedElementsAre;

// The names of a listxattr answer, whatever order the backing keeps them in.
std::vector<std::string> XattrNamesIn(std::string_view list) {
  std::vector<std::string> names;
  for (std::string_view name : absl::StrSplit(list, '\0')) {
    if (!name.empty()) names.emplace_back(name);
  }
  return names;
}

// An object whose xattrs the server keeps from root is not served.
TEST_F(DirCacheFSTest, AServerThatRefusesRootTheXattrsRefusesTheLookup) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"f"}),
              IsOk());
  ctx_.filesystem.checks_the_requester = true;
  ListxattrFailure() = EACCES;
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, -EACCES);
}

// An xattr that the filesystem makes from other attributes
// (BackingFilesystem::derived_xattrs; NFSv4's ACL, which a chmod
// changes) is the backing's at each request, and in no record; every object
// lists it.
TEST_F(DirCacheFSTest, ADerivedXattrIsTheBackingsEachTime) {
  constexpr char kMade[] = "user.made.list";
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), kMade, BlobOf("1"), 0), IsOk());
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.own", BlobOf("own"), 0), IsOk());
  ASSERT_THAT(BackingSymlinkat("f", DirFd::Cwd(), Path("link")), IsOk());
  // A list that needs more than the usual room.
  WriteFile(Path("long"));
  constexpr size_t kNames = 6;
  constexpr size_t kLongName = 200;
  for (size_t i = 0; i < kNames; ++i) {
    std::string name = absl::StrCat("user.", i, std::string(kLongName, 'n'));
    ASSERT_THAT(BackingSetxattr(Path("long"), name, BlobOf("v"), 0), IsOk());
  }
  Start();
  ctx_.filesystem.derived_xattrs = "user.made.";
  ctx_.derived_xattr_names = {kMade};
  // A list that cannot be read is no error of the lookup, as natively, and the
  // next question for it reads it.
  ListxattrFailure() = EIO;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  constexpr uint32_t kRoom = 64;
  EXPECT_EQ(Listxattr(f, kRoom).payload.size(), 24u);
  EXPECT_THAT(ListXattrs(ctx_, f),
              IsOkAndHolds(Optional(ElementsAre("user.own"))));
  EXPECT_EQ(Listxattr(f, kRoom).payload,
            std::string_view("user.made.list\0user.own\0", 24));
  EXPECT_EQ(Getxattr(f, kMade, kRoom).payload, "1");
  EXPECT_EQ(Setxattr(f, kMade, "2").error, 0);
  EXPECT_EQ(Getxattr(f, kMade, kRoom).payload, "2");
  EXPECT_THAT(ListXattrs(ctx_, f),
              IsOkAndHolds(Optional(ElementsAre("user.own"))));
  // As a chmod has the server make another.
  ASSERT_THAT(BackingSetxattr(Path("f"), kMade, BlobOf("3"), 0), IsOk());
  EXPECT_EQ(Getxattr(f, kMade, kRoom).payload, "3");
  EXPECT_EQ(Removexattr(f, kMade).error, 0);
  EXPECT_EQ(Getxattr(f, kMade, kRoom).error, -ENODATA);
  // One that the filesystem does not have at all is another answer: ext4 has
  // no xattrs of such a prefix.
  ctx_.filesystem.derived_xattrs = "made.";
  EXPECT_EQ(Getxattr(f, "made.list", kRoom).error, -EOPNOTSUPP);
  ctx_.filesystem.derived_xattrs = "user.made.";

  // A symlink lists none.
  auto [met, long_list] = Lookup(kRootInode, "long");
  ASSERT_EQ(met.error, 0);
  EXPECT_THAT(ListXattrs(ctx_, static_cast<InodeId>(long_list.nodeid)),
              IsOkAndHolds(Optional(testing::SizeIs(kNames))));
  auto [found, link] = Lookup(kRootInode, "link");
  ASSERT_EQ(found.error, 0);
  Reply listed = Listxattr(static_cast<InodeId>(link.nodeid), kRoom);
  EXPECT_EQ(listed.error, 0);
  EXPECT_EQ(listed.payload, "");
  // The cache does not answer for an object that is gone.
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  Forget(f, 1);
  EXPECT_EQ(Getxattr(f, kMade, kRoom).error, -ESTALE);
}

// --- The ACL of an NFSv4 server (BackingFilesystem::nfs4_acls) ---------------

class Nfs4AclsTest : public DirCacheFSTest {
 protected:
  static constexpr char kPosixAcl[] = "system.posix_acl_access";
  static constexpr uint32_t kRoom = 4096;
  static constexpr int kRefused = 3000;
  static constexpr mode_t kAllRead = S_IFREG | 0644;
  // Of which the kernel asks no ACL.
  static constexpr mode_t kGroupless = S_IFREG | 0604;
  // A POSIX ACL with one user: an entry for each of the owner, the user, the
  // group, the mask and the others.
  static constexpr size_t kEntries = 5;
  static constexpr size_t kOneUsersBytes =
      sizeof(struct posix_acl_xattr_header) +
      (kEntries * sizeof(struct posix_acl_xattr_entry));

  void StartOnNfs() {
    Start();
    ctx_.filesystem.nfs4_acls = true;
    ctx_.filesystem.derived_xattrs = "system.nfs4_";
    ctx_.derived_xattr_names = {"system.nfs4_acl"};
  }
  void MakeFile(std::string_view name, mode_t mode) {
    WriteFile(Path(name));
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path(name), mode & ALLPERMS, 0),
                IsOk());
  }
};

// A StatxHook that fails the statx after `left` others.
struct FailStatxAfter {
  void operator()() const {
    if (left > 0) {
      StatxHook() = FailStatxAfter{left - 1};
    } else {
      StatxFailure() = EIO;
    }
  }
  size_t left = 0;
};

// As getxattr(2): a buffer that the ACL just fits gets it, a smaller one
// ERANGE.
TEST_F(Nfs4AclsTest, AnAclThatDoesNotFitIsERANGE) {
  MakeFile("f", kAllRead);
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(Getxattr(f, kPosixAcl, kOneUsersBytes).payload.size(),
            kOneUsersBytes);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kOneUsersBytes - 1).error, -ERANGE);
}

// The kernel is given the ACL when it asks for it, which no listxattr shows,
// and the mode as it is.
TEST_F(Nfs4AclsTest, TheKernelIsGivenTheAclItAsksFor) {
  MakeFile("f", kAllRead);
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  Calls().getxattr.clear();
  auto [found, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(found.error, 0);
  EXPECT_EQ(entry.attr.mode, kAllRead);
  EXPECT_THAT(Calls().getxattr, IsEmpty()) << "not asked for with the names";
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  Calls().getxattr.clear();
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  EXPECT_THAT(Calls().getxattr, IsEmpty()) << "known by now";
  EXPECT_EQ(Listxattr(f, kRoom).payload,
            std::string_view("system.nfs4_acl", sizeof("system.nfs4_acl")));
  // Nor one that has the names read.
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  EXPECT_EQ(Listxattr(f, kRoom).payload,
            std::string_view("system.nfs4_acl", sizeof("system.nfs4_acl")));
  // Without the file's type they stay unknown, and the client's own request is
  // asked: of ext4 here, which has no such name.
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  StatxHook() = FailStatxAfter{1};  // The open's comes first.
  EXPECT_THAT(XattrNamesIn(Listxattr(f, kRoom).payload), IsEmpty());
  EXPECT_FALSE(StatxHook()) << "met";
  ASSERT_EQ(Getxattr(f, kPosixAcl, kRoom).error, 0);

  // A chmod has the ACL read again.
  EXPECT_EQ(Chmod(f, kGroupless).error, 0);
  EXPECT_THAT(Calls().getxattr, testing::Not(IsEmpty()));
  EXPECT_EQ(Getattr(f).second.mode, kGroupless);

  // Nor does a chown leave the ACL as it was read before.
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused, kRefused + 1});
  struct fuse_setattr_in chown = {};
  chown.valid = FATTR_UID;
  chown.uid = kRefused;
  std::string body;
  AppendBytes(body, chown);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(),
            kOneUsersBytes + sizeof(struct posix_acl_xattr_entry));

  // Longer than the room of the first question.
  constexpr size_t kMany = 100;
  std::vector<int> many(kMany);
  absl::c_iota(many, kRefused);
  FakeNfs4Acl() = Nfs4AclRefusing(many);
  EXPECT_EQ(Chmod(f, kAllRead).error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(),
            kOneUsersBytes +
                ((many.size() - 1) * sizeof(struct posix_acl_xattr_entry)));

  // That there is none is known too, once asked.
  FakeNfs4Acl() = Nfs4AclRefusing({});
  MakeFile("none", kAllRead);
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId none, Id("none"));
  EXPECT_EQ(Getxattr(none, kPosixAcl, kRoom).error, -ENODATA);
  Calls().getxattr.clear();
  EXPECT_EQ(Getxattr(none, kPosixAcl, kRoom).error, -ENODATA);
  EXPECT_THAT(Calls().getxattr, IsEmpty());
}

// Another xattr is read as it is: one whose value is unknown, as after a set
// that failed (XATTR_CREATE of a name that the file has).
TEST_F(Nfs4AclsTest, AnotherXattrIsReadAsItIs) {
  MakeFile("f", kAllRead);
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", BlobOf("v"), 0), IsOk());
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  struct fuse_setxattr_in create = {};
  create.size = 1;
  create.flags = XATTR_CREATE;
  std::string body(reinterpret_cast<const char *>(&create),
                   FUSE_COMPAT_SETXATTR_IN_SIZE);
  body.append("user.k\0w", sizeof("user.k\0w") - 1);
  ASSERT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), body).error, -EEXIST);
  EXPECT_EQ(Getxattr(f, "user.k", kRoom).payload, "v");
}

// A directory's ACL is read with its name. One that cannot be read is an error
// of the question for it, and of nothing beside it.
TEST_F(Nfs4AclsTest, AnUnreadableAclIsAnErrorOfTheQuestionForIt) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  MakeFile("f", kGroupless);
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  Nfs4AclFailures() = {EIO};
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_THAT(Nfs4AclFailures(), IsEmpty())
      << "the directory's, in the listing";
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(Getxattr(d, kPosixAcl, kRoom).error, -EIO);
  EXPECT_EQ(Getxattr(d, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, -EIO);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  // Bytes that are no ACL are an error too.
  FakeNfs4Acl() = "no list";
  EXPECT_EQ(Chmod(f, kAllRead).error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, -EIO);

  // One that came with the names needs no question.
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  Calls().getxattr.clear();
  EXPECT_EQ(Getxattr(e, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  EXPECT_THAT(Calls().getxattr, IsEmpty());
}

// A removed object that the kernel still has is no less guarded.
TEST_F(Nfs4AclsTest, ARemovedObjectKeepsItsAcl) {
  MakeFile("f", kGroupless);
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.empty", BlobOf(""), 0), IsOk());
  std::string acl = Nfs4AclRefusing({kRefused});
  FakeNfs4Acl() = acl;
  StartOnNfs();
  auto [found, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(found.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  EXPECT_EQ(Getxattr(f, kPosixAcl, 1).error, -ERANGE);
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, -EIO);
  EXPECT_EQ(Getxattr(f, "system.nfs4_acl", kRoom).payload, acl);
  GetxattrFailures() = {{"user.empty", EIO}};
  EXPECT_EQ(Getxattr(f, "user.empty", kRoom).error, -EIO);
  GetxattrFailures().clear();
  ListxattrFailure() = EIO;
  EXPECT_EQ(Listxattr(f, kRoom).error, -EIO);
  FakeNfs4Acl().reset();
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, -ENODATA) << "ext4 has none";
  EXPECT_EQ(Getxattr(f, "user.empty", kRoom).error, 0) << "there, and empty";
  EXPECT_EQ(Getxattr(f, "user.none", kRoom).error, -ENODATA);
}

// The kernel is given the ACL wherever the mode that it was told says something
// else, though the server's agrees with the ACL by now.
TEST_F(Nfs4AclsTest, AnOlderModeDoesNotHideTheAcl) {
  constexpr mode_t kOlder = 0664;
  MakeFile("f", kOlder);
  // As the server has it by now, whose mode is 0644.
  FakeNfs4Acl() = Nfs4AclRefusing({});
  StartOnNfs();
  auto [found, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(found.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, 0).error, 0) << "how long it is";
  EXPECT_EQ(Getxattr(f, kPosixAcl, 1).error, -ERANGE);
  // An error of the cache is not taken for none.
  ASSERT_THAT(ctx_.db.Exec("ALTER TABLE xattrs RENAME TO taken"), IsOk());
  EXPECT_THAT(Getxattr(f, kPosixAcl, kRoom).error,
              testing::Not(testing::AnyOf(0, -ENODATA)));
  ASSERT_THAT(ctx_.db.Exec("ALTER TABLE taken RENAME TO xattrs"), IsOk());
  // Told the mode that says the same, it needs none.
  EXPECT_EQ(Chmod(f, kAllRead).error, 0);
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).error, -ENODATA);
}

// The ACL through a descriptor: of an object that has no row, and with all its
// xattrs.
TEST_F(Nfs4AclsTest, TheAclOfADescriptor) {
  AssertMayWaitForDisk();
  MakeFile("f", kAllRead);
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ReadAclFd(fd), IsOkAndHolds(testing::SizeIs(kOneUsersBytes)));
  EXPECT_THAT(ReadXattrs(ctx_, request_, fd), IsOkAndHolds(IsEmpty()))
      << "of no file";
  EXPECT_THAT(ReadXattrs(ctx_, request_, dir),
              IsOkAndHolds(testing::SizeIs(1)));
  // The type or the ACL cannot be read.
  StatxFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ReadAclFd(fd).status()), EIO);
  StatxFailure() = EIO;
  EXPECT_EQ(StatusToErrno(ReadXattrs(ctx_, request_, fd).status()), EIO);
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(StatusToErrno(ReadAclFd(fd).status()), EIO);
  Nfs4AclFailures() = {ERANGE, EIO};
  EXPECT_EQ(StatusToErrno(ReadAclFd(fd).status()), EIO);

  // A change of the times has none read again.
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Nfs4AclFailures() = {EIO};
  EXPECT_EQ(SetAtime(f, absl::FromUnixSeconds(1)).error, 0);
  EXPECT_THAT(Nfs4AclFailures(), testing::SizeIs(1)) << "not asked";
}

// A new ACL is followed by a chown to the same owner, which has the client ask
// the server for the mode, only where the mode shown is not the ACL's. It would
// take a capability, setuid and setgid, and its failure is not the call's.
TEST_F(Nfs4AclsTest, ANewAclIsFollowedByAChownWhereTheModeIsNotItsOwn) {
  constexpr uid_t kNobody = 65534;
  FakeNfs4Acl() = Nfs4AclRefusing({});
  struct vfs_cap_data capability = {};
  capability.magic_etc = htole32(VFS_CAP_REVISION_2);
  std::string bytes;
  AppendBytes(bytes, capability);
  bytes.resize(XATTR_CAPS_SZ_2);
  auto make = [&](std::string_view name, mode_t mode) {
    MakeFile(name, mode);
    ASSERT_THAT(
        BackingSetxattr(Path(name), "security.capability", BlobOf(bytes), 0),
        IsOk());
  };
  auto chowned = [&](std::string_view name) {
    std::array<char, XATTR_CAPS_SZ_2> value{};
    return !BackingGetxattr(Path(name), "security.capability", value.data(),
                            value.size())
                .ok();
  };
  make("agrees", kAllRead);
  make("other_mode", kGroupless);
  make("setuid", kGroupless | S_ISUID);
  make("unmapped", kGroupless);
  make("fails", kGroupless);
  ASSERT_THAT(
      BackingFchownat(DirFd::Cwd(), Path("unmapped"), kNobody, kNobody, 0),
      IsOk());
  ASSERT_THAT(BackingSetxattr(Path("unmapped"), "security.capability",
                              BlobOf(bytes), 0),
              IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("dir"), 0705), IsOk());
  StartOnNfs();
  auto set = [&](std::string_view name) {
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name));
    EXPECT_EQ(
        Setxattr(id, "system.nfs4_acl", Nfs4AclRefusing({kRefused})).error, 0);
  };
  for (std::string_view name :
       {"agrees", "other_mode", "setuid", "unmapped", "dir"}) {
    SCOPED_TRACE(name);
    set(name);
  }
  EXPECT_FALSE(chowned("agrees"));
  EXPECT_TRUE(chowned("other_mode"));
  EXPECT_FALSE(chowned("setuid"));
  EXPECT_FALSE(chowned("unmapped"));

  // An ACL that says what the mode says, and another xattr.
  ASSERT_OK_AND_ASSIGN(InodeId agrees, Id("agrees"));
  EXPECT_EQ(Setxattr(agrees, "system.nfs4_acl", Nfs4AclRefusing({})).error, 0);
  EXPECT_EQ(Setxattr(agrees, "user.k", "v").error, 0);
  EXPECT_FALSE(chowned("agrees"));

  // The file cannot be opened or looked at, or the ACL not read: the set is
  // done all the same. How many of the first calls of a kind, each failed in
  // its turn, are such.
  ASSERT_OK_AND_ASSIGN(InodeId fails, Id("fails"));
  auto told_of = [&](absl::FunctionRef<void(size_t nth)> fail) {
    constexpr size_t kMostCalls = 8;
    int told = 0;
    for (size_t nth = 0; nth < kMostCalls; ++nth) {
      AllLogCapture log;
      fail(nth);
      int error =
          Setxattr(fails, "system.nfs4_acl", Nfs4AclRefusing({kRefused})).error;
      if (error == 0 && log.Count(absl::LogSeverity::kWarning,
                                  "the mode that a new ACL gave") > 0) {
        ++told;
      }
    }
    return told;
  };
  EXPECT_GE(told_of([](size_t nth) {
              OpenByHandleFailures().assign(nth, 0);
              OpenByHandleFailures().push_back(EIO);
            }),
            1);
  OpenByHandleFailures().clear();
  EXPECT_GE(told_of([](size_t nth) {
              Nfs4AclFailures().assign(nth, 0);
              Nfs4AclFailures().push_back(EIO);
            }),
            1);
  Nfs4AclFailures().clear();
  EXPECT_GE(told_of([](size_t nth) { StatxHook() = FailStatxAfter{nth}; }), 2)
      << "the open's and its own";
  StatxHook() = {};
}

// A write takes setuid and setgid by what the server has, and has the kernel
// ask for the ACL again. A truncate leaves both to the server.
TEST_F(Nfs4AclsTest, AWriteTakesSetuidAndNothingElse) {
  constexpr mode_t kBefore = 06666;
  MakeFile("f", kBefore);
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused});
  StartOnNfs();
  ctx_.filesystem.checks_the_requester = true;
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(), kOneUsersBytes);
  auto set = [&](uint32_t valid) {
    struct fuse_setattr_in in = {};
    in.valid = valid;
    std::string body;
    AppendBytes(body, in);
    ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
    request_pid_ = thread.tid();
    int error = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, kThreadFsuid,
                     kThreadFsuid)
                    .error;
    request_pid_.reset();
    return error;
  };
  auto mode = [&]() -> absl::StatusOr<mode_t> {
    ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
    return st.st_mode & ALLPERMS;
  };
  EXPECT_EQ(set(FATTR_SIZE | FATTR_FH | FATTR_KILL_SUIDGID), 0);
  EXPECT_THAT(mode(), IsOkAndHolds(kBefore));
  // Before a write the kernel sends a SETATTR of nothing.
  ASSERT_EQ(Open(f, O_WRONLY).first.error, 0);
  FakeNfs4Acl() = Nfs4AclRefusing({kRefused, kRefused + 1});
  EXPECT_EQ(set(0), 0);
  EXPECT_THAT(mode(), IsOkAndHolds(0666));
  EXPECT_EQ(Getxattr(f, kPosixAcl, kRoom).payload.size(),
            kOneUsersBytes + sizeof(struct posix_acl_xattr_entry));
  // By a chown to the same group or owner, which takes the file's capabilities
  // too, as a write does; never to one that the client could not map, which
  // would be a change of it.
  struct vfs_cap_data capability = {};
  capability.magic_etc = htole32(VFS_CAP_REVISION_2);
  std::string bytes;
  AppendBytes(bytes, capability);
  bytes.resize(XATTR_CAPS_SZ_2);
  constexpr uint32_t kId = 5000;
  constexpr uint32_t kNobody = 65534;
  constexpr uint32_t kMinusTwo = 0xfffffffe;
  struct Case {
    uid_t owner;
    gid_t group;
    int error;
  };
  for (const Case &c :
       {Case{.owner = kNobody, .group = kId, .error = 0},
        Case{.owner = kId, .group = kNobody, .error = 0},
        Case{.owner = kId, .group = kMinusTwo, .error = 0},
        Case{.owner = kMinusTwo, .group = kNobody, .error = -EPERM}}) {
    SCOPED_TRACE(absl::StrCat(c.owner, ":", c.group));
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("f"), c.owner, c.group, 0),
                IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 04640, 0), IsOk());
    ASSERT_THAT(
        BackingSetxattr(Path("f"), "security.capability", BlobOf(bytes), 0),
        IsOk());
    EXPECT_EQ(set(0), c.error);
    EXPECT_THAT(mode(), IsOkAndHolds(c.error == 0 ? 0640 : 04640));
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f")));
    EXPECT_EQ(st.st_uid, c.owner);
    EXPECT_EQ(st.st_gid, c.group);
    EXPECT_EQ(
        BackingGetxattr(Path("f"), "security.capability", nullptr, 0).ok(),
        c.error != 0);
  }

  // A failure after the chown is one after a change: the kernel is not left
  // with the setuid that it had.
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("f"), 0, 0, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 04640, 0), IsOk());
  WatchDrops();
  auto fail_next = std::make_shared<absl::AnyInvocable<void()>>();
  *fail_next = [&, fail_next] {
    absl::StatusOr<mode_t> now = mode();
    ASSERT_THAT(now, IsOk());
    if (*now & S_ISUID) {
      StatxHook() = [fail_next] { (*fail_next)(); };
    } else {
      StatxFailure() = EIO;
    }
  };
  StatxHook() = [fail_next] { (*fail_next)(); };
  EXPECT_EQ(set(0), -EIO);
  StatxHook() = {};
  EXPECT_THAT(mode(), IsOkAndHolds(0640));
  ExpectDrops({f});
}

// The names of the derived xattrs, which the start asks for: none from a server
// that has no xattrs, and an error where the question fails.
TEST_F(DirCacheFSTest, TheDerivedXattrNamesOfAFilesystemWithoutXattrsAreNone) {
  AssertMayWaitForDisk();
  BackingFilesystem filesystem{.derived_xattrs = "user.made."};
  WriteFile(Path("f"));
  for (std::string_view name : {"user.made.list", "user.own"}) {
    ASSERT_THAT(BackingSetxattr(Path("f"), name, BlobOf("1"), 0), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor f,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  EXPECT_THAT(DerivedXattrNames(filesystem, f),
              IsOkAndHolds(ElementsAre("user.made.list")));
  ListxattrFailure() = EOPNOTSUPP;
  EXPECT_THAT(DerivedXattrNames(filesystem, f), IsOkAndHolds(IsEmpty()));
  ListxattrFailure() = EIO;
  EXPECT_EQ(StatusToErrno(DerivedXattrNames(filesystem, f).status()), EIO);
}

// What the source's mount does not support at all is EOPNOTSUPP, as there, and
// what an object lacks ENODATA. The kernel's own question for an ACL is
// always the latter: it takes no other answer for "none" (fs/fuse/acl.c:
// __fuse_get_acl, Linux v6.12 and v6.18).
TEST_F(DirCacheFSTest, AnXattrThatTheMountDoesNotSupportIsAnotherAnswer) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(Getxattr(f, "user.none").error, -ENODATA) << "ext4 has these";
  ctx_.unsupported_xattrs = {"user.", "security.capability"};
  EXPECT_EQ(Getxattr(f, "user.none").error, -EOPNOTSUPP);
  EXPECT_EQ(Getxattr(f, "security.capability").error, -EOPNOTSUPP);
  EXPECT_EQ(Getxattr(f, "security.selinux").error, -ENODATA);
  EXPECT_EQ(Getxattr(f, "trusted.none").error, -ENODATA);
  EXPECT_EQ(Getxattr(f, "system.posix_acl_access").error, -ENODATA);
  ctx_.unsupported_xattrs = {"system.posix_acl_access",
                             "system.posix_acl_default"};
  EXPECT_EQ(Getxattr(f, "system.posix_acl_access").error, -EOPNOTSUPP);
  EXPECT_EQ(Getxattr(f, "system.posix_acl_default").error, -EOPNOTSUPP);
  EXPECT_EQ(Getxattr(f, "user.none").error, -ENODATA);
}

// A name that the filesystem has no handler for is known at the root, so the
// object is not opened for it and the cache gets no row.
TEST_F(DirCacheFSTest, AnXattrWithoutAHandlerIsNotAskedOfTheObject) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  uint64_t before = ctx_.backing_calls;
  for (std::string_view name : {"foo.bar", "foo.", "foo", "system.none"}) {
    EXPECT_EQ(Getxattr(f, name).error, -EOPNOTSUPP) << name;
    EXPECT_THAT(GetXattr(ctx_, f, name),
                IsOkAndHolds(testing::Eq(std::nullopt)))
        << name << " is not recorded as absent";
  }
  EXPECT_EQ(Getxattr(f, "user.").error, -EINVAL);
  EXPECT_EQ(ctx_.backing_calls, before);
  // ext4 has a handler for this prefix.
  EXPECT_EQ(Getxattr(f, "gnu.none").error, -ENODATA);
  EXPECT_GT(ctx_.backing_calls, before);
}

// What the root says but EOPNOTSUPP, or EINVAL of a bare prefix, is no answer
// for every object: the object is asked itself.
TEST_F(DirCacheFSTest, AnotherErrorOfTheRootIsNotTheObjects) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  for (std::string_view name : {"foo.", "foo.bar", "foo"}) {
    GetxattrFailures() = {{std::string(name), EIO}};
    uint64_t before = ctx_.backing_calls;
    EXPECT_EQ(Getxattr(f, name).error, -EIO) << name;
    EXPECT_GT(ctx_.backing_calls, before) << name;
  }
  GetxattrFailures().clear();
  // The kind has no support, by the start; its bare prefix is none of it.
  ctx_.unsupported_xattrs = {"user."};
  EXPECT_EQ(Getxattr(f, "user.").error, -EINVAL);
  // There is no root to ask.
  ctx_.mounts = MountFds();
  EXPECT_EQ(Getxattr(f, "foo.bar").error, -ENOENT);
  ASSERT_THAT(MarkXattrsUnknown(ctx_, kRootInode), IsOk());
  EXPECT_EQ(Getxattr(kRootInode, "trusted.none").error, -ENOENT);
}

// A client's own read of an xattr that the cache does not know, while something
// happens between the sizing and the read of its value.
// No proof: tried crux-llvm, which proves what such a read answers
// (//tools/parser_proof:xattr_for_client_proof_test) over stubs of its calls.
// It cannot run the kernel's own, with the request and the reply, as here.
TEST_F(DirCacheFSTest, AnUnknownXattrIsReadThoughItChangesMeanwhile) {
  AssertMayWaitForDisk();
  constexpr uint32_t kRoom = 64;
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", BlobOf("v"), 0), IsOk());
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.empty", BlobOf(""), 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto unknown = [&] { ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk()); };
  auto grow = [&](std::string_view value) {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", BlobOf(value), 0), IsOk());
  };

  // It grew: the client's own request is asked, with the client's room.
  unknown();
  GetxattrSizedHook() = [&] { grow("vv"); };
  Calls() = XattrCalls();
  EXPECT_EQ(Getxattr(f, "user.k", kRoom).payload, "vv");
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u, kRoom));

  // Another request changed the object: it is answered and not recorded.
  unknown();
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BeginAttrChange(ctx_, f), IsOk());  // Ends at once.
  };
  int before = absl::SetVLogLevel("backing", 1);
  EXPECT_EQ(Getxattr(f, "user.k", kRoom).payload, "vv");
  absl::SetVLogLevel("backing", before);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(testing::Eq(std::nullopt)));

  // An empty value needs no read.
  unknown();
  Calls() = XattrCalls();
  Reply empty = Getxattr(f, "user.empty", kRoom);
  EXPECT_EQ(empty.error, 0);
  EXPECT_EQ(empty.payload, "");
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u));

  // The read fails, or finds the file gone when it is asked again.
  unknown();
  GetxattrSizedHook() = [] { GetxattrFailures() = {{"user.k", EIO}}; };
  EXPECT_EQ(Getxattr(f, "user.k", kRoom).error, -EIO);
  GetxattrFailures().clear();
  unknown();
  GetxattrSizedHook() = [&] {
    grow("vvv");
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  };
  EXPECT_EQ(Getxattr(f, "user.k", kRoom).error, -ESTALE);
  // Its row went with it.
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<std::string>>> request(
      io, RefreshXattr(ctx_, request_, f, "user.k"));
  EXPECT_THAT(AnswerAtOnce(io, request).status(), Not(IsOk()));
}

// As above, a client's own list of the names.
// No proof: tried crux-llvm, which proves what such a list answers
// (//tools/parser_proof:xattr_client_list_proof_test, xattr_whole_waiting) over
// stubs of its calls. It cannot run the kernel's own, with the request and the
// reply, as here.
TEST_F(DirCacheFSTest, UnknownNamesAreListedThoughTheyChangeMeanwhile) {
  constexpr uint32_t kRoom = 64;
  // More than is asked for at once.
  constexpr uint32_t kMuchRoom = 4096;
  constexpr size_t kLongName = 200;
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto unknown = [&] {
    ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
    Calls() = XattrCalls();
  };
  auto set = [&](std::string_view name) {
    EXPECT_THAT(BackingSetxattr(Path("f"), name, BlobOf("v"), 0), IsOk());
  };
  auto remove = [&](std::string_view name) {
    EXPECT_THAT(BackingRemovexattr(Path("f"), name), IsOk());
  };
  auto names = [&](uint32_t room) {
    return XattrNamesIn(Listxattr(f, room).payload);
  };

  // The last one goes before the list is read.
  set("user.a");
  unknown();
  ListxattrSizedHook() = [&] { remove("user.a"); };
  EXPECT_THAT(names(kRoom), IsEmpty());
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, sizeof("user.a")));

  // One goes before its value is read.
  set("user.a");
  set("user.b");
  unknown();
  GetxattrSizedHook() = [&] { remove("user.a"); };
  // (Whose is read first is the filesystem's to say.)
  EXPECT_THAT(names(kRoom), testing::IsSubsetOf({"user.a", "user.b"}));

  // The list grew, or cannot be read: the client's own request is asked, with
  // the client's room.
  unknown();
  ListxattrSizedHook() = [&] { set("user.c"); };
  EXPECT_THAT(names(kRoom), UnorderedElementsAre("user.b", "user.c"));
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, sizeof("user.b"), kRoom));
  unknown();
  ListxattrFailure() = EIO;
  EXPECT_THAT(names(kRoom), UnorderedElementsAre("user.b", "user.c"));

  // A filesystem without xattrs has no names.
  unknown();
  ListxattrFailure() = EOPNOTSUPP;
  EXPECT_THAT(names(kRoom), IsEmpty());

  // With derived names, a list is asked for at once, and again if it is long.
  ctx_.filesystem.derived_xattrs = "user.made.";
  for (char last = 'a'; last < 'g'; ++last) {
    set(absl::StrCat("user.", std::string(kLongName, 'n'),
                     std::string(1, last)));
  }
  unknown();
  EXPECT_THAT(names(kMuchRoom), testing::SizeIs(8));
  EXPECT_THAT(Calls().listxattr, testing::SizeIs(testing::Ge(3)))
      << "at once, then sized and read";
  ctx_.filesystem.derived_xattrs = {};

  // The file is gone when it is asked again.
  unknown();
  ListxattrSizedHook() = [&] {
    set("user.d");
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  };
  EXPECT_EQ(Listxattr(f, kMuchRoom).error, -ESTALE);
}

// Which those are, the start asks: none on ext4, and of procfs, which has no
// xattrs, all.
TEST_F(DirCacheFSTest, TheStartAsksWhichXattrsTheMountDoesNotSupport) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  // A filesystem that asks a server is asked for a name of each kind.
  BackingFilesystem client = {.derived_xattrs = "system.nfs4_",
                              .nfs4_acls = true};
  EXPECT_THAT(UnsupportedXattrs({}, source), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(UnsupportedXattrs(client, source), IsOkAndHolds(IsEmpty()));
  // Nor one that is there.
  ASSERT_THAT(BackingSetxattr(Path("."), "user.dcfs", BlobOf("v"), 0), IsOk());
  EXPECT_THAT(UnsupportedXattrs(client, source), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::Cwd(), "/proc", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(
      UnsupportedXattrs(client, proc),
      IsOkAndHolds(ElementsAre("user.", "trusted.", "security.capability")));
  EXPECT_THAT(UnsupportedXattrs({}, proc),
              IsOkAndHolds(ElementsAre("user.", "trusted.", "security.",
                                       "system.posix_acl_access",
                                       "system.posix_acl_default")));
  EXPECT_THAT(UnsupportedXattrs(client, FileDescriptor()).status(),
              Not(IsOk()));
}

// A setxattr the backing filesystem accepts is recorded in the cache as
// stored, right away, with the attributes refreshed for its ctime: no
// backing read is needed to answer for it.
TEST_F(DirCacheFSTest, SetxattrRecordsWhatTheBackingFilesystemStored) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_TRUE(before.valid);
  ASSERT_EQ(Setxattr(f, "user.k", "v").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(testing::Optional(std::string("v"))));
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_THAT(Dirty(), Contains(f));  // Until a sync point covers it.
}

// A lookup's probe whose xattr list grew while it was read (ERANGE) leaves
// the row's set unknown (RecordXattrs); when that cannot be recorded the
// lookup fails, rather than commit a row whose set may be complete and
// stale.
TEST_F(DirCacheFSTest, ALookupWhoseXattrsCannotBeMarkedUnknownFails) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", kFileCapability, 0), IsOk());
  Start();
  ListxattrSizedHook() = [path = Path("f")] {
    EXPECT_THAT(BackingSetxattr(path, "user.b", kFileCapability, 0), IsOk());
  };
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_unknown BEFORE UPDATE OF "
                       "xattrs_complete ON inodes BEGIN SELECT "
                       "RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_NE(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_unknown"), IsOk());
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
}

// The same for a written file, whose probe records no set at all (a mapping
// may have punched its capability: MayBePunched).
TEST_F(DirCacheFSTest,
       AWrittenFilesLookupWhoseXattrsCannotBeMarkedUnknownFails) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"f"}),
              IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_unknown BEFORE UPDATE OF "
                       "xattrs_complete ON inodes BEGIN SELECT "
                       "RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_NE(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_unknown"), IsOk());
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
}

// On a filesystem with no xattrs a file has none to list, whether it still has
// a name or not.
TEST_F(DirCacheFSTest, WhereTheBackingHasNoXattrsNoneAreListed) {
  WriteFile(Path("f"));
  Start();
  ListxattrFailure() = EOPNOTSUPP;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(ListxattrFailure(), 0) << "asked by the lookup";
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(Optional(IsEmpty())));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ListxattrFailure() = EOPNOTSUPP;
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), 0U);
  EXPECT_EQ(ListxattrFailure(), 0) << "asked of the removed file";
}

// A lookup reads the new object's xattrs whole to record them. A writer that
// grows a value between its sizing and its read makes that read ERANGE, which
// a lookup does not answer on the backing: the lookup succeeds and the
// object's xattrs stay unknown, for a client's own request to resolve.
TEST_F(DirCacheFSTest, ALookupWhoseValueGrowsWhileItIsReadLeavesXattrsUnknown) {
  WriteFile(Path("f"));
  uint8_t small[] = {'v'};
  uint8_t grown[] = {'v', 'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", small, 0), IsOk());
  Start();
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };
  Calls() = XattrCalls();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  // One sizing and one read, the last of them ERANGE: no second sizing.
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u));
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(XattrSizeIn(Getxattr(f, "user.k")), 2u);
}

// As above, for the list: a name added between the sizing and the read.
TEST_F(DirCacheFSTest, ALookupWhoseListGrowsWhileItIsReadLeavesXattrsUnknown) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", v, 0), IsOk());
  Start();
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.b", v, 0), IsOk());
  };
  Calls() = XattrCalls();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, sizeof("user.a")));
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), 2 * sizeof("user.a"));
}

// Linking a closed O_TMPFILE file back into a name (LinkRemoved) reads its
// xattrs whole to record them (RecordRelinked). A value that grows between
// the sizing and the read makes that ERANGE, which a link does not answer on
// the backing: the link succeeds and the xattrs stay unknown until a client's
// own request resolves them.
TEST_F(DirCacheFSTest, ALinkWhoseValueGrowsWhileItIsReadLeavesXattrsUnknown) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Setxattr(tmp.id, "user.k", "v").error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  // The file has no name: the test reaches it by the descriptor DirCacheFS
  // holds on it (a link in /proc/self/fd to "/#<inode> (deleted)": the
  // source's clone, in no mount table, shows from its own root,
  // fs/d_path.c:__prepend_path, Linux v6.18).
  std::string held;
  absl::StatusOr<std::vector<std::string>> fds = ListDirectory("/proc/self/fd");
  ASSERT_THAT(fds, IsOk());
  for (const std::string &fd : *fds) {
    char link[PATH_MAX];
    absl::StatusOr<size_t> length = BackingReadlinkat(
        DirFd::Cwd(), absl::StrCat("/proc/self/fd/", fd), link, sizeof(link));
    if (!length.ok()) continue;  // The listing's own descriptor is gone.
    std::string_view target(link, *length);
    if (absl::StartsWith(target, "/#") &&
        absl::EndsWith(target, " (deleted)")) {
      held = absl::StrCat("/proc/self/fd/", fd);
    }
  }
  ASSERT_FALSE(held.empty()) << "no descriptor on the removed file";
  uint8_t grown[] = {'v', 'v'};
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(held, "user.k", grown, 0), IsOk());
  };

  Calls() = XattrCalls();
  EXPECT_EQ(Link(tmp.id, kRootInode, "g").error, 0);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  // One sizing and one read, the last of them ERANGE: no second sizing.
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u));
  EXPECT_THAT(GetXattr(ctx_, tmp.id, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListXattrs(ctx_, tmp.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  Reply value = Getxattr(tmp.id, "user.k", kRoomyXattrBuffer);
  EXPECT_EQ(value.error, 0);
  EXPECT_EQ(value.payload, "vv");
}

// A create can carry an xattr: a file made in a directory with a default ACL
// has the access ACL that gives it (system.posix_acl_access). A name added
// between the sizing and the read of its list makes the read ERANGE, which a
// create does not answer on the backing: the create succeeds and the new
// file's xattrs stay unknown (RecordNewChild).
TEST_F(DirCacheFSTest, ACreateWhoseInheritedXattrsGrowLeavesThemUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // POSIX ACL xattr, version 2: (tag, perm, id) entries of u16, u16, u32.
  // ACL_USER_OBJ, ACL_USER (uid 0), ACL_GROUP_OBJ, ACL_MASK, ACL_OTHER: the
  // named user makes it more than the mode, so a file made here inherits it.
  constexpr uint8_t kUndefinedId = 0xff;  // ACL_UNDEFINED_ID, all four bytes.
  constexpr uint8_t kReadWriteExecute = 7;
  constexpr size_t kIdBytes = 4;
  std::vector<uint8_t> acl = {2, 0, 0, 0};
  auto entry = [&acl](int tag, uint8_t id_byte) {
    acl.insert(acl.end(), {static_cast<uint8_t>(tag), 0, kReadWriteExecute, 0});
    acl.insert(acl.end(), kIdBytes, id_byte);
  };
  entry(ACL_USER_OBJ, kUndefinedId);
  entry(ACL_USER, 0);
  entry(ACL_GROUP_OBJ, kUndefinedId);
  entry(ACL_MASK, kUndefinedId);
  entry(ACL_OTHER, kUndefinedId);
  ASSERT_THAT(BackingSetxattr(Path("d"), "system.posix_acl_default", acl, 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  uint8_t v[] = {'v'};
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("d/new"), "user.b", v, 0), IsOk());
  };

  Calls() = XattrCalls();
  Created created = Create(d, "new", O_RDWR | O_CREAT | O_EXCL);
  EXPECT_EQ(created.reply.error, 0);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  // One sizing, and one read of the inherited name: ERANGE once the hook ran.
  EXPECT_THAT(Calls().listxattr,
              ElementsAre(0u, sizeof("system.posix_acl_access")));
  EXPECT_THAT(ListXattrs(ctx_, created.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(XattrNamesIn(Listxattr(created.id, kRoomyXattrBuffer).payload),
              UnorderedElementsAre("system.posix_acl_access", "user.b"));
}

// While a file is in the written-file set its security.capability is not
// recorded: a mapping's MADV_REMOVE removes it on the backing alone
// (kernel_facts_mapping_test; formal/dcfs_atime.tla, CapFillable;
// known_bugs/cap_filled_while_written). Its last FORGET lets it be.
TEST_F(DirCacheFSTest, AWrittenFilesCapabilityIsNotRecordedUntilItsLastForget) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  Forget(f, 1);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(Optional(::testing::_)));
}

// Row F3014 (russ, 2026-12-22: "we should be optimizing on minimizing
// spinups"): the last release of a written file reads its whole xattr set
// through the shared descriptor, while the disk is up, and records it, the
// capability absent included (a mapping can only remove it:
// kernel_facts_mapping_test; formal/dcfs_atime.tla, ReleaseCap), so that
// no later request for them reads the backing, before the kernel's last
// FORGET or after; the FORGET, which may come when the disk sleeps, reads
// no xattr.
constexpr uint8_t kValueA[] = {'v', 'a'};

class ReleaseRecordsXattrsTest : public DirCacheFSTest {
 protected:
  // "f", with user.a and no capability, opened for writing and released.
  InodeId WriteAndRelease();
  // Its list, a present name, an absent one and the capability, each
  // served with no backing call.
  void ExpectXattrsFromTheCache(InodeId f);
  // The kernel's last FORGET of `f` (in a batch if `batch`): it reads no
  // xattr; then a lookup, and `f`'s attributes and xattrs served with no
  // backing call.
  void ForgetAndExpectFromTheCache(InodeId f, bool batch);
};

InodeId ReleaseRecordsXattrsTest::WriteAndRelease() {
  WriteFile(Path("f"));
  EXPECT_THAT(BackingSetxattr(Path("f"), "user.a", kValueA, 0), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  EXPECT_EQ(open.error, 0);
  EXPECT_EQ(Release(f, fh).error, 0);
  return f;
}

void ReleaseRecordsXattrsTest::ExpectXattrsFromTheCache(InodeId f) {
  counter_.Reset();
  Reply list = Listxattr(f, kRoomyXattrBuffer);
  EXPECT_EQ(list.error, 0);
  EXPECT_THAT(XattrNamesIn(list.payload), ElementsAre("user.a"));
  Reply present = Getxattr(f, "user.a", kRoomyXattrBuffer);
  EXPECT_EQ(present.error, 0);
  EXPECT_EQ(present.payload, "va");
  EXPECT_EQ(Getxattr(f, "user.absent").error, -ENODATA);
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

void ReleaseRecordsXattrsTest::ForgetAndExpectFromTheCache(InodeId f,
                                                           bool batch) {
  Calls() = XattrCalls();
  if (batch) {
    BatchForget({{f, 1}});
  } else {
    Forget(f, 1);
  }
  EXPECT_THAT(Calls().listxattr, ::testing::IsEmpty());
  EXPECT_THAT(Calls().getxattr, ::testing::IsEmpty());
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ExpectXattrsFromTheCache(f);
  counter_.Reset();
  EXPECT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

TEST_F(ReleaseRecordsXattrsTest, FromTheLastReleaseOnNothingReadsTheBacking) {
  InodeId f = WriteAndRelease();
  ExpectXattrsFromTheCache(f);
  ForgetAndExpectFromTheCache(f, /*batch=*/false);
}

TEST_F(ReleaseRecordsXattrsTest, AfterABatchForgetNothingReadsTheBacking) {
  ForgetAndExpectFromTheCache(WriteAndRelease(), /*batch=*/true);
}

// A last release reads no xattr where it could record none: the file has no
// link left (its row goes with this release: RetireRemoved), or its row is
// gone (invalidated while open). Each is a written file whose set is not
// recorded (its writable open's phase 1 forgot the capability), so only these
// guards keep the read away. (Nor where its statx failed: proved,
// tools/parser_proof/proof_only/harness_release_record.cc.)
class ReleaseReadsNoXattrsTest : public DirCacheFSTest {
 protected:
  // "f" written this run and opened for writing, its writer still open.
  InodeId OpenWriter(uint64_t &fh);
  void ExpectReleaseReadsNoXattrs(InodeId f, uint64_t fh);
};

InodeId ReleaseReadsNoXattrsTest::OpenWriter(uint64_t &fh) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, writer_fh] = Open(f, O_RDWR);
  EXPECT_EQ(open.error, 0);
  fh = writer_fh;
  return f;
}

void ReleaseReadsNoXattrsTest::ExpectReleaseReadsNoXattrs(InodeId f,
                                                          uint64_t fh) {
  Calls() = XattrCalls();
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Calls().listxattr, IsEmpty());
  EXPECT_THAT(Calls().getxattr, IsEmpty());
}

TEST_F(ReleaseReadsNoXattrsTest, AReadersOfAFileWithNoLinkLeft) {
  uint64_t rw_fh = 0;
  InodeId f = OpenWriter(rw_fh);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ExpectReleaseReadsNoXattrs(f, ro_fh);
}

TEST_F(ReleaseReadsNoXattrsTest, AWritersOfAFileWithNoLinkLeft) {
  uint64_t rw_fh = 0;
  InodeId f = OpenWriter(rw_fh);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ExpectReleaseReadsNoXattrs(f, rw_fh);
}

TEST_F(ReleaseReadsNoXattrsTest, AWritersWhoseRowIsGone) {
  uint64_t rw_fh = 0;
  InodeId f = OpenWriter(rw_fh);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  ExpectReleaseReadsNoXattrs(f, rw_fh);
}

// A capability present at the record stays unknown (a punch may remove
// it), and later last releases read nothing for it: the record marks the
// unknown its own (RecordXattrSet, xattrs.recorded), which tells it from a
// mutation's. A read could learn only that a
// punch removed it since, and the first request for it after the last
// FORGET reads it anyway. A later writable open forgets it as any
// mutation's phase 1 does (its write may remove it, and it is no longer
// the record's), so the release after it reads the set again.
TEST_F(DirCacheFSTest, APresentCapabilitysLaterReleasesReadNoXattrs) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", kValueA, 0), IsOk());
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  for (int reader = 0; reader < 2; ++reader) {
    SCOPED_TRACE(reader);
    auto [ro, ro_fh] = Open(f, O_RDONLY);
    ASSERT_EQ(ro.error, 0);
    Calls() = XattrCalls();
    ASSERT_EQ(Release(f, ro_fh).error, 0);
    EXPECT_THAT(Calls().listxattr, IsEmpty());
    EXPECT_THAT(Calls().getxattr, IsEmpty());
  }
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, f, "user.a"),
              IsOkAndHolds(Optional(::testing::_)));
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  Calls() = XattrCalls();
  ASSERT_EQ(Release(f, again_fh).error, 0);
  EXPECT_THAT(Calls().listxattr, Not(IsEmpty()));
}

// A capability present at the last release stays unknown while the written
// hold stands: a punch through a mapping removes it on the backing alone,
// which its getxattr then shows; the other names are served all the same.
TEST_F(DirCacheFSTest, APresentCapabilityAtTheLastReleaseIsNotRecorded) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", kValueA, 0), IsOk());
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, f, "user.a"),
              IsOkAndHolds(Optional(::testing::_)));
  ASSERT_THAT(BackingRemovexattr(Path("f"), "security.capability"), IsOk());
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
}

// A record that fails (here a trigger refuses the UPDATE that marks the set
// complete) leaves the set as the writable open left it, unknown, and the
// release succeeds all the same.
TEST_F(DirCacheFSTest, ALastReleaseWhoseXattrRecordFailsLeavesTheSetUnknown) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_complete BEFORE UPDATE OF "
                       "xattrs_complete ON inodes BEGIN SELECT RAISE(FAIL, "
                       "'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_complete"), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// The same for a relinked object, a written file from the reinstatement of
// its row on (ReinstateInode's written hold), before the settle or the
// LINK's own NoteRowBack puts it in the written-file set: the probe's read
// of its xattrs records no capability (RecordXattrs, MayBePunched), so a
// punch through a mapping of it, which removes the capability on the
// backing alone, leaves nothing stale to serve. Through a LINK that records
// (`record_fails` false: RecordRelinked) and through a LOOKUP's resolve
// after one that does not (RecordChild's UpsertInode).
class RelinkCapabilityTest
    : public DirCacheFSTest,
      public testing::WithParamInterface<bedrock::NamedInput<bool>> {};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, RelinkCapabilityTest,
    testing::Values(bedrock::NamedInput<bool>{"ALinksRecord", false},
                    bedrock::NamedInput<bool>{"AResolvesReinstatement", true}),
    bedrock::CaseName());

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkCapabilityTest, LeavesTheCapabilityUnrecorded) {
  bool record_fails = GetParam().input;
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(
      Setxattr(tmp.id, "security.capability",
               std::string_view(reinterpret_cast<const char *>(kFileCapability),
                                sizeof(kFileCapability)))
          .error,
      0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  if (record_fails) StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  if (record_fails) {
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
    ASSERT_EQ(Lookup(kRootInode, "named").first.error, 0);
  }
  ASSERT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(GetXattr(ctx_, tmp.id, "security.capability"),
              IsOkAndHolds(std::nullopt));
  // A punch through a mapping removes it on the backing alone.
  ASSERT_THAT(BackingRemovexattr(Path("named"), "security.capability"), IsOk());
  EXPECT_EQ(Getxattr(tmp.id, "security.capability").error, -ENODATA);
}

// The capability of a file open for writing is read from the backing once
// if it has none: a mapping can only remove one, and the file's dirty row
// covers what was read for as long as the file is open
// (formal/dcfs_atime.tla, AbsentCapFillable).
TEST_F(DirCacheFSTest, AnOpenWrittenFilesAbsentCapabilityIsReadOnce) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  BackingCalls calls;
  observers_->Add(&calls);
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  observers_->Remove(&calls);
  EXPECT_THAT(calls.calls, ElementsAre("XattrOf"));
}

// Not of one that is only mapped: what was read absent may be a punch no
// sync point has covered, and nothing marks it for a power loss that brings
// the capability back (known_bugs/absent_cap_filled_while_mapped).
TEST_F(DirCacheFSTest, AMappedFilesAbsentCapabilityIsNotRecorded) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(BackingRemovexattr(Path("f"), "security.capability"), IsOk());
  EXPECT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
}

// The last writer's release records the set though a reader stays, so that
// the reader's own, which may come long after the disk was last used
// (tail -f of a log), reads none.
TEST_F(ReleaseRecordsXattrsTest, TheLastWritersReleaseRecordsForAReaderLeft) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", kValueA, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  auto [writer, writer_fh] = Open(f, O_RDWR);
  ASSERT_EQ(writer.error, 0);
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  ASSERT_EQ(Release(f, writer_fh).error, 0);
  ExpectXattrsFromTheCache(f);
  Calls() = XattrCalls();
  ASSERT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_THAT(Calls().listxattr, IsEmpty());
  ExpectXattrsFromTheCache(f);
}

// A SETXATTR of the capability of a written file records nothing of it (a
// mapping may punch it, which no sync point would show: MayRecordCapability)
// and is no failure: nothing is logged at ERROR, and the next read of it
// asks the backing.
TEST_F(DirCacheFSTest, ASetCapabilityOfAWrittenFileIsNotRecordedNorAFailure) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  AllLogCapture log;
  ASSERT_EQ(
      Setxattr(f, "security.capability",
               std::string_view(
                   reinterpret_cast<const char *absl_nonnull>(kFileCapability),
                   sizeof(kFileCapability)))
          .error,
      0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
}

}  // namespace
}  // namespace dcfs
