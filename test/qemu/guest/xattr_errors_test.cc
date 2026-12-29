// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An xattr call that fails gives the same error through dcfs as on the backing
// filesystem (row F70): of a name that the filesystem has no handler for, of a
// bare prefix, of an ACL where the mount has none, and of a name that the
// object merely lacks. fs/xattr.c:xattr_resolve_name (Linux v6.18) decides the
// first two, from memory.
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;

constexpr std::string_view kMnt = "/mnt";

// A filesystem to serve, mounted with `options`.
struct Source {
  std::string name;  // of the test case
  std::string device;
  std::string type;
  std::string options = {};
  bool acls = true;

  friend void PrintTo(const Source &source, std::ostream *absl_nonnull out) {
    *out << source.name;
  }
};

// The names asked for: some that no filesystem has a handler for, some that
// one of them alone has, the bare prefixes, and some that nothing has set.
constexpr auto kNames = std::to_array<std::string_view>(
    {"foo.bar", "foo", "foo.", "system.nonsense", "system.",
     "btrfs.compression", "btrfs.nonsense", "btrfs.", "gnu.translator", "gnu.",
     "user.none", "user.", "trusted.none", "trusted.", "security.none",
     "security.capability", "security.", "system.posix_acl_access",
     "system.posix_acl_default"});

using XattrCall =
    absl::FunctionRef<absl::Status(const std::string &, std::string_view)>;

class XattrErrorsTest : public ::testing::TestWithParam<Source> {
 protected:
  // Two trees with the same objects: one asked natively, one through dcfs.
  void SetUp() override {
    const Source &source = GetParam();
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(BackingMount(source.device.c_str(), source_,
                             source.type.c_str(), 0, source.options.c_str()),
                IsOk());
    mounted_ = true;
    // A test finds none of the objects that the one before it left.
    static int tests = 0;
    std::string tree = absl::StrCat("t", ++tests);
    native_ = absl::StrCat(source_, "/", tree, ".native");
    backing_ = absl::StrCat(source_, "/", tree, ".served");
    served_ = absl::StrCat(kMnt, "/", tree, ".served");
    cache_db_ = absl::StrCat("/cache/", tree, ".db");
    for (const std::string &root : {native_, backing_}) {
      ASSERT_THAT(Mkdir(root), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(root, "/f")), IsOk());
      ASSERT_THAT(Mkdir(absl::StrCat(root, "/d")), IsOk());
      ASSERT_THAT(BackingSymlinkat("f", DirFd::kCwd, absl::StrCat(root, "/l")),
                  IsOk());
    }
    ASSERT_OK_AND_ASSIGN(dcfs_, StartDcfsMount({.source = source_,
                                                .mountpoint = std::string(kMnt),
                                                .cache_db = cache_db_}));
  }

  void TearDown() override {
    if (dcfs_ != nullptr) EXPECT_THAT(dcfs_->Unmount(), IsOk());
    if (mounted_) EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, source_, AT_REMOVEDIR), IsOk());
  }

  absl::Status RestartDcfs() {
    RETURN_IF_ERROR(dcfs_->Unmount());
    dcfs_.reset();
    ASSIGN_OR_RETURN(dcfs_, StartDcfsMount({.source = source_,
                                            .mountpoint = std::string(kMnt),
                                            .cache_db = cache_db_}));
    return absl::OkStatus();
  }

  // Where `call` of an object and a name gives one error natively and another
  // through dcfs, one line each. `call` is given a path of the object itself, a
  // symlink's too.
  std::vector<std::string> Differences(XattrCall call) const {
    std::vector<std::string> differences;
    for (std::string_view object : {"f", "d", "l"}) {
      for (std::string_view name : kNames) {
        std::string native = Outcome(native_, object, name, call);
        std::string served = Outcome(served_, object, name, call);
        if (native == served) continue;
        differences.push_back(absl::StrCat(object, " ", name, ": ", native,
                                           " natively, ", served,
                                           " through dcfs"));
      }
    }
    return differences;
  }

  static std::string Outcome(std::string_view root, std::string_view object,
                             std::string_view name, XattrCall call) {
    absl::StatusOr<FileDescriptor> fd = BackingOpenat(
        DirFd::kCwd, absl::StrCat(root, "/", object), O_PATH | O_NOFOLLOW);
    int error =
        StatusToErrno(fd.ok() ? call(ProcFdPath(*fd), name) : fd.status());
    return error == 0 ? "ok" : ErrnoToErrorName(error);
  }

  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string native_;
  std::string backing_;
  std::string served_;
  std::string cache_db_;
  bool mounted_ = false;
  std::unique_ptr<DaemonMount> absl_nullable dcfs_;
};

std::string StatusOutcome(const absl::Status &status) {
  return status.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(status));
}

std::vector<uint8_t> Bytes(std::string_view text) {
  return {text.begin(), text.end()};
}

std::vector<uint8_t> PatternBytes(size_t file_idx, size_t attr_idx,
                                  size_t len) {
  constexpr size_t kFileStride = 31;
  constexpr size_t kAttrStride = 17;
  constexpr size_t kByteMask = 0xff;
  std::vector<uint8_t> out(len);
  for (size_t i = 0; i < len; ++i) {
    out[i] = static_cast<uint8_t>(
        ((file_idx * kFileStride) + (attr_idx * kAttrStride) + i) & kByteMask);
  }
  return out;
}

absl::StatusOr<std::vector<uint8_t>> ReadFullXattr(std::string_view path,
                                                   std::string_view name) {
  ASSIGN_OR_RETURN(size_t len, BackingGetxattr(path, name, nullptr, 0));
  std::vector<uint8_t> buf(len);
  if (len == 0) return buf;
  ASSIGN_OR_RETURN(size_t got, BackingGetxattr(path, name, buf.data(), len));
  buf.resize(got);
  return buf;
}

absl::StatusOr<std::vector<uint8_t>> ReadFullXattrFd(const FileDescriptor &fd,
                                                     std::string_view name) {
  ASSIGN_OR_RETURN(size_t len, BackingFgetxattr(fd, name, nullptr, 0));
  std::vector<uint8_t> buf(len);
  if (len == 0) return buf;
  ASSIGN_OR_RETURN(size_t got, BackingFgetxattr(fd, name, buf.data(), len));
  buf.resize(got);
  return buf;
}

std::vector<std::string> SplitAndSortNames(std::string_view raw) {
  std::vector<std::string> names = absl::StrSplit(raw, '\0', absl::SkipEmpty());
  std::ranges::sort(names);
  return names;
}

absl::StatusOr<std::vector<std::string>> ListAllXattrNames(
    std::string_view path) {
  ASSIGN_OR_RETURN(size_t len, BackingListxattr(path, nullptr, 0));
  std::string raw(len, '\0');
  if (len == 0) return std::vector<std::string>{};
  ASSIGN_OR_RETURN(size_t got, BackingListxattr(path, raw.data(), len));
  raw.resize(got);
  return SplitAndSortNames(raw);
}

absl::StatusOr<std::vector<std::string>> ListAllXattrNamesFd(
    const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(size_t len, BackingFlistxattr(fd, nullptr, 0));
  std::string raw(len, '\0');
  if (len == 0) return std::vector<std::string>{};
  ASSIGN_OR_RETURN(size_t got, BackingFlistxattr(fd, raw.data(), len));
  raw.resize(got);
  return SplitAndSortNames(raw);
}

// Wait for queued FUSE_RELEASE before drop_caches and queued FUSE_FORGET
// after it so subsequent lookups/reads hit the reconciled cache.
absl::Status DropCachesAndWait(std::string_view dir) {
  RETURN_IF_ERROR(syscalls::statfs(dir).status());
  RETURN_IF_ERROR(WriteFile("/proc/sys/vm/drop_caches", "3\n"));
  return syscalls::statfs(dir).status();
}

std::string XattrReadSummary(const absl::StatusOr<std::vector<uint8_t>> &got) {
  if (!got.ok()) return StatusOutcome(got.status());
  return {reinterpret_cast<const char *>(got->data()), got->size()};
}

constexpr size_t kScaleFiles = 8;
constexpr auto kScaleSizes = std::to_array<size_t>(
    {0, 17, 512, 1024, 4096, 16384, 32768, XATTR_SIZE_MAX});

// Verifies every file and xattr in `served_root` matches `native_root` and
// `accepted` (and that rejected names answer ENODATA on both).
void VerifyScaleStage(std::string_view stage, std::string_view native_root,
                      std::string_view served_root,
                      const std::vector<std::vector<bool>> &accepted) {
  for (size_t fi = 0; fi < kScaleFiles; ++fi) {
    std::string native_file = absl::StrCat(native_root, "/scale_", fi);
    std::string served_file = absl::StrCat(served_root, "/scale_", fi);
    SCOPED_TRACE(absl::StrCat(stage, " file ", fi));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native_names,
                         ListAllXattrNames(native_file));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> served_names,
                         ListAllXattrNames(served_file));
    EXPECT_EQ(served_names, native_names);
    for (size_t ai = 0; ai < kScaleSizes.size(); ++ai) {
      std::string name = absl::StrCat("user.k", ai);
      absl::StatusOr<std::vector<uint8_t>> native_val =
          ReadFullXattr(native_file, name);
      absl::StatusOr<std::vector<uint8_t>> served_val =
          ReadFullXattr(served_file, name);
      if (accepted[fi][ai]) {
        std::vector<uint8_t> want = PatternBytes(fi, ai, kScaleSizes[ai]);
        EXPECT_THAT(native_val, IsOkAndHolds(want))
            << stage << " file " << fi << " " << name;
        EXPECT_THAT(served_val, IsOkAndHolds(want))
            << stage << " file " << fi << " " << name;
      } else {
        EXPECT_EQ(StatusOutcome(native_val.status()), "ENODATA")
            << stage << " file " << fi << " " << name;
        EXPECT_EQ(StatusOutcome(served_val.status()), "ENODATA")
            << stage << " file " << fi << " " << name;
      }
    }
  }
}

absl::Status MakeMode000Pair(std::string_view root) {
  constexpr mode_t kNoPerms = 0000;
  std::string root_file = absl::StrCat(root, "/root000");
  std::string bob_file = absl::StrCat(root, "/bob000");
  for (const std::string &path : {root_file, bob_file}) {
    RETURN_IF_ERROR(WriteFile(path, "data\n"));
    RETURN_IF_ERROR(BackingSetxattr(path, "user.secret", Bytes("val"), 0));
    RETURN_IF_ERROR(BackingSetxattr(path, "trusted.secret", Bytes("tval"), 0));
  }
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, bob_file, kBobUid, kBobGid, 0));
  RETURN_IF_ERROR(syscalls::chmod(root_file, kNoPerms));
  return syscalls::chmod(bob_file, kNoPerms);
}

absl::StatusOr<std::vector<std::string>> ProbeMode000Tree(
    std::string_view root) {
  std::vector<std::string> out;
  for (std::string_view file : {"root000", "bob000"}) {
    std::string path = absl::StrCat(root, "/", file);
    for (std::string_view name :
         {"user.secret", "user.absent", "trusted.secret"}) {
      out.push_back(absl::StrCat(file, " get ", name, ": ",
                                 XattrReadSummary(ReadFullXattr(path, name))));
    }
    absl::StatusOr<std::vector<std::string>> names = ListAllXattrNames(path);
    out.push_back(absl::StrCat(file, " list: ",
                               names.ok() ? absl::StrJoin(*names, ",")
                                          : StatusOutcome(names.status())));
  }
  return out;
}

absl::StatusOr<std::vector<std::string>> RunTmpfileXattrs(
    std::string_view dir, std::string_view linked_name) {
  constexpr mode_t kFileMode = 0644;
  std::vector<std::string> out;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(dir, O_TMPFILE | O_RDWR, kFileMode));
  RETURN_IF_ERROR(BackingWrite(fd, "payload\n", 8).status());

  out.push_back(absl::StrCat(
      "set one: ",
      StatusOutcome(BackingFsetxattr(fd, "user.one", Bytes("alpha"), 0))));
  out.push_back(absl::StrCat(
      "set two: ",
      StatusOutcome(BackingFsetxattr(fd, "user.two", Bytes("beta"), 0))));
  out.push_back(absl::StrCat("create dup: ",
                             StatusOutcome(BackingFsetxattr(
                                 fd, "user.one", Bytes("dup"), XATTR_CREATE))));
  out.push_back(
      absl::StrCat("replace missing: ",
                   StatusOutcome(BackingFsetxattr(fd, "user.missing",
                                                  Bytes("x"), XATTR_REPLACE))));
  out.push_back(absl::StrCat(
      "unnamed one: ", XattrReadSummary(ReadFullXattrFd(fd, "user.one"))));
  out.push_back(absl::StrCat(
      "unnamed two: ", XattrReadSummary(ReadFullXattrFd(fd, "user.two"))));
  out.push_back(
      absl::StrCat("unnamed missing: ",
                   XattrReadSummary(ReadFullXattrFd(fd, "user.missing"))));
  ASSIGN_OR_RETURN(std::vector<std::string> unnamed_list,
                   ListAllXattrNamesFd(fd));
  out.push_back(
      absl::StrCat("unnamed list: ", absl::StrJoin(unnamed_list, ",")));

  out.push_back(absl::StrCat(
      "replace one: ", StatusOutcome(BackingFsetxattr(
                           fd, "user.one", Bytes("alpha2"), XATTR_REPLACE))));
  out.push_back(absl::StrCat(
      "remove two: ", StatusOutcome(BackingFremovexattr(fd, "user.two"))));
  ASSIGN_OR_RETURN(std::vector<std::string> after_rm_list,
                   ListAllXattrNamesFd(fd));
  out.push_back(
      absl::StrCat("after remove list: ", absl::StrJoin(after_rm_list, ",")));

  std::string linked_path = absl::StrCat(dir, "/", linked_name);
  out.push_back(absl::StrCat(
      "linkat: ",
      StatusOutcome(BackingLinkat(DirFd::kCwd, ProcFdPath(fd), DirFd::kCwd,
                                  linked_path, AT_SYMLINK_FOLLOW))));
  out.push_back(absl::StrCat(
      "linked fd one: ", XattrReadSummary(ReadFullXattrFd(fd, "user.one"))));
  out.push_back(
      absl::StrCat("linked path one: ",
                   XattrReadSummary(ReadFullXattr(linked_path, "user.one"))));
  out.push_back(
      absl::StrCat("linked path two: ",
                   XattrReadSummary(ReadFullXattr(linked_path, "user.two"))));
  ASSIGN_OR_RETURN(std::vector<std::string> linked_list,
                   ListAllXattrNames(linked_path));
  out.push_back(absl::StrCat("linked list: ", absl::StrJoin(linked_list, ",")));
  RETURN_IF_ERROR(fd.Close());

  // O_TMPFILE | O_EXCL: xattrs work while unnamed, linkat still fails ENOENT.
  ASSIGN_OR_RETURN(FileDescriptor excl,
                   syscalls::open(dir, O_TMPFILE | O_EXCL | O_RDWR, kFileMode));
  out.push_back(absl::StrCat(
      "excl set: ",
      StatusOutcome(BackingFsetxattr(excl, "user.excl", Bytes("secret"), 0))));
  out.push_back(absl::StrCat(
      "excl get: ", XattrReadSummary(ReadFullXattrFd(excl, "user.excl"))));
  ASSIGN_OR_RETURN(std::vector<std::string> excl_list,
                   ListAllXattrNamesFd(excl));
  out.push_back(absl::StrCat("excl list: ", absl::StrJoin(excl_list, ",")));
  out.push_back(absl::StrCat(
      "excl linkat: ", StatusOutcome(BackingLinkat(
                           DirFd::kCwd, ProcFdPath(excl), DirFd::kCwd,
                           absl::StrCat(dir, "/never"), AT_SYMLINK_FOLLOW))));
  RETURN_IF_ERROR(excl.Close());
  return out;
}

absl::Status Get(const std::string &path, std::string_view name) {
  return XattrOf(path, name).status();
}
absl::Status Set(const std::string &path, std::string_view name) {
  return BackingSetxattr(path, name, SearchedBy(kAliceUid), 0);
}
absl::Status Remove(const std::string &path, std::string_view name) {
  return BackingRemovexattr(path, name);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, AGetxattrFailsAsNatively) {
  // The native answers differ from each other.
  EXPECT_EQ(Outcome(native_, "f", "foo.bar", Get), "EOPNOTSUPP");
  EXPECT_EQ(Outcome(native_, "f", "trusted.", Get), "EINVAL");
  EXPECT_EQ(Outcome(native_, "f", "trusted.none", Get), "ENODATA");
  EXPECT_THAT(Differences(Get), IsEmpty());
  EXPECT_THAT(Differences(Get), IsEmpty()) << "once the cache knows";
}

// Where the mount has no ACLs, a change of one is EOPNOTSUPP natively before
// anything else. The kernel marks each FUSE mount as one with ACLs
// (fs/fuse/inode.c:fuse_fill_super_common, SB_POSIXACL), so there it first
// checks the object's type and owner (fs/posix_acl.c:set_posix_acl), and dcfs
// is not asked: docs/limitations.md. All else is the same.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ARemovexattrFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_default: EOPNOTSUPP natively, ok through dcfs"};
  }
  EXPECT_THAT(Differences(Remove), ElementsAreArray(decided_by_the_kernel));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ASetxattrFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_default: EOPNOTSUPP natively, EACCES through dcfs"};
  }
  EXPECT_THAT(Differences(Set), ElementsAreArray(decided_by_the_kernel));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, ASetxattrOfOneWhoIsNotTheOwnerFailsAsNatively) {
  std::vector<std::string> decided_by_the_kernel;
  if (!GetParam().acls) {
    decided_by_the_kernel = {
        "f system.posix_acl_access: EOPNOTSUPP natively, EPERM through dcfs",
        "f system.posix_acl_default: EOPNOTSUPP natively, EACCES through dcfs",
        "d system.posix_acl_access: EOPNOTSUPP natively, EPERM through dcfs",
        "d system.posix_acl_default: EOPNOTSUPP natively, EPERM through dcfs"};
  }
  Identity bob = {.uid = kBobUid, .gid = kBobGid, .groups = {}};
  EXPECT_THAT(InChild(
                  [&]() -> absl::StatusOr<std::string> {
                    return absl::StrJoin(Differences(Set), "\n");
                  },
                  bob),
              IsOkAndHolds(absl::StrJoin(decided_by_the_kernel, "\n")));
}

// Multi-file x multi-xattr scale up to 64 KiB (XATTR_SIZE_MAX), verified warm,
// after drop_caches and after a daemon restart against the native twin (row
// F4115 item 6; idea from OpenZFS cmd/xattrtest.c, rewritten from scratch).
// Size limits follow whatever each backing filesystem natively allows (ext4
// without ea_inode rejects values over ~4 KiB with ENOSPC; btrfs rejects values
// past its leaf size; xfs and tmpfs accept 64 KiB). No proof: tried
// tools/parser_proof/proof_only/harness_xattr_{whole,get_request}.cc and
// tools/sqlite_proof/proof_only/harness_fill_xattrs.cc (each bounds names and
// values to at most two short xattrs on one file and covers no restart).
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, MultiFileMultiXattrSurvivesDropCachesAndRestart) {
  std::vector<std::vector<bool>> accepted(
      kScaleFiles, std::vector<bool>(kScaleSizes.size(), false));
  size_t total_accepted = 0;
  for (size_t fi = 0; fi < kScaleFiles; ++fi) {
    std::string native_file = absl::StrCat(native_, "/scale_", fi);
    std::string served_file = absl::StrCat(served_, "/scale_", fi);
    ASSERT_THAT(WriteFile(native_file, "x"), IsOk());
    ASSERT_THAT(WriteFile(served_file, "x"), IsOk());
    for (size_t ai = 0; ai < kScaleSizes.size(); ++ai) {
      std::string name = absl::StrCat("user.k", ai);
      std::vector<uint8_t> val = PatternBytes(fi, ai, kScaleSizes[ai]);
      absl::Status native_st = BackingSetxattr(native_file, name, val, 0);
      absl::Status served_st = BackingSetxattr(served_file, name, val, 0);
      EXPECT_EQ(StatusToErrno(served_st), StatusToErrno(native_st))
          << "file " << fi << " " << name << " size " << kScaleSizes[ai];
      if (native_st.ok()) {
        accepted[fi][ai] = true;
        ++total_accepted;
      }
    }
  }
  ASSERT_GT(total_accepted, 0);
  if (GetParam().type == "xfs" || GetParam().type == "tmpfs") {
    EXPECT_TRUE(accepted[0].back()) << "expected 64 KiB xattr to succeed";
  }

  VerifyScaleStage("warm", native_, served_, accepted);
  ASSERT_THAT(DropCachesAndWait(served_), IsOk());
  VerifyScaleStage("drop_caches", native_, served_, accepted);
  ASSERT_THAT(RestartDcfs(), IsOk());
  VerifyScaleStage("restart", native_, served_, accepted);
  VerifyScaleStage("backing", native_, backing_, accepted);
}

// Non-root getxattr on a mode-000 file (root-owned and self-owned) must fail
// with EACCES as natively, both warm (after root populates dcfs's xattr cache)
// and after drop_caches, while root can still read it and listxattr matches
// natively (row F4115 item 6; idea from OpenZFS xattr_003_neg.ksh, rewritten
// from scratch; fs/xattr.c:xattr_permission calls inode_permission(MAY_READ)
// for user.* while vfs_listxattr does not, Linux v6.12 and v7.3-rc7). No
// proof: tried tools/kernel_proof/harness_xattr_calls.cc (leaves
// inode_permission abstract) and harness_xattr_get_request.cc (does not model
// the kernel's FUSE default_permissions check).
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, AGetxattrOnAMode000FileByNonRootFailsAsNatively) {
  ASSERT_THAT(MakeMode000Pair(native_), IsOk());
  ASSERT_THAT(MakeMode000Pair(served_), IsOk());

  // Root reads first, populating dcfs's xattr cache for both mode-000 files.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> root_native,
                       ProbeMode000Tree(native_));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> root_served,
                       ProbeMode000Tree(served_));
  EXPECT_EQ(root_served, root_native);
  EXPECT_THAT(
      root_native,
      ::testing::ElementsAre(
          "root000 get user.secret: val", "root000 get user.absent: ENODATA",
          "root000 get trusted.secret: tval",
          "root000 list: trusted.secret,user.secret",
          "bob000 get user.secret: val", "bob000 get user.absent: ENODATA",
          "bob000 get trusted.secret: tval",
          "bob000 list: trusted.secret,user.secret"));

  Identity bob = {.uid = kBobUid, .gid = kBobGid, .groups = {}};
  auto bob_probe = [&](std::string_view root) -> absl::StatusOr<std::string> {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(std::vector<std::string> lines,
                           ProbeMode000Tree(root));
          return absl::StrJoin(lines, "\n");
        },
        bob);
  };
  // btrfs lists trusted.* names to unprivileged callers
  // (fs/btrfs/xattr.c:btrfs_listxattr, Linux v6.12 and v7.3-rc7), whereas
  // ext4, xfs and tmpfs hide them without CAP_SYS_ADMIN; dcfs matches each.
  std::string_view bob_list =
      GetParam().type == "btrfs" ? "trusted.secret,user.secret" : "user.secret";
  std::string expected_bob = absl::StrCat(
      "root000 get user.secret: EACCES\n"
      "root000 get user.absent: EACCES\n"
      "root000 get trusted.secret: ENODATA\n"
      "root000 list: ",
      bob_list,
      "\n"
      "bob000 get user.secret: EACCES\n"
      "bob000 get user.absent: EACCES\n"
      "bob000 get trusted.secret: ENODATA\n"
      "bob000 list: ",
      bob_list);

  ASSERT_OK_AND_ASSIGN(std::string bob_native_warm, bob_probe(native_));
  ASSERT_OK_AND_ASSIGN(std::string bob_served_warm, bob_probe(served_));
  EXPECT_EQ(bob_served_warm, bob_native_warm);
  EXPECT_EQ(bob_native_warm, expected_bob);

  ASSERT_THAT(DropCachesAndWait(served_), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string bob_native_cold, bob_probe(native_));
  ASSERT_OK_AND_ASSIGN(std::string bob_served_cold, bob_probe(served_));
  EXPECT_EQ(bob_served_cold, bob_native_cold);
  EXPECT_EQ(bob_native_cold, expected_bob);
}

// Extended attributes set, replaced, read, listed and removed on an unnamed
// O_TMPFILE file (and on O_TMPFILE | O_EXCL), and persisted when the file is
// given a name via linkat, checked warm, after drop_caches and after a daemon
// restart against the native twin and the backing (row F4115 item 7; idea from
// OpenZFS tmpfile_001, rewritten from scratch). No proof: tried
// tools/parser_proof/proof_only/harness_tmpfile_row.cc (explicitly excludes
// objects with xattrs).
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(XattrErrorsTest, AnUnnamedTmpfileKeepsItsXattrsBeforeAndAfterLinkat) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native_steps,
                       RunTmpfileXattrs(native_, "linked_tmp"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> served_steps,
                       RunTmpfileXattrs(served_, "linked_tmp"));
  EXPECT_EQ(served_steps, native_steps);
  EXPECT_THAT(
      native_steps,
      ::testing::ElementsAre(
          "set one: ok", "set two: ok", "create dup: EEXIST",
          "replace missing: ENODATA", "unnamed one: alpha", "unnamed two: beta",
          "unnamed missing: ENODATA", "unnamed list: user.one,user.two",
          "replace one: ok", "remove two: ok", "after remove list: user.one",
          "linkat: ok", "linked fd one: alpha2", "linked path one: alpha2",
          "linked path two: ENODATA", "linked list: user.one", "excl set: ok",
          "excl get: secret", "excl list: user.excl", "excl linkat: ENOENT"));

  std::string native_linked = absl::StrCat(native_, "/linked_tmp");
  std::string served_linked = absl::StrCat(served_, "/linked_tmp");
  std::string backing_linked = absl::StrCat(backing_, "/linked_tmp");
  auto check_linked = [&](std::string_view stage, std::string_view path) {
    EXPECT_EQ(XattrReadSummary(ReadFullXattr(path, "user.one")), "alpha2")
        << stage;
    EXPECT_EQ(XattrReadSummary(ReadFullXattr(path, "user.two")), "ENODATA")
        << stage;
    EXPECT_THAT(ListAllXattrNames(path),
                IsOkAndHolds(::testing::ElementsAre("user.one")))
        << stage;
  };
  check_linked("native", native_linked);
  check_linked("warm", served_linked);
  ASSERT_THAT(DropCachesAndWait(served_), IsOk());
  check_linked("drop_caches", served_linked);
  ASSERT_THAT(RestartDcfs(), IsOk());
  check_linked("restart", served_linked);
  check_linked("backing", backing_linked);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Sources, XattrErrorsTest,
    ::testing::Values(
        Source{.name = "ext4", .device = "/dev/dcfs-scsi/sdc", .type = "ext4"},
        Source{.name = "xfs", .device = "/dev/dcfs-scsi/sdd", .type = "xfs"},
        Source{
            .name = "btrfs", .device = "/dev/dcfs-scsi/sde", .type = "btrfs"},
        Source{.name = "btrfs_noacl",
               .device = "/dev/dcfs-scsi/sde",
               .type = "btrfs",
               .options = "noacl",
               .acls = false},
        Source{.name = "tmpfs", .device = "tmpfs", .type = "tmpfs"}),
    [](const ::testing::TestParamInfo<Source> &source) {
      return source.param.name;
    });

}  // namespace
}  // namespace dcfs
