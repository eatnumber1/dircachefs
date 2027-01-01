// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FITRIM (fstrim(8)), FS_IOC_GETFSLABEL and FS_IOC_SETFSLABEL on a dcfs
// mount answer as on the backing filesystem itself (russ, 2026-12-11:
// "Behave like the backing"; docs/design.md, "copy_file_range, reflinks,
// ioctls and O_TMPFILE"): dcfs forwards them, as the caller, to its
// descriptor on the backing. Each case is made natively on the test's disk
// (vdb, at TestTmp()) and through dcfs, mounted on /mnt over a directory of
// it, and the two answers must be the same. What each filesystem answers is
// pinned by kernel_facts_trim_label_test.cc, whose facts these lean on.
//
// The cache database is on the guest's root tmpfs, not on the disk, so that
// dcfs writes nothing to the filesystem whose free space a trim counts.

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statfs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/forwarded_ioctls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/trim_label_probes.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

// The disk whose discard support the test takes away (test/qemu/BUILD.bazel;
// trim_label_probes.h says why one of its own), where it is mounted, and
// where a second dcfs serves it.
constexpr std::string_view kNoDiscardDisk = "vdc";
constexpr std::string_view kNoDiscardDir = "/tmp/nodiscard";
constexpr std::string_view kNoDiscardMnt = "/tmp/nodiscard_mnt";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kBusybox = "/bin/busybox";
// chosen: a length below every block size the three use.
constexpr uint64_t kBelowABlock = 512;

// A failure as Outcome writes it: "-1 " and the errno's name.
std::string ErrnoOutcome(const absl::Status &status) {
  return Outcome(absl::StatusOr<int>(status));
}

// What a trim answered, as text: the errno, or the range it wrote back.
std::string TrimOutcome(const absl::StatusOr<struct fstrim_range> &range) {
  if (!range.ok()) return ErrnoOutcome(range.status());
  return absl::StrCat("start=", range->start, " len=", range->len,
                      " minlen=", range->minlen);
}

// What a label get answered: the errno, or the whole buffer it filled,
// which began as zeros.
std::string LabelOutcome(const FileDescriptor &fd) {
  absl::StatusOr<std::string> buffer = GetFsLabelBuffer(fd, '\0');
  if (!buffer.ok()) return ErrnoOutcome(buffer.status());
  return absl::StrCat("label=", absl::CHexEscape(*buffer));
}

// What a label set answered: "0", or the errno.
std::string SetOutcome(const absl::Status &status) {
  return status.ok() ? "0" : ErrnoOutcome(status);
}

class TrimLabelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // No background discarder on btrfs, whose count of a FITRIM it would
    // change by the clock (kernel_facts_trim_label_test.cc, SetUp, says how).
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
    btrfs_ = static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC;
    if (btrfs_) {
      ASSERT_THAT(
          BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, "nodiscard"),
          IsOk());
    }
    // Each test's own source directory and cache: the disk outlives a test.
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    source_ = Path(TestTmp(), name);
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(WriteFile(Path(source_, "f"), "data"), IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat("/tmp/", name, ".db"),
                                .flags = {}}));
    ASSERT_OK_AND_ASSIGN(native_, Open(TestTmp()));
    ASSERT_OK_AND_ASSIGN(served_, Open(kMnt));
  }

  void TearDown() override {
    if (read_only_) {
      EXPECT_THAT(
          BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, nullptr),
          IsOk());
    }
    native_ = FileDescriptor();
    served_ = FileDescriptor();
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  static absl::StatusOr<FileDescriptor> Open(std::string_view dir) {
    return BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  }

  // `fn` run as alice (no capabilities) on a descriptor of `dir`.
  static std::string AsAlice(
      std::string_view dir,
      absl::FunctionRef<std::string(const FileDescriptor &)> fn) {
    absl::StatusOr<std::string> out = InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(FileDescriptor fd, Open(dir));
          return fn(fd);
        },
        Identity{.uid = kAliceUid, .gid = kAliceGid, .groups = {}});
    return out.ok() ? *out : absl::StrCat("child: ", out.status());
  }

  // `busybox fstrim -v dir`: its exit status and output, with `dir` written
  // as DIR so that the native run's and dcfs's compare.
  static std::string Fstrim(std::string_view dir) {
    // argv[0] names the applet busybox runs.
    std::vector<std::string> argv = {"fstrim", "-v", std::string(dir)};
    absl::StatusOr<ProgramRun> run =
        RunProgram(kBusybox, argv, Capture::kOutput);
    if (!run.ok()) return absl::StrCat("run: ", run.status());
    return absl::StrCat(
        "status=", run->wait_status, " ",
        absl::StrReplaceAll(run->output, {{std::string(dir), "DIR"}}));
  }

  void RemountReadOnly() {
    ASSERT_THAT(BackingMount(nullptr, TestTmp(), nullptr,
                             MS_REMOUNT | MS_RDONLY, nullptr),
                IsOk());
    read_only_ = true;
  }

  bool btrfs_ = false;
  std::string source_;
  std::unique_ptr<DaemonMount> mount_;
  FileDescriptor native_;
  FileDescriptor served_;
  bool read_only_ = false;
};

// fstrim -v on the mount succeeds as on the backing. What a trim writes back
// then compares exactly: after a whole trim (the two fstrim runs here), with
// nothing freed since, a repeat writes back the same each time: 0 on ext4,
// the free extents of its block groups on btrfs, the range covered on xfs
// (kernel_facts_trim_label_test.cc,
// ARepeatedTrimWritesBackWhatEachFilesystemCounts). So a native repeat and
// one through dcfs must agree. A file through dcfs trims as the root does.
TEST_F(TrimLabelTest, FstrimOnTheMountTrimsAsNatively) {
  std::string native_fstrim = Fstrim(TestTmp());
  std::string served_fstrim = Fstrim(kMnt);
  EXPECT_THAT(native_fstrim, HasSubstr("status=0 DIR: "));
  EXPECT_THAT(served_fstrim, HasSubstr("status=0 DIR: "));

  // Whatever is still to be written goes now, not between the trims, and a
  // whole trim after it: the repeats below then free nothing between them.
  ASSERT_THAT(BackingSyncfs(native_), IsOk());
  ASSERT_THAT(Fitrim(native_, kWholeRange), IsOk());
  std::string repeat = TrimOutcome(Fitrim(native_, kWholeRange));
  ExpectSameAsBacking(repeat, TrimOutcome(Fitrim(served_, kWholeRange)));

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, Path(kMnt, "f"), O_RDONLY | O_CLOEXEC));
  EXPECT_THAT(Fitrim(file, kWholeRange), IsOk());
}

// The range's checks are the backing's: a length below a block is EINVAL.
TEST_F(TrimLabelTest, ALengthBelowABlockIsInvalidAsNatively) {
  struct fstrim_range range = {.start = 0, .len = kBelowABlock, .minlen = 0};
  ExpectSameAsBacking(TrimOutcome(Fitrim(native_, range)),
                      TrimOutcome(Fitrim(served_, range)));
}

// Without CAP_SYS_ADMIN a trim is EPERM through dcfs as natively: dcfs
// makes it as the caller, not with its own capabilities.
TEST_F(TrimLabelTest, ATrimWithoutCapSysAdminIsRefusedAsNatively) {
  auto trim = [](const FileDescriptor &fd) {
    return TrimOutcome(Fitrim(fd, kWholeRange));
  };
  std::string native = AsAlice(TestTmp(), trim);
  EXPECT_EQ(native, "-1 EPERM");
  ExpectSameAsBacking(native, AsAlice(kMnt, trim));
}

// On a disk that takes no discards, fstrim fails through dcfs as natively,
// with the same message (EOPNOTSUPP).
TEST_F(TrimLabelTest, ADiskWithoutDiscardIsNotSupportedAsNatively) {
  ASSERT_THAT(TakeDiscardAway(kNoDiscardDisk), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
  std::string_view fstype = FilesystemType(static_cast<uint64_t>(fs.f_type));
  ASSERT_THAT(MountDisk(absl::StrCat("/dev/", kNoDiscardDisk), fstype,
                        kNoDiscardDir, btrfs_ ? "nodiscard" : ""),
              IsOk());
  absl::Cleanup unmount_disk = [] {
    EXPECT_THAT(BackingUmount2(kNoDiscardDir, 0), IsOk());
  };
  std::string source = Path(kNoDiscardDir, "src");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(kNoDiscardMnt), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = source,
                                       .mountpoint = std::string(kNoDiscardMnt),
                                       .cache_db = "/tmp/nodiscard.db",
                                       .flags = {}}));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor native, Open(kNoDiscardDir));
    ASSERT_OK_AND_ASSIGN(FileDescriptor served, Open(kNoDiscardMnt));
    std::string natively = TrimOutcome(Fitrim(native, kWholeRange));
    EXPECT_EQ(natively, "-1 EOPNOTSUPP");
    ExpectSameAsBacking(natively, TrimOutcome(Fitrim(served, kWholeRange)));
    ExpectSameAsBacking(Fstrim(kNoDiscardDir), Fstrim(kNoDiscardMnt));
  }
  EXPECT_THAT(mount->Unmount(), IsOk());
}

// The label is read and set through dcfs as natively: the label set
// natively is read through dcfs (the whole buffer, its tail zeros as the
// native get's into a zeroed buffer), a label set through dcfs is the
// backing's, a label too long is the backing's EINVAL, and a caller without
// CAP_SYS_ADMIN reads the label and is refused a set with EPERM.
TEST_F(TrimLabelTest, TheLabelIsReadAndSetAsNatively) {
  ASSERT_THAT(SetFsLabel(native_, "native"), IsOk());
  std::string native_got = LabelOutcome(native_);
  EXPECT_THAT(native_got, HasSubstr("label=native"));
  ExpectSameAsBacking(native_got, LabelOutcome(served_));

  ASSERT_THAT(SetFsLabel(served_, "served"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string buffer, GetFsLabelBuffer(native_, '\0'));
  EXPECT_EQ(LabelOf(buffer), "served");

  // Longer than any of the three keeps but btrfs, whose limit is 255: 256
  // bytes without a NUL is too long for all three.
  std::string too_long(FSLABEL_MAX, 'L');
  ExpectSameAsBacking(SetOutcome(SetFsLabel(native_, too_long)),
                      SetOutcome(SetFsLabel(served_, too_long)));
  EXPECT_EQ(SetOutcome(SetFsLabel(served_, too_long)), "-1 EINVAL");

  auto set = [](const FileDescriptor &fd) {
    return SetOutcome(SetFsLabel(fd, "alice"));
  };
  std::string native_set = AsAlice(TestTmp(), set);
  EXPECT_EQ(native_set, "-1 EPERM");
  ExpectSameAsBacking(native_set, AsAlice(kMnt, set));
  ExpectSameAsBacking(AsAlice(TestTmp(), LabelOutcome),
                      AsAlice(kMnt, LabelOutcome));
}

// Each ioctl that dcfs forwards writes the same bytes of the caller's buffer as
// natively: a zero more goes over what the caller has behind it. Not
// FS_IOC_SHUTDOWN, which writes nothing and leaves no filesystem to ask.
// No sanitizer sees this, as the kernel writes the bytes: ASan's check of an
// ioctl is off unless asked for and takes an int for FS_IOC_GETVERSION, MSan's
// looks for unset memory, and UBSan for none.
// No proof: tried tools/parser_proof/proof_only/harness_ioctl.cc, which proves
// what is replied, but not what a filesystem writes: it runs no kernel.
TEST_F(TrimLabelTest, EachIoctlWritesTheBytesThatTheBackingWrites) {
  ASSERT_THAT(SetFsLabel(native_, "native"), IsOk());
  auto open = [](const std::string &path) {
    return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC);
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor native, open(Path(source_, "f")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor served, open(Path(kMnt, "f")));
  // What the sets set is what is there.
  constexpr char kFill = '\x7f';
  ASSERT_OK_AND_ASSIGN(std::string flags,
                       BufferAfterIoctl(native, FS_IOC_GETFLAGS, "", kFill));
  ASSERT_OK_AND_ASSIGN(std::string xattr,
                       BufferAfterIoctl(native, FS_IOC_FSGETXATTR, "", kFill));
  ASSERT_OK_AND_ASSIGN(std::string label,
                       BufferAfterIoctl(native, FS_IOC_GETFSLABEL, "", '\0'));
  // Then a trim writes back the same each time, as it does in
  // FstrimOnTheMountTrimsAsNatively.
  ASSERT_THAT(BackingSyncfs(native_), IsOk());
  ASSERT_THAT(Fitrim(native_, kWholeRange), IsOk());
  struct Case {
    std::string_view name;
    unsigned int cmd;
    std::string input;
  };
  std::vector<Case> cases = {
      {.name = "GETFLAGS", .cmd = FS_IOC_GETFLAGS, .input = ""},
      {.name = "FSGETXATTR", .cmd = FS_IOC_FSGETXATTR, .input = ""},
      {.name = "GETVERSION", .cmd = FS_IOC_GETVERSION, .input = ""},
      {.name = "GETFSLABEL", .cmd = FS_IOC_GETFSLABEL, .input = ""},
      {.name = "FITRIM", .cmd = FITRIM, .input = InputBytes(kWholeRange)},
      {.name = "SETFLAGS",
       .cmd = FS_IOC_SETFLAGS,
       .input = flags.substr(0, sizeof(int))},
      {.name = "FSSETXATTR",
       .cmd = FS_IOC_FSSETXATTR,
       .input = xattr.substr(0, sizeof(struct fsxattr))},
      {.name = "SETFSLABEL",
       .cmd = FS_IOC_SETFSLABEL,
       .input = label.substr(0, FSLABEL_MAX)},
  };
  for (const ForwardedIoctl &forwarded : kForwardedIoctls) {
    if (forwarded.cmd == kFsIocShutdown) continue;
    EXPECT_TRUE(absl::c_any_of(
        cases, [&](const Case &c) { return c.cmd == forwarded.cmd; }))
        << "dcfs forwards the ioctl " << absl::StrCat(absl::Hex(forwarded.cmd))
        << ", and no case here looks at what it writes";
  }
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(std::string natively,
                         BufferAfterIoctl(native, c.cmd, c.input, kFill));
    ASSERT_OK_AND_ASSIGN(std::string through_dcfs,
                         BufferAfterIoctl(served, c.cmd, c.input, kFill));
    ExpectSameAsBacking(absl::CHexEscape(natively),
                        absl::CHexEscape(through_dcfs));
  }
}

// A backing remounted read-only (under the running dcfs) is trimmed through
// dcfs as natively, and refuses a label set with the same EROFS; the label
// is still read.
TEST_F(TrimLabelTest, AReadOnlyBackingAnswersAsNatively) {
  ASSERT_THAT(SetFsLabel(native_, "before"), IsOk());
  ASSERT_NO_FATAL_FAILURE(RemountReadOnly());
  EXPECT_THAT(Fitrim(native_, kWholeRange), IsOk());
  EXPECT_THAT(Fitrim(served_, kWholeRange), IsOk());
  std::string native_set = SetOutcome(SetFsLabel(native_, "after"));
  EXPECT_EQ(native_set, "-1 EROFS");
  ExpectSameAsBacking(native_set, SetOutcome(SetFsLabel(served_, "after")));
  ExpectSameAsBacking(LabelOutcome(native_), LabelOutcome(served_));
}

// Known gap (docs/design.md, "Discard and the label"): a read-only view of
// a dcfs mount does not refuse a label set, because the kernel makes no
// write check for a FUSE ioctl (fs/fuse/ioctl.c:fuse_do_ioctl) and dcfs
// refuses nothing for it; natively the same view of the backing refuses it
// with EROFS (mnt_want_write_file in ext4_ioctl_setlabel, xfs_ioc_setlabel
// and btrfs_ioctl_set_fslabel; Linux v7.3-rc7). Each view is pinned: a
// `mount --bind -o ro`, a mount started `ro` and a mount remounted
// read-only. Row F1474 is to decide the read-only state at request time.
TEST_F(TrimLabelTest, AReadOnlyBindOfTheMountDoesNotRefuseALabelSet) {
  auto ro_view = [](std::string_view of,
                    std::string_view at) -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(Mkdir(at));
    std::string source(of);
    RETURN_IF_ERROR(
        BackingMount(source.c_str(), at, nullptr, MS_BIND, nullptr));
    absl::Status ro = BackingMount(nullptr, at, nullptr,
                                   MS_REMOUNT | MS_BIND | MS_RDONLY, nullptr);
    std::string answer = SetOutcome(ro);
    if (ro.ok()) {
      absl::StatusOr<FileDescriptor> fd = Open(at);
      answer = fd.ok() ? SetOutcome(SetFsLabel(*fd, "ro_view"))
                       : ErrnoOutcome(fd.status());
    }
    RETURN_IF_ERROR(BackingUmount2(at, 0));
    return answer;
  };
  EXPECT_THAT(ro_view(TestTmp(), "/tmp/ro_native"),
              absl_testing::IsOkAndHolds("-1 EROFS"));
  EXPECT_THAT(ro_view(kMnt, "/tmp/ro_served"), absl_testing::IsOkAndHolds("0"));
}

// A mount made read-only: the backing natively, and a second dcfs mount
// started with `ro`, over a directory of the same disk.
TEST_F(TrimLabelTest, AMountStartedReadOnlyDoesNotRefuseALabelSet) {
  ASSERT_NO_FATAL_FAILURE(RemountReadOnly());
  EXPECT_EQ(SetOutcome(SetFsLabel(native_, "ro_native")), "-1 EROFS");
  EXPECT_THAT(BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, nullptr),
              IsOk());
  read_only_ = false;
  std::string source = Path(TestTmp(), "started_ro");
  std::string mountpoint = "/tmp/started_ro";
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> ro,
                       StartDcfsMount({.source = source,
                                       .mountpoint = mountpoint,
                                       .cache_db = "/tmp/started_ro.db",
                                       .flags = {"ro"}}));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, Open(mountpoint));
    EXPECT_EQ(SetOutcome(SetFsLabel(fd, "ro_served")), "0");
  }
  EXPECT_THAT(ro->Unmount(), IsOk());
}

// The backing remounted read-only natively, and the dcfs mount remounted
// read-only (what mount.dcfs does for `mount -o remount,ro`: the
// mount's MS_RDONLY, dcfs/mount_dcfs.cc).
TEST_F(TrimLabelTest, AMountRemountedReadOnlyDoesNotRefuseALabelSet) {
  ASSERT_NO_FATAL_FAILURE(RemountReadOnly());
  EXPECT_EQ(SetOutcome(SetFsLabel(native_, "ro_native")), "-1 EROFS");
  EXPECT_THAT(BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, nullptr),
              IsOk());
  read_only_ = false;
  ASSERT_THAT(
      BackingMount(nullptr, kMnt, nullptr, MS_REMOUNT | MS_RDONLY, nullptr),
      IsOk());
  EXPECT_EQ(SetOutcome(SetFsLabel(served_, "ro_served")), "0");
  EXPECT_THAT(BackingMount(nullptr, kMnt, nullptr, MS_REMOUNT, nullptr),
              IsOk());
}

}  // namespace
}  // namespace dcfs
