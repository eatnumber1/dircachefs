// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a FUSE mount's file handles hold and what the kernel asks of the
// server when a handle's inode is no longer in its cache
// (docs/plan/notes/node-ids-from-backing-2026-12-25.md,
// facts 5 to 8; Linux v6.12, v6.18 and
// v7.3-rc7: fs/fuse/inode.c:fuse_encode_fh, fuse_get_dentry, fuse_get_parent,
// fuse_iget, fs/fuse/dir.c:fuse_lookup_name). The server is
// fusewire/testonly/raw_fuse.h with FUSE_EXPORT_SUPPORT.
//
// Design step 3 derives a node id and a generation from the backing's inode
// number and generation; step 4 rebuilds the row of a node id the kernel asks
// for after the daemon lost it, on the one request that can name such an id:
// LOOKUP of "." (and ".." for a directory). What these tests pin:
// - the handle is the node id (two words) and the generation's low 32 bits
//   (fuse_entry_out's generation is 64 bits, the inode's i_generation 32):
//   a backing generation above 2^32 is cut, and must be, the same way, in the
//   rebuilt reply, or the kernel would call the inode stale;
// - what the kernel does with the reply of LOOKUP "." that names another node
//   id, another generation or nothing: ESTALE for each. fuse_get_dentry has
//   -EIO for another node id, but do_handle_to_path (fs/fhandle.c) turns every
//   error of the filesystem but ENOMEM into ESTALE, so the errno does not tell
//   the three apart (the design's table said EIO); the request does: one
//   LOOKUP of "." each, and the rebuilt reply is checked by the kernel by node
//   id and by generation, whichever is wrong;
// - which requests an open_by_handle_at of an inode the kernel forgot sends:
//   for a file one, LOOKUP "."; for a directory, also what reconnects it to
//   the root, which names a node id too, and which is not the same on a mount
//   with dcfs's init flags and timeouts (READDIRPLUS of a parent that fits
//   in one reply, and then no GETATTR or LOOKUP of its name) as on one
//   without them, and which, if the directory is not in the first reply of
//   its parent, goes on with READDIR and then a LOOKUP of the name
//   (READDIRPLUS_AUTO, fuse_use_readdirplus; get_name stops at the entry);
//   a directory whose attributes expire (dcfs replies a timeout of 0 for
//   some objects) is also asked GETATTR. So the requests that can name a node
//   id the daemon lost are more than LOOKUP "." and "..", and step 4 must
//   answer each of those the same way.
// Without the first, a derived generation of an inode with a high generation
// (xfs's counter, btrfs's transaction number) would make every handle stale;
// without the last, step 4 would answer a request it cannot rebuild for.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// include/linux/exportfs.h:fid_type, which is not UAPI: FILEID_INO64_GEN,
// three 32-bit words: the node id's high and low halves, and the generation
// (fs/fuse/inode.c:fuse_encode_fh).
constexpr int kFileidIno64Gen = 0x81;
constexpr size_t kHandleBytes = 12;
constexpr size_t kWord = 4;
constexpr size_t kNodeHighAt = 0;
constexpr size_t kNodeLowAt = 4;
constexpr size_t kGenerationAt = 8;
constexpr uint64_t kHighGeneration = (uint64_t{1} << 32) + 5;
constexpr uint32_t kLowGeneration = 5;
constexpr int kLowBits = 32;

// Drops the dentries and inodes nothing holds, which makes the kernel queue
// a FORGET of each node it looked up.
absl::Status DropDentriesAndInodes() {
  return WriteStringToFile("/proc/sys/vm/drop_caches", "2");
}

std::string Request(uint32_t opcode, uint64_t node,
                    std::string_view name = "") {
  std::string text = absl::StrCat("opcode ", opcode, " node ", node);
  if (!name.empty()) absl::StrAppend(&text, " name ", name);
  return text;
}

// The requests that name a node id, opcode and name, in order.
std::vector<std::string> NodeRequests(const std::vector<DecodedRequest> &all) {
  std::vector<std::string> seen;
  for (const DecodedRequest &request : all) {
    if (request.header.opcode == FUSE_FORGET ||
        request.header.opcode == FUSE_BATCH_FORGET) {
      continue;  // queued by the kernel whenever it drops an inode
    }
    const auto *lookup = std::get_if<LookupRequest>(&request.body);
    seen.push_back(Request(request.header.opcode, request.header.nodeid,
                           lookup == nullptr ? "" : lookup->name));
  }
  return seen;
}

class FuseHandlesTestBase : public testing::Test {
 protected:
  virtual RawFuse::Options MountOptions() const = 0;

  void TearDown() override { mount_ = FileDescriptor(); }

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        fuse_,
        RawFuse::Mount(
            absl::StrCat(
                testing::UnitTest::GetInstance()->current_test_info()->name(),
                "_", MountOptions().dcfs_policy),
            MountOptions()));
    ASSERT_OK_AND_ASSIGN(mount_, fuse_->Serve([&] {
      return BackingOpenat(DirFd::Cwd(), fuse_->mountpoint(),
                           O_RDONLY | O_DIRECTORY);
    }));
  }

  // The handle of `name` in the root, and the node id and generation in it.
  struct Held {
    ExportedHandle handle;
    uint64_t node = 0;
    uint32_t generation = 0;
  };
  absl::StatusOr<Held> HandleOf(const std::string &name) {
    return fuse_->Serve([&]() -> absl::StatusOr<Held> {
      ASSIGN_OR_RETURN(ExportedHandle handle,
                       ExportedHandle::Of(fuse_->In(name)));
      if (handle.type() != kFileidIno64Gen || handle.bytes() != kHandleBytes) {
        return InternalErrorBuilder()
               << "a handle that is not FILEID_INO64_GEN";
      }
      uint64_t node = (handle.Field(kNodeHighAt, kWord) << kLowBits) |
                      handle.Field(kNodeLowAt, kWord);
      return Held{.handle = handle,
                  .node = node,
                  .generation = static_cast<uint32_t>(
                      handle.Field(kGenerationAt, kWord))};
    });
  }

  // The kernel forgets what it holds of the tree, and the server has read
  // the FORGETs.
  void Forget() {
    ASSERT_THAT(fuse_->Serve(DropDentriesAndInodes, /*read_after=*/true),
                IsOk());
  }

  // open_by_handle_at(2) of `handle` (a path descriptor, which opens
  // nothing at the server), the errno or 0.
  int OpenErrno(const ExportedHandle &handle) {
    size_t mark = fuse_->LogSize();
    int error = OpenErrnoOnly(handle);
    last_requests_ = NodeRequests(fuse_->Decoded(mark));
    return error;
  }

  int OpenErrnoOnly(const ExportedHandle &handle) {
    absl::StatusOr<FileDescriptor> opened =
        fuse_->Serve([&]() -> absl::StatusOr<FileDescriptor> {
          return BackingOpenByHandleAt(mount_, handle.get(), O_PATH);
        });
    return StatusToErrno(opened.status());
  }

  // The mount's root, opened once at the start (opening it sends OPENDIR,
  // and open_by_handle_at wants a descriptor to name the mount).
  FileDescriptor mount_;
  absl_nullable std::unique_ptr<RawFuse> fuse_;
  std::vector<std::string> last_requests_;
};

// A mount as dcfs makes its own.
class FuseHandlesTest : public FuseHandlesTestBase {
 protected:
  RawFuse::Options MountOptions() const override {
    return {.export_support = true, .dcfs_policy = true};
  }
};

// A mount that is offered nothing but the export, and whose attributes expire.
class PlainFuseHandlesTest : public FuseHandlesTestBase {
 protected:
  RawFuse::Options MountOptions() const override {
    return {.export_support = true};
  }
};

// A mount as dcfs makes its own, of names that may not be kept.
class ExpiringFuseHandlesTest : public FuseHandlesTestBase {
 protected:
  RawFuse::Options MountOptions() const override {
    return {
        .export_support = true, .dcfs_policy = true, .entries_expire = true};
  }
};

// The same, of directories whose access the kernel checks, as dcfs has it do.
class SearchedFuseHandlesTest : public FuseHandlesTestBase {
 protected:
  static constexpr uid_t kOwner = 1000;
  static constexpr gid_t kGroup = 2000;
  RawFuse::Options MountOptions() const override {
    return {.export_support = true,
            .dcfs_policy = true,
            .entries_expire = true,
            .posix_acl = true,
            .default_permissions = true};
  }
};

// T3. A node id replied with generation 2^32 + 5 has 5 in its handle: the
// kernel keeps 32 bits (fuse_iget takes an int), and a lookup that replies the
// same 2^32 + 5, or 5, is the same inode, not a stale one.
TEST_F(FuseHandlesTest, TheGenerationInTheHandleIsTheLow32BitsOfTheReply) {
  fuse_->ReuseNode(kFile, kHighGeneration, "h");
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("h"));
  EXPECT_EQ(held.node, kFile);
  EXPECT_EQ(held.generation, kLowGeneration);

  ASSERT_OK_AND_ASSIGN(FileDescriptor path, fuse_->Serve([&] {
    return BackingOpenat(DirFd::Cwd(), fuse_->In("h"), O_PATH);
  }));
  // A name the kernel has not seen leads to the node again, now with 5: the
  // lookup (the stat of "h" would send none, its entry lives for ever) is
  // the reply the kernel compares with the inode it holds.
  fuse_->ReuseNode(kFile, kLowGeneration, "i");
  size_t mark = fuse_->LogSize();
  ASSERT_THAT(
      fuse_->Serve([&] { return BackingFstatat(DirFd::Cwd(), fuse_->In("i")); })
          .status(),
      IsOk());
  EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
              testing::Contains(Request(FUSE_LOOKUP, kRoot, "i")));
  absl::Status stat_held =
      fuse_->Serve([&] { return BackingFstat(path).status(); });
  EXPECT_THAT(stat_held, IsOk()) << "the inode of 2^32 + 5 is the inode of 5";
}

// T3. The kernel asks LOOKUP "." of a node it forgot, and its answers: the
// node itself is the inode (the handle opens), the same node with another
// generation is ESTALE, another node id is ESTALE too, and nothing is ESTALE.
TEST_F(FuseHandlesTest, TheAnswersToLookupOfDotDecideTheErrorOfTheHandle) {
  fuse_->ReuseNode(kFile, kHighGeneration, "h");
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("h"));
  Forget();
  EXPECT_EQ(OpenErrno(held.handle), 0);
  // After each open the kernel keeps the inode of a reply it refused (the
  // generation or the node id was not the handle's): forget it too. Each
  // refusal is one LOOKUP of "." of the node and no other request (forgets
  // are not counted).
  std::vector<std::string> one_lookup = {Request(FUSE_LOOKUP, kFile, ".")};
  Forget();
  fuse_->AnswerDotWith(kFile, RawFuse::DotAnswer::kAnotherGeneration);
  EXPECT_EQ(OpenErrno(held.handle), ESTALE);
  EXPECT_EQ(last_requests_, one_lookup);
  Forget();
  fuse_->AnswerDotWith(kFile, RawFuse::DotAnswer::kAnotherNode);
  EXPECT_EQ(OpenErrno(held.handle), ESTALE);
  EXPECT_EQ(last_requests_, one_lookup);
  Forget();
  fuse_->AnswerDotWith(kFile, RawFuse::DotAnswer::kNotFound);
  EXPECT_EQ(OpenErrno(held.handle), ESTALE);
  EXPECT_EQ(last_requests_, one_lookup);
}

// T4. After the inode is forgotten, open_by_handle_at of a file sends LOOKUP
// "." of its node id and nothing else.
TEST_F(FuseHandlesTest, AForgottenFileIsOneLookupOfDot) {
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("f"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
              testing::ElementsAre(Request(FUSE_LOOKUP, kFile, ".")));
}

// T4. For a directory: LOOKUP "." and ".." of it, then what connects it to
// the root: the kernel finds its name by reading the parent
// (fs/exportfs/expfs.c:reconnect_path, exportfs_get_name). On a mount as
// dcfs makes its own (READDIRPLUS offered, nothing expires) that is OPENDIR,
// READDIRPLUS and RELEASEDIR of the parent, when the parent fits in one reply:
// the entries of the listing are the dentries, and there is no GETATTR of the
// directory and no LOOKUP of its name. (The attributes of a reply of timeout 0
// bring a GETATTR; a larger parent is the next test.)
TEST_F(FuseHandlesTest, AForgottenDirectoryIsReconnectedToTheRoot) {
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
              testing::ElementsAre(Request(FUSE_LOOKUP, kDir, "."),
                                   Request(FUSE_LOOKUP, kDir, ".."),
                                   Request(FUSE_OPENDIR, kRoot),
                                   Request(FUSE_READDIRPLUS, kRoot),
                                   Request(FUSE_RELEASEDIR, kRoot)));
}

// A parent of more than one reply, and the directory not in the first: the
// first page is READDIRPLUS and the next ones are READDIR (READDIRPLUS_AUTO
// uses it again only after a lookup of a name it does not know), get_name stops
// as soon as it finds the entry, and the kernel then asks LOOKUP of its name
// in the parent. So step 4 answers READDIR of a parent with the names, each
// with the inode number that its attributes report (a READDIR entry carries an
// inode number, not a node id, and the kernel compares it with the directory's
// own st_ino, filldir_one: another number can end the open in ESTALE); the node
// id comes from the LOOKUP that follows. The raw daemon uses one number for
// both, which hides the difference here.
TEST_F(FuseHandlesTest, AForgottenDirectoryInALargeParentIsReadPageByPage) {
  // More than the kernel's buffer for one listing reply.
  constexpr int kFilesBeforeIt = 2000;
  fuse_->AddFiles(kRoot, kFilesBeforeIt, "a");
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  std::vector<std::string> seen = NodeRequests(fuse_->Decoded(mark));
  EXPECT_THAT(seen, testing::Contains(Request(FUSE_READDIRPLUS, kRoot)));
  EXPECT_THAT(seen, testing::Contains(Request(FUSE_READDIR, kRoot)));
  EXPECT_THAT(seen, testing::Contains(Request(FUSE_LOOKUP, kRoot, "d")));
  EXPECT_THAT(seen, testing::Contains(Request(FUSE_RELEASEDIR, kRoot)));
}

// The OPENDIR of a parent that get_name reads has flags 0 (fs/exportfs/expfs.c:
// get_name opens it with dentry_open, O_RDONLY), and that of a 64-bit program
// never: openat and open_by_handle_at add O_LARGEFILE (fs/open.c:
// force_o_largefile; so does openat2, read there and not run here). By this
// dcfs tells the walk that connects a
// directory below a name of mountpoints= from a program that lists the name
// (DirCacheFS::Opendir). It is no promise of the kernel's developers. If the
// first half changes, such a handle is ESTALE; if the second does, a program
// sees what the native mount shows. (Linux 6.12.122, 6.18.68 and 7.3.9.)
TEST_F(FuseHandlesTest, OnlyTheExportCodesOpenOfADirectoryHasNoFlags) {
  auto flags_of = [&](size_t mark) {
    std::vector<uint32_t> flags;
    for (const DecodedRequest &request : fuse_->Decoded(mark)) {
      if (const auto *open = std::get_if<OpendirRequest>(&request.body)) {
        flags.push_back(open->flags);
      }
    }
    return flags;
  };
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  EXPECT_THAT(flags_of(mark), testing::ElementsAre(0));

  mark = fuse_->LogSize();
  absl::Status opened = fuse_->Serve([&]() -> absl::Status {
    std::string dir = fuse_->In("d");
    // As plainly as a program can.
    RETURN_IF_ERROR(BackingOpenat(DirFd::Cwd(), dir, O_RDONLY).status());
    RETURN_IF_ERROR(
        BackingOpenByHandleAt(mount_, held.handle.get(), O_RDONLY).status());
    return ListDirectory(dir).status();
  });
  ASSERT_THAT(opened, IsOk());
  std::vector<uint32_t> flags = flags_of(mark);
  EXPECT_THAT(flags, testing::SizeIs(3));
  EXPECT_THAT(flags, testing::Each(testing::Ne(0)));
}

// A path walk goes through ".." in the dentries, and asks nothing: a LOOKUP of
// ".." is always the export code's (fs/namei.c:handle_dots).
TEST_F(FuseHandlesTest, APathWalkThroughDotDotAsksNoLookupOfIt) {
  size_t mark = fuse_->LogSize();
  absl::Status walked = fuse_->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingFstatat(DirFd::Cwd(), fuse_->In("d/../f")).status());
    ASSIGN_OR_RETURN(FileDescriptor dir,
                     BackingOpenat(DirFd::Cwd(), fuse_->In("d"), O_PATH));
    return BackingOpenat(dir, "..", O_RDONLY).status();
  });
  ASSERT_THAT(walked, IsOk());
  EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
              testing::Each(testing::Not(testing::EndsWith(" name .."))));
}

// The lookup that ends the walk comes from the thread that read the listing,
// and once the listing is closed (get_name's __fput_sync): the open file is no
// more, and only the thread tells the lookup from a program's. In 6.12.122,
// 6.18.68 and 7.3.9.
TEST_F(ExpiringFuseHandlesTest, TheWalksThreadLooksTheNameUpAfterItsListing) {
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  std::vector<DecodedRequest> all = fuse_->Decoded(mark);
  EXPECT_THAT(
      NodeRequests(all),
      testing::ElementsAre(
          Request(FUSE_LOOKUP, kDir, "."), Request(FUSE_LOOKUP, kDir, ".."),
          Request(FUSE_OPENDIR, kRoot), Request(FUSE_READDIRPLUS, kRoot),
          Request(FUSE_RELEASEDIR, kRoot), Request(FUSE_LOOKUP, kRoot, "d")));
  for (const DecodedRequest &request : all) {
    if (request.header.opcode == FUSE_LOOKUP ||
        request.header.opcode == FUSE_READDIRPLUS) {
      EXPECT_EQ(request.header.pid, fuse_->caller_thread())
          << request.header.opcode;
    }
  }
}

// Before it looks the name up the walk asks whether its thread may search the
// parent, and so for the parent's ACL, of one that the thread does not own and
// whose ACL the kernel does not have (fs/namei.c:lookup_one_common,
// fs/namei.c:acl_permission_check). In 6.12.122, 6.18.68 and 7.3.9.
TEST_F(SearchedFuseHandlesTest, AWalkAsksForItsParentsAclBeforeTheName) {
  fuse_->SetAccess(kRoot, kOwner, kOwner, kDirMode);
  fuse_->InvalidateDuringGetxattr();  // Which keeps no ACL.
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  EXPECT_THAT(
      NodeRequests(fuse_->Decoded(mark)),
      testing::ContainerEq(std::vector<std::string>{
          Request(FUSE_LOOKUP, kDir, "."), Request(FUSE_LOOKUP, kDir, ".."),
          Request(FUSE_OPENDIR, kRoot), Request(FUSE_READDIRPLUS, kRoot),
          Request(FUSE_RELEASEDIR, kRoot), Request(FUSE_GETXATTR, kRoot),
          Request(FUSE_LOOKUP, kRoot, "d")}));
}

// With default_permissions the kernel decides who may search a directory by
// the owner, group, mode and ACL that the server gives, with all the groups of
// who asks: a name in it is not even asked for by one who may not.
TEST_F(SearchedFuseHandlesTest, TheServersModeAndAclDecideWhoSearches) {
  constexpr mode_t kGroupSearches = 0750;
  Identity stranger = {.uid = kOwner, .gid = kOwner, .groups = {}};
  Identity member = {.uid = kOwner, .gid = kOwner, .groups = {kGroup}};
  fuse_->AddFiles(kDir, 1, "x");
  auto look = [&](const Identity &as) {
    return StatusToErrno(fuse_->Serve([&] {
      return InChild(
                 [&]() -> absl::StatusOr<std::string> {
                   RETURN_IF_ERROR(
                       BackingFstatat(DirFd::Cwd(), fuse_->In("d/x000"))
                           .status());
                   return "";
                 },
                 as)
          .status();
    }));
  };
  fuse_->SetAccess(kDir, 0, kGroup, kGroupSearches);
  EXPECT_EQ(look(stranger), EACCES);
  EXPECT_EQ(look(member), 0);
  // The kernel keeps an ACL with the inode, "none" too.
  ASSERT_THAT(fuse_->Serve(DropDentriesAndInodes), IsOk());
  fuse_->SetAccess(kDir, 0, 0, kGroupSearches, SearchedBy(kOwner));
  EXPECT_EQ(look(stranger), 0);
  EXPECT_EQ(look({.uid = kGroup, .gid = kGroup, .groups = {}}), EACCES);
  // Of a mode that gives the group nothing it asks for no ACL: the same one
  // gets in as one of the others.
  constexpr mode_t kOthersSearch = 0701;
  ASSERT_THAT(fuse_->Serve(DropDentriesAndInodes), IsOk());
  fuse_->SetAccess(kDir, 0, 0, kOthersSearch, SearchedBy(kOwner));
  EXPECT_EQ(look({.uid = kGroup, .gid = kGroup, .groups = {}}), 0);
}

// The walk leaves its name in the dentries; with an entry timeout of 0 each
// later path walk asks the server for it again, and gets what that then says.
TEST_F(ExpiringFuseHandlesTest, ANameThatAWalkLeftIsAskedForAgain) {
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  ASSERT_OK_AND_ASSIGN(FileDescriptor open, fuse_->Serve([&] {
    return BackingOpenByHandleAt(mount_, held.handle.get(), O_PATH);
  }));
  for (int i = 0; i < 2; ++i) {
    size_t mark = fuse_->LogSize();
    ASSERT_THAT(fuse_
                    ->Serve([&] {
                      return BackingFstatat(DirFd::Cwd(), fuse_->In("d"));
                    })
                    .status(),
                IsOk());
    EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
                testing::ElementsAre(Request(FUSE_LOOKUP, kRoot, "d")));
  }
}

// A rename moves a dentry with the timeout it has (fs/dcache.c:d_move), and its
// reply has none to set: a name kept for good is kept so in its new place.
TEST_F(FuseHandlesTest, ARenamedNameKeepsItsTimeout) {
  size_t mark = 0;
  absl::Status moved = fuse_->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingFstatat(DirFd::Cwd(), fuse_->In("f")).status());
    RETURN_IF_ERROR(BackingFstatat(DirFd::Cwd(), fuse_->In("d")).status());
    return BackingRenameat2(DirFd::Cwd(), fuse_->In("f"), DirFd::Cwd(),
                            fuse_->In("d/f"), 0);
  });
  ASSERT_THAT(moved, IsOk());
  mark = fuse_->LogSize();
  ASSERT_THAT(fuse_
                  ->Serve([&] {
                    return BackingFstatat(DirFd::Cwd(), fuse_->In("d/f"));
                  })
                  .status(),
              IsOk());
  EXPECT_THAT(NodeRequests(fuse_->Decoded(mark)),
              testing::Each(testing::Not(testing::HasSubstr("name f"))));
}

// A file's handle that carries its directory's, as nfsd's on an export with
// subtree_check: the directory is listed for the file's name, with no LOOKUP of
// ".." before it if the directory is connected already (fs/exportfs/expfs.c:
// exportfs_decode_fh_raw). name_to_handle_at gives such a handle since 6.13;
// on 6.12 only nfsd does (names_below_nfs_test).
TEST_F(ExpiringFuseHandlesTest, AFilesHandleListsItsDirectory) {
  constexpr int kHandleConnectable = 0x002;  // AT_HANDLE_CONNECTABLE
  absl::StatusOr<ExportedHandle> handle =
      fuse_->Serve([&]() -> absl::StatusOr<ExportedHandle> {
        return ExportedHandle::Of(fuse_->In("f"), kHandleConnectable);
      });
  if (!handle.ok()) {
    ASSERT_EQ(StatusToErrno(handle.status()), EINVAL);
    GTEST_SKIP() << "this kernel gives no such handle";
  }
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(*handle), 0);
  std::vector<std::string> seen = NodeRequests(fuse_->Decoded(mark));
  EXPECT_THAT(seen, testing::IsSupersetOf({Request(FUSE_OPENDIR, kRoot),
                                           Request(FUSE_READDIRPLUS, kRoot)}));
  EXPECT_THAT(seen, testing::Each(testing::Not(testing::EndsWith(" name .."))));
}

// The same on a mount that is not offered READDIRPLUS and whose attributes
// expire at once: the parent is read with READDIR, and the kernel then asks
// for the directory's attributes and for its name in the parent.
TEST_F(PlainFuseHandlesTest, AForgottenDirectoryIsReconnectedToTheRoot) {
  ASSERT_OK_AND_ASSIGN(Held held, HandleOf("d"));
  Forget();
  size_t mark = fuse_->LogSize();
  ASSERT_EQ(OpenErrno(held.handle), 0);
  std::vector<std::string> seen = NodeRequests(fuse_->Decoded(mark));
  // The release of the listing and the lookup of the name come in either
  // order; nothing rests on it.
  constexpr size_t kInOrder = 5;
  ASSERT_EQ(seen.size(), kInOrder + 2);
  EXPECT_THAT(std::vector<std::string>(seen.begin(), seen.begin() + kInOrder),
              testing::ElementsAre(
                  Request(FUSE_LOOKUP, kDir, "."),
                  Request(FUSE_LOOKUP, kDir, ".."), Request(FUSE_GETATTR, kDir),
                  Request(FUSE_OPENDIR, kRoot), Request(FUSE_READDIR, kRoot)));
  EXPECT_THAT(std::vector<std::string>(seen.begin() + kInOrder, seen.end()),
              testing::UnorderedElementsAre(Request(FUSE_RELEASEDIR, kRoot),
                                            Request(FUSE_LOOKUP, kRoot, "d")));
}

// The kernel answers a getxattr of an ACL from the inode, with no look at the
// attributes' timeout (fs/posix_acl.c:__get_acl). An invalidation of the
// attributes while the GETXATTR is served, which forgets the inode's ACLs
// (fs/fuse/inode.c:fuse_reverse_inval_inode), keeps the answer from being kept:
// what may change on the backing unseen is then asked for again (Linux
// 6.12.122, 6.18.68 and 7.3.9).
TEST(FuseAclTest, AnAclIsKeptUnlessInvalidatedWhileItIsRead) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("acl_kept", {.posix_acl = true}));
  auto requests_of_two_reads = [&](std::string_view name) {
    size_t mark = fuse->LogSize();
    for (int i = 0; i < 2; ++i) {
      absl::Status got = fuse->Serve([&] {
        char buffer[1];
        return BackingGetxattr(fuse->In(name), "system.posix_acl_access",
                               buffer, sizeof(buffer))
            .status();
      });
      EXPECT_EQ(StatusToErrno(got), ENODATA) << got;
    }
    std::vector<DecodedRequest> all = fuse->Decoded(mark);
    return absl::c_count_if(all, [](const DecodedRequest &request) {
      return std::holds_alternative<GetxattrRequest>(request.body);
    });
  };
  EXPECT_EQ(requests_of_two_reads("f"), 1);
  fuse->InvalidateDuringGetxattr();
  EXPECT_EQ(requests_of_two_reads("g"), 2);
}

// The root's ACL is never kept, though its attributes are: the root's inode is
// made before the reply to INIT says that the daemon supports ACLs, and is
// marked for ever (fs/fuse/inode.c:fuse_init_inode, fs/posix_acl.c:
// __forget_cached_acl; Linux 6.12.122, 6.18.68 and 7.3.9). What that costs is
// row F3213.
TEST(FuseAclTest, TheAclOfTheRootIsNeverKept) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> fuse,
      RawFuse::Mount("root_acl", {.posix_acl = true, .getattr_lasts = true}));
  auto requests_of_two_reads = [&](std::string_view name) {
    size_t mark = fuse->LogSize();
    for (int i = 0; i < 2; ++i) {
      absl::Status got = fuse->Serve([&] {
        char buffer[1];
        return BackingGetxattr(fuse->In(name), "system.posix_acl_access",
                               buffer, sizeof(buffer))
            .status();
      });
      EXPECT_EQ(StatusToErrno(got), ENODATA) << got;
    }
    return absl::c_count_if(
        fuse->Decoded(mark), [](const DecodedRequest &request) {
          return std::holds_alternative<GetxattrRequest>(request.body);
        });
  };
  EXPECT_EQ(requests_of_two_reads("f"), 1);
  EXPECT_EQ(requests_of_two_reads("."), 2);
}

}  // namespace
}  // namespace dcfs
