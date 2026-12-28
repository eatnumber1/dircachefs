// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An overlayfs with one layer on dcfs over the test disk, against the same
// overlayfs with that layer on the disk itself. overlayfs refuses a layer
// whose filesystem's stack depth leaves its own above
// FILESYSTEM_MAX_STACK_DEPTH, 2 (fs/overlayfs/super.c:ovl_get_lowerstack,
// include/linux/fs.h), and a FUSE filesystem's depth is the max_stack_depth
// it declared at INIT (fs/fuse/inode.c:process_init_reply; all Linux
// v7.3-rc7): dcfs over the disk declares the disk's depth, 0, so its own is 1
// and an overlayfs on it has depth 2.
//
// The overlayfs is mounted by root holding every capability, and used by root,
// by root without CAP_SYS_ADMIN and by alice: an append to a lower file (a
// copy-up) and a rename of a lower directory (redirect_dir), which each of
// them may make on the disk. overlayfs makes both with its mounter's
// credentials (fs/overlayfs/util.c:ovl_override_creds) and marks the upper
// with trusted.overlay.* xattrs; the names each upper object carries on the
// disk are compared too.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/mount.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// The xattr names of `path` as this process (root) lists them, or the
// errno.
std::string Names(std::string_view path) {
  // chosen: far more than the few trusted.overlay.* names an upper object
  // carries; a longer list fails with ERANGE, which the result then shows.
  constexpr size_t kListBytes = 4096;
  std::vector<char> list(kListBytes);
  absl::StatusOr<size_t> n = BackingListxattr(path, list.data(), list.size());
  if (!n.ok()) return Outcome(n.status());
  std::vector<std::string> names;
  for (std::string_view name : absl::StrSplit(std::string_view(list.data(), *n),
                                              '\0', absl::SkipEmpty())) {
    names.emplace_back(name);
  }
  return names.empty() ? "-" : absl::StrJoin(names, " ");
}

// The kernel log's lines from overlayfs, which says why it refuses a mount.
std::string OverlayfsLog() {
  absl::StatusOr<FileDescriptor> kmsg =
      syscalls::open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
  if (!kmsg.ok()) return Outcome(kmsg.status());
  std::vector<std::string> lines;
  // A /dev/kmsg read returns one record, formatted into a buffer of
  // PRINTK_MESSAGE_MAX bytes (struct printk_buffers' outbuf,
  // kernel/printk/internal.h, Linux v7.3-rc7), so none is longer.
  constexpr size_t kRecordBytes = 2048;
  std::vector<char> record(kRecordBytes);
  for (;;) {
    absl::StatusOr<size_t> n = BackingRead(*kmsg, record.data(), record.size());
    if (!n.ok() || *n == 0) break;
    std::string_view line(record.data(), *n);
    if (absl::StrContains(line, "overlayfs")) {
      lines.emplace_back(line.substr(line.find(';') + 1));
    }
  }
  return absl::StrJoin(lines, " | ");
}

// `fn` in a child as `uid` holding `caps` effective and permitted (the saved
// uid stays 0, as caller_capabilities_test's InChildHolding).
absl::StatusOr<std::string> AsHolding(
    uid_t uid, std::span<const int> caps,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  return InChild([&]() -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(syscalls::setresgid(uid, uid, uid));
    RETURN_IF_ERROR(syscalls::setgroups(std::vector<gid_t>{uid}));
    RETURN_IF_ERROR(syscalls::setresuid(uid, uid, 0));
    syscalls::CapabilitySets sets;
    for (int cap : caps) {
      sets.effective.Add(cap);
      sets.permitted.Add(cap);
    }
    RETURN_IF_ERROR(syscalls::capset(sets));
    return fn();
  });
}

// Makes every directory from / down to `path` searchable by everyone, so
// that a user other than root reaches `path`.
absl::Status SearchableByAll(std::string_view path) {
  std::string prefix;
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    absl::StrAppend(&prefix, "/", part);
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(prefix));
    RETURN_IF_ERROR(syscalls::chmod(
        prefix, (st.st_mode & kModeBits) | S_IXUSR | S_IXGRP | S_IXOTH));
  }
  return absl::OkStatus();
}

// Where an overlayfs's layers go: the lower directory in `lower_base`, the
// upper and work directories in `upper_base`, which is the directory
// `upper_on_disk` on the test disk itself (the same directory when the
// upper is not on dcfs).
struct Layers {
  std::string lower_base;
  std::string upper_base;
  std::string upper_on_disk;
};

// The trusted.* xattrs a lower file is given when it is to carry some:
// one of no namespace of overlayfs's, one in it (trusted.overlay.*, its
// own, which a copy-up leaves behind: fs/overlayfs/copy_up.c:ovl_copy_xattr
// skips what fs/overlayfs/xattrs.c:ovl_is_private_xattr names), and one in
// it escaped (trusted.overlay.overlay.*, which is not private, so copied).
// None is one overlayfs reads on a lower object when it looks it up.
constexpr std::string_view kLowerXattrs[] = {"trusted.k", "trusted.overlay.k",
                                             "trusted.overlay.overlay.k"};

// An overlayfs of a fresh lower directory (a file `a` anyone may write, a
// directory `d` with a file) named `name`, laid out as `layers`, used by
// `uid` holding `caps`: an append to `a` (a copy-up) and a rename of `d` to
// `e`, what each returned, and the xattr names the upper's `a` and `e` carry
// on the test disk. If `lower_xattrs`, root gives the lower `a` the
// kLowerXattrs before the overlayfs is mounted (through dcfs when the lower
// is on it). A refused mount is the result `mount <errno>`.
absl::StatusOr<std::string> UseOverlay(std::string_view name,
                                       const Layers &layers, uid_t uid,
                                       std::span<const int> caps,
                                       bool lower_xattrs) {
  std::string lower = Path(layers.lower_base, absl::StrCat(name, "_lower"));
  std::string merged = Path(TestTmp(), absl::StrCat(name, "_merged"));
  std::string upper = Path(layers.upper_base, absl::StrCat(name, "_upper"));
  std::string work = Path(layers.upper_base, absl::StrCat(name, "_work"));
  for (const std::string &dir : {lower, merged, upper, work}) {
    RETURN_IF_ERROR(Mkdir(dir));
  }
  // The merged root takes the upper root's owner and mode
  // (fs/overlayfs/util.c:ovl_copyattr, Linux v7.3-rc7): writable by all, so
  // that every user may rename in it, as in the lower one.
  RETURN_IF_ERROR(syscalls::chmod(upper, 0777));
  RETURN_IF_ERROR(SearchableByAll(merged));
  RETURN_IF_ERROR(syscalls::chmod(lower, 0777));
  RETURN_IF_ERROR(WriteFile(Path(lower, "a"), "lower\n"));
  RETURN_IF_ERROR(syscalls::chmod(Path(lower, "a"), 0666));
  if (lower_xattrs) {
    constexpr uint8_t kValue[] = {'v'};
    for (std::string_view xattr : kLowerXattrs) {
      RETURN_IF_ERROR(BackingSetxattr(Path(lower, "a"), xattr, kValue, 0));
    }
  }
  RETURN_IF_ERROR(Mkdir(Path(lower, "d")));
  RETURN_IF_ERROR(syscalls::chmod(Path(lower, "d"), 0777));
  RETURN_IF_ERROR(WriteFile(Path(lower, "d/f"), "f\n"));
  std::string options = absl::StrCat("lowerdir=", lower, ",upperdir=", upper,
                                     ",workdir=", work, ",redirect_dir=on");
  absl::Status mounted =
      BackingMount("overlay", merged, "overlay", 0, options.c_str());
  if (!mounted.ok()) {
    absl::PrintF("MEASURE kernel: %s\n", OverlayfsLog());
    return absl::StrCat("mount ", Outcome(mounted));
  }
  ASSIGN_OR_RETURN(
      std::string used,
      AsHolding(uid, caps, [&]() -> absl::StatusOr<std::string> {
        std::string copyup = "ok";
        absl::StatusOr<FileDescriptor> fd =
            syscalls::open(Path(merged, "a"), O_WRONLY | O_APPEND);
        if (!fd.ok()) {
          copyup = Outcome(fd.status());
        } else {
          copyup = Outcome(BackingWrite(*fd, "x\n", 2).status());
        }
        std::string rename =
            Outcome(syscalls::rename(Path(merged, "d"), Path(merged, "e")));
        return absl::StrCat("copy-up ", copyup, ", rename ", rename);
      }));
  ASSIGN_OR_RETURN(std::string contents, ReadFileToString(Path(merged, "a")));
  RETURN_IF_ERROR(BackingUmount2(merged, 0));
  std::string upper_on_disk =
      Path(layers.upper_on_disk, absl::StrCat(name, "_upper"));
  return absl::StrCat(used, "; a: ", absl::CEscape(contents),
                      "; upper a: ", Names(Path(upper_on_disk, "a")),
                      "; upper e: ", Names(Path(upper_on_disk, "e")));
}

// The flags among A (FS_NOATIME_FL), d (FS_NODUMP_FL) and J
// (FS_JOURNAL_DATA_FL) that FS_IOC_GETFLAGS reads from `path` as this process:
// "flags=Ad", "flags=-" for none, or the errno.
std::string Flags(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  if (!fd.ok()) return Outcome(fd.status());
  int flags = 0;
  if (absl::Status got = BackingIoctl<FS_IOC_GETFLAGS>(*fd, &flags).status();
      !got.ok()) {
    return Outcome(got);
  }
  std::string letters;
  if ((flags & FS_NOATIME_FL) != 0) letters += 'A';
  if ((flags & FS_NODUMP_FL) != 0) letters += 'd';
  if ((flags & FS_JOURNAL_DATA_FL) != 0) letters += 'J';
  return absl::StrCat("flags=", letters.empty() ? "-" : letters);
}

// chattr +<flag> on `path`: FS_IOC_GETFLAGS, then FS_IOC_SETFLAGS with `flag`
// added.
absl::Status AddFlag(std::string_view path, int flag) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
  flags |= flag;
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

// An overlayfs named `name`, laid out as `layers`, of a fresh lower directory
// with alice's file `a` (mode 0644) to which root gave FS_NOATIME_FL, used by
// `uid` holding `caps`: an append to `a` (a copy-up), then chattr +d and
// chattr +j on it through the overlayfs, what each returned, and the flags
// (Flags) the upper's `a` carries on the test disk after each.
absl::StatusOr<std::string> SetFlagsThroughOverlay(std::string_view name,
                                                   const Layers &layers,
                                                   uid_t uid,
                                                   std::span<const int> caps) {
  std::string lower = Path(layers.lower_base, absl::StrCat(name, "_lower"));
  std::string merged = Path(TestTmp(), absl::StrCat(name, "_merged"));
  std::string upper = Path(layers.upper_base, absl::StrCat(name, "_upper"));
  std::string work = Path(layers.upper_base, absl::StrCat(name, "_work"));
  for (const std::string &dir : {lower, merged, upper, work}) {
    RETURN_IF_ERROR(Mkdir(dir));
  }
  RETURN_IF_ERROR(SearchableByAll(merged));
  std::string lower_a = Path(lower, "a");
  RETURN_IF_ERROR(WriteFile(lower_a, "lower\n"));
  RETURN_IF_ERROR(
      BackingFchownat(DirFd::kCwd, lower_a, kAliceUid, kAliceGid, 0));
  RETURN_IF_ERROR(syscalls::chmod(lower_a, 0644));
  RETURN_IF_ERROR(AddFlag(lower_a, FS_NOATIME_FL));
  std::string options =
      absl::StrCat("lowerdir=", lower, ",upperdir=", upper, ",workdir=", work);
  absl::Status mounted =
      BackingMount("overlay", merged, "overlay", 0, options.c_str());
  if (!mounted.ok()) {
    absl::PrintF("MEASURE kernel: %s\n", OverlayfsLog());
    return absl::StrCat("mount ", Outcome(mounted));
  }
  std::string upper_a =
      Path(Path(layers.upper_on_disk, absl::StrCat(name, "_upper")), "a");
  std::string merged_a = Path(merged, "a");
  // Each step runs in a child of its own, so that root reads the upper's
  // flags between them.
  std::vector<std::string> steps;
  ASSIGN_OR_RETURN(std::string copyup,
                   AsHolding(uid, caps, [&]() -> absl::StatusOr<std::string> {
                     absl::StatusOr<FileDescriptor> fd =
                         syscalls::open(merged_a, O_WRONLY | O_APPEND);
                     if (!fd.ok()) return Outcome(fd.status());
                     return Outcome(BackingWrite(*fd, "x\n", 2).status());
                   }));
  steps.push_back(absl::StrCat("copy-up ", copyup, " ", Flags(upper_a)));
  for (const auto &[letter, flag] :
       {std::pair('d', FS_NODUMP_FL), std::pair('j', FS_JOURNAL_DATA_FL)}) {
    ASSIGN_OR_RETURN(std::string set,
                     AsHolding(uid, caps, [&]() -> absl::StatusOr<std::string> {
                       return Outcome(AddFlag(merged_a, flag));
                     }));
    steps.push_back(absl::StrCat("chattr +", std::string(1, letter), " ", set,
                                 " ", Flags(upper_a)));
  }
  RETURN_IF_ERROR(BackingUmount2(merged, 0));
  return absl::StrJoin(steps, "; ");
}

// Every capability, as root holds them.
std::vector<int> AllCapabilities() {
  std::vector<int> caps;
  for (int cap = 0; cap <= CAP_LAST_CAP; ++cap) caps.push_back(cap);
  return caps;
}

class OverlayOverDcfsTest : public ::testing::Test {
 protected:
  // Each test's own directories, under one named for it.
  void SetUp() override {
    std::string dir = Path(
        TestTmp(),
        absl::StrReplaceAll(
            ::testing::UnitTest::GetInstance()->current_test_info()->name(),
            {{"/", "_"}}));
    ASSERT_THAT(Mkdir(dir), absl_testing::IsOk());
    source_ = Path(dir, "src");
    mnt_ = Path(dir, "mnt");
    native_ = Path(dir, "native");
    cache_db_ = Path(dir, "cache.db");
    ASSERT_THAT(Mkdir(source_), absl_testing::IsOk());
    ASSERT_THAT(Mkdir(mnt_), absl_testing::IsOk());
    ASSERT_THAT(Mkdir(native_), absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount({.source = source_,
                                                 .mountpoint = mnt_,
                                                 .cache_db = cache_db_}));
  }

  void TearDown() override {
    if (mount_ != nullptr) {
      EXPECT_THAT(mount_->Unmount(), absl_testing::IsOk());
    }
  }

  // Runs UseOverlay as root with the layer `on_dcfs` ("upper" or "lower") on
  // dcfs, and again with it on the disk, and expects the same results. With
  // `lower_xattrs` (UseOverlay's), it also expects that on the disk the
  // copy-up gave the upper `a` the lower one's kLowerXattrs that overlayfs
  // copies, and not the one it keeps for itself.
  void ExpectSameAsNative(std::string_view on_dcfs, bool lower_xattrs) {
    std::string prefix =
        absl::StrCat(lower_xattrs ? "xattrs_" : "", on_dcfs, "_");
    bool upper = on_dcfs == "upper";
    Layers natively{
        .lower_base = native_, .upper_base = native_, .upper_on_disk = native_};
    Layers through{.lower_base = upper ? native_ : mnt_,
                   .upper_base = upper ? mnt_ : native_,
                   .upper_on_disk = upper ? source_ : native_};
    std::vector<int> no_sys_admin;
    for (int cap : AllCapabilities()) {
      if (cap != CAP_SYS_ADMIN) no_sys_admin.push_back(cap);
    }
    struct User {
      std::string name;
      uid_t uid;
      std::vector<int> caps;
    };
    User users[] = {
        {.name = "root", .uid = 0, .caps = AllCapabilities()},
        {.name = "root_no_sys_admin", .uid = 0, .caps = no_sys_admin},
        {.name = "alice", .uid = kAliceUid, .caps = {}},
    };
    for (const User &user : users) {
      SCOPED_TRACE(user.name);
      ASSERT_OK_AND_ASSIGN(
          std::string native_result,
          UseOverlay(absl::StrCat(prefix, user.name, "_native"), natively,
                     user.uid, user.caps, lower_xattrs));
      ASSERT_OK_AND_ASSIGN(
          std::string dcfs_result,
          UseOverlay(absl::StrCat(prefix, user.name, "_dcfs"), through,
                     user.uid, user.caps, lower_xattrs));
      absl::PrintF("MEASURE %s %s native: %s\nMEASURE %s %s dcfs: %s\n",
                   on_dcfs, user.name, native_result, on_dcfs, user.name,
                   dcfs_result);
      // Each user's own copy-up and rename work on the disk, so the
      // comparison below covers both.
      EXPECT_THAT(native_result,
                  ::testing::StartsWith("copy-up ok, rename ok"));
      if (lower_xattrs) {
        using ::testing::AllOf;
        using ::testing::Contains;
        using ::testing::Not;
        EXPECT_THAT(
            UpperANames(native_result),
            AllOf(Contains("trusted.k"), Contains("trusted.overlay.overlay.k"),
                  Not(Contains("trusted.overlay.k"))))
            << native_result;
      }
      EXPECT_EQ(dcfs_result, native_result);
    }
  }

  // The names of the upper `a` in a UseOverlay result; none for a result
  // without them (a refused mount, "mount EPERM"), so the EXPECTs report it.
  static std::vector<std::string> UpperANames(std::string_view result) {
    constexpr std::string_view kMarker = "; upper a: ";
    size_t at = result.find(kMarker);
    if (at == std::string_view::npos) return {};
    std::string_view names = result.substr(at + kMarker.size());
    names = names.substr(0, names.find("; upper e: "));
    return absl::StrSplit(names, ' ');
  }

  std::string source_;
  std::string mnt_;
  std::string native_;
  std::string cache_db_;
  std::unique_ptr<DaemonMount> mount_;
};

struct OverlayLayer {
  std::string_view name;
  std::string_view on_dcfs;
  bool lower_xattrs;
};

class OverlayLayerOnDcfsTest
    : public OverlayOverDcfsTest,
      public testing::WithParamInterface<OverlayLayer> {};

// ALowerOnDcfsTrustedXattrIsCopiedUpAsOnTheDisk decides whether a LISTXATTR
// with uid 0 and the pid of a caller that may lack CAP_SYS_ADMIN needs handling
// of its own. A lower on dcfs gets one: a copy-up lists and copies the lower's
// xattrs with the mounter's credentials in the calling task
// (fs/overlayfs/copy_up.c:ovl_copy_up_flags, with_ovl_creds; ovl_copy_xattr,
// Linux v7.3-rc7). ext4 lists trusted.* names to the mounter, who holds it
// (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list), so the disk copies them
// for all three users. Rule 2 of the F1471 design would filter the listing by
// the calling thread's capabilities from /proc and leave trusted.k behind.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(OverlayLayerOnDcfsTest, GoesAsOnTheDisk) {
  ExpectSameAsNative(GetParam().on_dcfs, GetParam().lower_xattrs);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, OverlayLayerOnDcfsTest,
    testing::Values(
        OverlayLayer{"AnUpperOnDcfsGoesAsOnTheDisk", "upper", false},
        OverlayLayer{"ALowerOnDcfsGoesAsOnTheDisk", "lower", false},
        OverlayLayer{"ALowerOnDcfsTrustedXattrIsCopiedUpAsOnTheDisk", "lower",
                     true}),
    bedrock::CaseName());

// overlayfs sets an upper's flags with its mounter's credentials in the
// calling task, a copy-up's FS_NOATIME_FL (copy_up.c:ovl_copy_fileattr) and a
// chattr through it (inode.c:ovl_fileattr_set), so the backing's repeat of the
// ownership check passes alice's chattr +d at fsuid 0
// (fs/file_attr.c:vfs_fileattr_set), and chattr +j is refused: the mounter's
// credentials lack CAP_SYS_RESOURCE (super.c:ovl_fill_super_creds; all Linux
// v7.3-rc7). Through dcfs the same, for alice and for root without
// CAP_SYS_RESOURCE; root holding it is left out, as dcfs sees its own
// CAP_SYS_RESOURCE in /proc, not the mounter's (docs/design.md, "Caller
// credentials", rule 2).
TEST_F(OverlayOverDcfsTest, AnUpperOnDcfsTakesFileFlagsAsOnTheDisk) {
  Layers natively{
      .lower_base = native_, .upper_base = native_, .upper_on_disk = native_};
  Layers through{
      .lower_base = native_, .upper_base = mnt_, .upper_on_disk = source_};
  std::vector<int> no_sys_resource;
  for (int cap : AllCapabilities()) {
    if (cap != CAP_SYS_RESOURCE) no_sys_resource.push_back(cap);
  }
  struct User {
    std::string name;
    uid_t uid;
    std::vector<int> caps;
  };
  User users[] = {
      {.name = "root_no_sys_resource", .uid = 0, .caps = no_sys_resource},
      {.name = "alice", .uid = kAliceUid, .caps = {}},
  };
  for (const User &user : users) {
    SCOPED_TRACE(user.name);
    ASSERT_OK_AND_ASSIGN(
        std::string native_result,
        SetFlagsThroughOverlay(absl::StrCat("flags_", user.name, "_native"),
                               natively, user.uid, user.caps));
    ASSERT_OK_AND_ASSIGN(
        std::string dcfs_result,
        SetFlagsThroughOverlay(absl::StrCat("flags_", user.name, "_dcfs"),
                               through, user.uid, user.caps));
    absl::PrintF("MEASURE flags %s native: %s\nMEASURE flags %s dcfs: %s\n",
                 user.name, native_result, user.name, dcfs_result);
    EXPECT_EQ(native_result,
              "copy-up ok flags=A; chattr +d ok flags=Ad; "
              "chattr +j EPERM flags=Ad");
    EXPECT_EQ(dcfs_result, native_result);
  }
}

// What root holding `caps` gets from chown(path, -1, -1) of setuid files in an
// overlayfs `name`, laid out as `layers` and idmapped by `map` if that is
// given (UserNamespaceWithMap), and what each file then shows: root's "mine",
// alice's "hers", and hers that was copied up before, "hers-up" (a chown that
// copies up reaches the upper while the copy is open for writing). "hers-too"
// is appended to instead, a removal of setuid whose request says no more than
// that chown's. "beside" is alice's too, outside the overlayfs, in its upper's
// file system.
absl::StatusOr<std::string> ChownThroughOverlay(std::string_view name,
                                                const Layers &layers,
                                                std::span<const int> caps,
                                                std::string_view map = "") {
  std::string lower = Path(layers.lower_base, absl::StrCat(name, "_lower"));
  std::string merged = Path(TestTmp(), absl::StrCat(name, "_merged"));
  std::string upper = Path(layers.upper_base, absl::StrCat(name, "_upper"));
  std::string work = Path(layers.upper_base, absl::StrCat(name, "_work"));
  for (const std::string &dir : {lower, merged, upper, work}) {
    RETURN_IF_ERROR(Mkdir(dir));
  }
  for (auto [file, owner] :
       {std::pair<std::string_view, uid_t>("mine", 0),
        std::pair<std::string_view, uid_t>("hers", kAliceUid),
        std::pair<std::string_view, uid_t>("hers-too", kAliceUid),
        std::pair<std::string_view, uid_t>("hers-up", kAliceUid)}) {
    std::string path = Path(lower, file);
    RETURN_IF_ERROR(WriteFile(path, "lower\n"));
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, owner, owner, 0));
    RETURN_IF_ERROR(syscalls::chmod(path, 04755));
  }
  std::string options =
      absl::StrCat("lowerdir=", lower, ",upperdir=", upper, ",workdir=", work);
  RETURN_IF_ERROR(
      BackingMount("overlay", merged, "overlay", 0, options.c_str()));
  if (!map.empty()) {
    ASSIGN_OR_RETURN(FileDescriptor userns, UserNamespaceWithMap(map));
    ASSIGN_OR_RETURN(FileDescriptor tree,
                     syscalls::open_tree(DirFd::kCwd, merged, OPEN_TREE_CLONE));
    RETURN_IF_ERROR(BackingUmount2(merged, 0));
    if (absl::Status mapped = IdmapDetachedMount(tree, userns); !mapped.ok()) {
      return absl::StrCat("not idmapped: ", Outcome(mapped));
    }
    RETURN_IF_ERROR(syscalls::move_mount(tree, "", DirFd::kCwd, merged,
                                         MOVE_MOUNT_F_EMPTY_PATH));
  }
  RETURN_IF_ERROR(syscalls::chmod(Path(merged, "hers-up"), 04755));
  std::vector<std::string> steps;
  auto step = [&](std::string_view file,
                  absl::FunctionRef<absl::Status(const std::string &)> change,
                  std::string_view dir) -> absl::Status {
    std::string path = Path(dir, file);
    ASSIGN_OR_RETURN(std::string did,
                     AsHolding(0, caps, [&]() -> absl::StatusOr<std::string> {
                       return Outcome(change(path));
                     }));
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
    steps.push_back(absl::StrFormat("%s %s %d %o", file, did, st.st_uid,
                                    st.st_mode & kModeBits));
    return absl::OkStatus();
  };
  auto chown_nothing = [](const std::string &path) {
    return BackingFchownat(DirFd::kCwd, path, static_cast<uid_t>(-1),
                           static_cast<gid_t>(-1), 0);
  };
  RETURN_IF_ERROR(step("mine", chown_nothing, merged));
  RETURN_IF_ERROR(step("hers", chown_nothing, merged));
  RETURN_IF_ERROR(step(
      "hers-too",
      [](const std::string &path) -> absl::Status {
        ASSIGN_OR_RETURN(FileDescriptor fd,
                         syscalls::open(path, O_WRONLY | O_APPEND));
        return BackingWrite(fd, "x\n", 2).status();
      },
      merged));
  RETURN_IF_ERROR(step("hers-up", chown_nothing, merged));
  std::string outside = Path(layers.upper_base, absl::StrCat(name, "_outside"));
  RETURN_IF_ERROR(Mkdir(outside));
  std::string beside = Path(outside, "beside");
  RETURN_IF_ERROR(WriteFile(beside, "beside\n"));
  RETURN_IF_ERROR(
      BackingFchownat(DirFd::kCwd, beside, kAliceUid, kAliceUid, 0));
  RETURN_IF_ERROR(syscalls::chmod(beside, 04755));
  RETURN_IF_ERROR(step("beside", chown_nothing, outside));
  RETURN_IF_ERROR(BackingUmount2(merged, 0));
  return absl::StrJoin(steps, "; ");
}

// overlayfs asks its caller for the ownership itself (ovl_setattr calls
// setattr_prepare with the mode still in), and then acts with its mounter's
// credentials in the caller's task. So that root's own lack of CAP_FOWNER,
// which /proc shows for that task, must refuse nothing that overlayfs let
// through: a copy-up's chown is of a file that it just made, and a write's
// removal of setuid is no chown.
TEST_F(OverlayOverDcfsTest, AnUpperOnDcfsTakesChownsAsOnTheDisk) {
  Layers natively{
      .lower_base = native_, .upper_base = native_, .upper_on_disk = native_};
  Layers through{
      .lower_base = native_, .upper_base = mnt_, .upper_on_disk = source_};
  std::vector<int> neither;
  for (int cap : AllCapabilities()) {
    if (cap != CAP_FOWNER && cap != CAP_FSETID) neither.push_back(cap);
  }
  EXPECT_THAT(ChownThroughOverlay("chown_native", natively, neither),
              absl_testing::IsOkAndHolds("mine ok 0 755; hers EPERM 1000 4755; "
                                         "hers-too ok 1000 755; "
                                         "hers-up EPERM 1000 4755; "
                                         "beside EPERM 1000 4755"));
  EXPECT_THAT(ChownThroughOverlay("chown_dcfs", through, neither),
              absl_testing::IsOkAndHolds("mine ok 0 755; hers EPERM 1000 4755; "
                                         "hers-too ok 1000 755; "
                                         "hers-up EPERM 1000 4755; "
                                         "beside EPERM 1000 4755"));
}

// Through an idmapped overlayfs, which shows alice's file as root's and root's
// as alice's, root is the owner that it asks for, whoever owns the file below.
// dcfs cannot tell such a chown from one that the same root makes on dcfs
// itself while the overlayfs is in its mount table, so that one passes too,
// where the disk refuses it (F3198; russ, 2026-12-26: "Yes").
TEST_F(OverlayOverDcfsTest, AnIdmappedOverlayTakesChownsAsOnTheDisk) {
  Layers natively{
      .lower_base = native_, .upper_base = native_, .upper_on_disk = native_};
  Layers through{
      .lower_base = native_, .upper_base = mnt_, .upper_on_disk = source_};
  std::string map = absl::StrCat("0 ", kAliceUid, " 1\n", kAliceUid, " 0 1\n");
  std::vector<int> neither;
  for (int cap : AllCapabilities()) {
    if (cap != CAP_FOWNER && cap != CAP_FSETID) neither.push_back(cap);
  }
  ASSERT_OK_AND_ASSIGN(
      std::string native,
      ChownThroughOverlay("idmap_native", natively, neither, map));
  constexpr std::string_view kThroughIt =
      "mine EPERM 1000 4755; hers ok 0 755; hers-too ok 0 755; "
      "hers-up ok 0 755; beside ";
  constexpr std::string_view kNoSuchOverlay = "not idmapped: EINVAL";
  ASSERT_OK_AND_ASSIGN(bool idmaps, KernelIsAtLeast(7, 3));
  EXPECT_EQ(native, idmaps ? absl::StrCat(kThroughIt, "EPERM 1000 4755")
                           : kNoSuchOverlay);
  EXPECT_THAT(ChownThroughOverlay("idmap_dcfs", through, neither, map),
              absl_testing::IsOkAndHolds(
                  idmaps ? absl::StrCat(kThroughIt, "ok 1000 755")
                         : std::string(kNoSuchOverlay)));
}

}  // namespace
}  // namespace dcfs
