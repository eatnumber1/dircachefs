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
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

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
  absl::StatusOr<size_t> n = backing::Listxattr(path, list.data(), list.size());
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
    absl::StatusOr<size_t> n =
        backing::Read(*kmsg, record.data(), record.size());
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
      RETURN_IF_ERROR(backing::Setxattr(Path(lower, "a"), xattr, kValue, 0));
    }
  }
  RETURN_IF_ERROR(Mkdir(Path(lower, "d")));
  RETURN_IF_ERROR(syscalls::chmod(Path(lower, "d"), 0777));
  RETURN_IF_ERROR(WriteFile(Path(lower, "d/f"), "f\n"));
  std::string options = absl::StrCat("lowerdir=", lower, ",upperdir=", upper,
                                     ",workdir=", work, ",redirect_dir=on");
  absl::Status mounted =
      backing::Mount("overlay", merged, "overlay", 0, options.c_str());
  if (!mounted.ok()) {
    std::cout << "MEASURE kernel: " << OverlayfsLog() << "\n";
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
          copyup = Outcome(backing::Write(*fd, "x\n", 2).status());
        }
        std::string rename =
            Outcome(syscalls::rename(Path(merged, "d"), Path(merged, "e")));
        return absl::StrCat("copy-up ", copyup, ", rename ", rename);
      }));
  ASSIGN_OR_RETURN(std::string contents,
                   testonly::ReadFileToString(Path(merged, "a")));
  RETURN_IF_ERROR(backing::Umount2(merged, 0));
  std::string upper_on_disk =
      Path(layers.upper_on_disk, absl::StrCat(name, "_upper"));
  return absl::StrCat(used, "; a: ", absl::CEscape(contents),
                      "; upper a: ", Names(Path(upper_on_disk, "a")),
                      "; upper e: ", Names(Path(upper_on_disk, "e")));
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
    std::string dir =
        Path(TestTmp(),
             ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(Mkdir(dir), absl_testing::IsOk());
    source_ = Path(dir, "src");
    mnt_ = Path(dir, "mnt");
    native_ = Path(dir, "native");
    cache_db_ = Path(dir, "cache.db");
    ASSERT_THAT(Mkdir(source_), absl_testing::IsOk());
    ASSERT_THAT(Mkdir(mnt_), absl_testing::IsOk());
    ASSERT_THAT(Mkdir(native_), absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(mount_, DcfsMount::Start({.source = source_,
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
      std::cout << "MEASURE " << on_dcfs << " " << user.name
                << " native: " << native_result << "\n"
                << "MEASURE " << on_dcfs << " " << user.name
                << " dcfs: " << dcfs_result << "\n";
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
  std::unique_ptr<DcfsMount> mount_;
};

TEST_F(OverlayOverDcfsTest, AnUpperOnDcfsGoesAsOnTheDisk) {
  ExpectSameAsNative("upper", false);
}

TEST_F(OverlayOverDcfsTest, ALowerOnDcfsGoesAsOnTheDisk) {
  ExpectSameAsNative("lower", false);
}

// A copy-up lists and copies the lower's xattrs with the mounter's
// credentials in the calling task (fs/overlayfs/copy_up.c:ovl_copy_up_flags,
// with_ovl_creds; ovl_copy_xattr, Linux v7.3-rc7): a lower on dcfs gets a
// LISTXATTR with uid 0 and the pid of a caller that may lack CAP_SYS_ADMIN.
// ext4 lists trusted.* names to the mounter, who holds it
// (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list), so the disk copies them
// for all three users. Rule 2 of the F1471 design would filter the listing
// by the calling thread's capabilities from /proc and leave trusted.k behind;
// this test decides whether that listing needs handling of its own.
TEST_F(OverlayOverDcfsTest, ALowerOnDcfsTrustedXattrIsCopiedUpAsOnTheDisk) {
  ExpectSameAsNative("lower", true);
}

}  // namespace
}  // namespace dcfs
