// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the Linux NFS client does that an NFS backing for dcfs depends on,
// measured on the guest's own knfsd, one case for each number of "Measurements
// to make" in docs/plan/notes/nfs-backing-recheck-2026-12-23.md (M7, M9 and
// M12 are in none: no step rests on them). No dcfs runs here. The server
// serves NFSv3 and all of NFSv4 from the test's first disk, as the cthon04
// cells do. A verdict is a count of RPCs from /proc/self/mountstats or the
// result of a call, never a time; a statx that must reach the server forces
// it (AT_STATX_FORCE_SYNC). Each value is also logged as "FACT <name> <value>".
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/posix_acl.h>
#include <linux/stat.h>
#include <sched.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/clone_source.h"
#include "dcfs/nfs4_acl.h"
#include "dcfs/nfs_client.h"
#include "fusewire/testonly/fuse_read_buffer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/failing_commit.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_booted_client.h"
#include "test/qemu/guest/nfs_directory_names.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"
#include "test/qemu/guest/posix_acl.h"
#include "test/qemu/guest/source_clone.h"
#include "test/qemu/guest/timestamps.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The counts of the mount whose mount point (as this process sees it) is
// `mount_point`: the lines below "per-op statistics" of its device block
// (Documentation/filesystems/nfs/nfs-rpc-stats?: nfs-utils's mountstats(8)
// reads the same lines), each "<NAME>: <calls> ...".
absl::StatusOr<OpCounts> MountOps(std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::vector<std::string> block, MountBlock(mount_point));
  OpCounts counts;
  bool in_ops = false;
  for (const std::string &line : block) {
    std::string_view stripped = absl::StripAsciiWhitespace(line);
    if (stripped == "per-op statistics") {
      in_ops = true;
      continue;
    }
    if (!in_ops) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(stripped, ' ', absl::SkipEmpty());
    uint64_t calls = 0;
    if (words.size() >= 2 && absl::EndsWith(words[0], ":") &&
        absl::SimpleAtoi(words[1], &calls)) {
      counts[std::string(words[0].substr(0, words[0].size() - 1))] = calls;
    }
  }
  return counts;
}

uint64_t CallsOf(const OpCounts &counts, std::string_view op) {
  auto it = counts.find(op);
  return it == counts.end() ? 0 : it->second;
}

// The operations that were called between `before` and `after`, "OP+n" each,
// without SEQUENCE (the session's own bookkeeping of NFSv4.1 and later).
OpCounts Delta(const OpCounts &before, const OpCounts &after) {
  OpCounts delta;
  for (const auto &[op, calls] : after) {
    uint64_t was = CallsOf(before, op);
    if (calls != was && op != "SEQUENCE") delta[op] = calls - was;
  }
  return delta;
}

std::string Describe(const OpCounts &counts) {
  std::vector<std::string> parts;
  for (const auto &[op, calls] : counts) {
    parts.push_back(absl::StrCat(op, "+", calls));
  }
  return absl::StrJoin(parts, " ");
}

// The name of the errno of `status` for the facts, "OK" for none.
std::string Describe(const absl::Status &status) {
  if (status.ok()) return "OK";
  switch (StatusToErrno(status)) {
    case ESTALE:
      return "ESTALE";
    case ENOENT:
      return "ENOENT";
    case EACCES:
      return "EACCES";
    case EPERM:
      return "EPERM";
    case EIO:
      return "EIO";
    case ENOSPC:
      return "ENOSPC";
    case EDQUOT:
      return "EDQUOT";
    case EINVAL:
      return "EINVAL";
    case EOPNOTSUPP:
      return "EOPNOTSUPP";
    case ENODATA:
      return "ENODATA";
    case ENOTEMPTY:
      return "ENOTEMPTY";
    case ENODEV:
      return "ENODEV";
    case EISDIR:
      return "EISDIR";
    case EBADF:
      return "EBADF";
    case EBUSY:
      return "EBUSY";
    case EOVERFLOW:
      return "EOVERFLOW";
    case EROFS:
      return "EROFS";
    default:
      return absl::StrCat("errno ", StatusToErrno(status));
  }
}

template <typename T>
std::string Describe(const absl::StatusOr<T> &result) {
  return Describe(result.status());
}

void Fact(std::string_view name, std::string_view value) {
  LOG(INFO) << "FACT " << name << " " << value;
}

// A fact that is pinned: logged, and a failure if it is not `want`.
void Pin(std::string_view name, std::string_view got, std::string_view want) {
  Fact(name, got);
  EXPECT_EQ(got, want) << name;
}

// statx of `path` or of an open descriptor, forced to ask the server.
constexpr unsigned kMask = STATX_BASIC_STATS | STATX_BTIME;
constexpr int kForce = AT_STATX_FORCE_SYNC;

absl::StatusOr<struct statx> Fresh(std::string_view path) {
  return BackingStatx(DirFd::Cwd(), path, kForce | AT_SYMLINK_NOFOLLOW, kMask);
}

absl::StatusOr<struct statx> Fresh(const FileDescriptor &fd) {
  return BackingStatx(fd, "", kForce | AT_EMPTY_PATH, kMask);
}

// "<mtime> <ctime>" of a statx, to see whether a directory changed.
std::string Times(const struct statx &sx) {
  return absl::StrCat(sx.stx_mtime.tv_sec, ".", sx.stx_mtime.tv_nsec, " ",
                      sx.stx_ctime.tv_sec, ".", sx.stx_ctime.tv_nsec);
}

// What a read of one byte through the descriptor `fd` gives.
absl::Status ReadOneByte(const FileDescriptor &fd) {
  char byte = 0;
  return BackingPread(fd, &byte, 1, 0).status();
}

// What opening the object `fd` names, for reading, through /proc/self/fd, and
// reading a byte of it, gives.
absl::Status ReopenAndRead(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(FileDescriptor again,
                   BackingOpenat(DirFd::Cwd(), ProcFdPath(fd), O_RDONLY));
  return ReadOneByte(again);
}

// chosen: the first fsid exported, and the permission bits (S_IRWXUGO |
// S_ISUID | S_ISGID | S_ISVTX) that a mode is compared by.
constexpr int kFirstFsid = 100;
constexpr unsigned kPermissionBits = 07777;
constexpr size_t kPage = 4096;
constexpr int kEvictingPasses = 3;
constexpr off_t kMegabyte = off_t{1} << 20;
constexpr size_t kXattrBuffer = 512;
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0644;
constexpr size_t kFileBytes = 2 * kPage;
// chosen: the largest WRITE granted, and a read buffer of twice that (the
// kernel refuses a read into a smaller one: fs/fuse/dev.c:fuse_dev_do_read).
constexpr uint32_t kFuseMaxWrite = uint32_t{128} * 1024;
constexpr size_t kFuseRequestBytes = size_t{2} * kFuseMaxWrite;
constexpr int kFlags2Shift = 32;  // include/uapi/linux/fuse.h: flags2

struct Held;

// The two handles taken before a move, opened on a cold client or a cold
// server.
struct OldHandleCase {
  bool subtree;
  bool cold_server;
  std::string_view tag;
};

class NfsFactsTest : public testing::Test {
 public:
  // The servers of the guest are started once in NfsStackEnvironment, for all
  // suites, and torn down after the last suite ends.
  static void StartStack() {
    if (StackPointer() != nullptr || !SuiteStatus().ok()) return;
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    SuiteStatus() = stack.status();
    if (stack.ok()) StackPointer() = *std::move(stack);
    SuiteStatus().Update(NoteRecalls());
  }
  static void StopStack() { StackPointer().reset(); }

 protected:
  // An export of a new directory of the test's disk, named for the case.
  void SetUp() override {
    ASSERT_THAT(SuiteStatus(), IsOk());
    case_ = testing::UnitTest::GetInstance()->current_test_info()->name();
    export_ = absl::StrCat("/src/", case_);
    ASSERT_THAT(Mkdir(Outside(export_)), IsOk());
    fsid_ = NextFsid()++;
    ASSERT_THAT(Export(""), IsOk());
  }

  // Exports the case's directory with `extra` options (a leading comma, or
  // none) added; again with other options, it replaces the first.
  absl::Status Export(std::string_view extra, bool subtree_check = false) {
    export_extra_ = std::string(extra);
    export_subtree_check_ = subtree_check;
    return InDebian(
        {"/usr/sbin/exportfs", "-o",
         absl::StrCat("rw,sync,", subtree_check ? "" : "no_",
                      "subtree_check,no_root_squash,fsid=", fsid_, extra),
         absl::StrCat("127.0.0.1:", export_)});
  }

  // For ADirectoryIsSearchedAsWhoSendsTheHandleOfWhatIsInIt.
  static constexpr std::string_view kSearchedDevice = "/dev/dcfs-scsi/sdb";
  static constexpr uid_t kSearchMember = 3001;
  static constexpr uid_t kSearchListed = 3002;
  static constexpr gid_t kSearchers = 6000;

  // "b/searched/f" on a disk that a server can be started afresh with.
  void MakeSearched() {
    constexpr mode_t kGroupSearches = 0750;
    ASSERT_THAT(MountBelow(kSearchedDevice, "b"), IsOk());
    std::string dir = absl::StrCat(ServerDir(), "/b/searched");
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/f"), "text"), IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), dir, 0, kSearchers, 0), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), dir, kGroupSearches, 0), IsOk());
    ASSERT_THAT(BackingSetxattr(dir, "system.posix_acl_access",
                                SearchedBy(kSearchListed), 0),
                IsOk());
  }

  // What `user` reads of it by its handle on such a server: "OK", or why not.
  absl::StatusOr<std::string> ReadByHandle(const Identity &user) {
    ASSIGN_OR_RETURN(std::string warm, MountExport(NfsClientVersion::kV42));
    ASSIGN_OR_RETURN(Handle handle,
                     Handle::Of(absl::StrCat(warm, "/b/searched/f")));
    RETURN_IF_ERROR(RestartServerWithTheBelowDiskRemounted(kSearchedDevice));
    ASSIGN_OR_RETURN(std::string cold, MountExport(NfsClientVersion::kV42));
    ASSIGN_OR_RETURN(FileDescriptor mount,
                     BackingOpenat(DirFd::Cwd(), absl::StrCat(cold, "/b"),
                                   O_RDONLY | O_DIRECTORY));
    absl::StatusOr<FileDescriptor> f = handle.Open(mount, O_PATH);
    if (!f.ok()) return absl::StrCat("open ", Describe(f));
    return Describe(InChild(
        [&]() -> absl::StatusOr<std::string> {
          return ReadFileToString(ProcFdPath(*f));
        },
        user));
  }

  // Mounts the disk `device` (/dev/dcfs-scsi/sdb) on `name` below the export,
  // as the server's own: a file system below the exported one.
  absl::Status MountBelow(std::string_view device, std::string_view name) {
    std::string target = absl::StrCat(ServerDir(), "/", name);
    RETURN_IF_ERROR(Mkdir(target));
    RETURN_IF_ERROR(
        BackingMount(std::string(device).c_str(), target, "ext4", 0, nullptr));
    below_.push_back(target);
    return absl::OkStatus();
  }

  void TearDown() override {
    for (const std::string &mount : std::views::reverse(mounts_)) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", "-R", mount}), IsOk());
    }
    mounts_.clear();
    // Detached: nfsd keeps references to what it served, as cthon04_test.h's
    // StopNfsd says.
    for (const std::string &target : below_) {
      EXPECT_THAT(BackingUmount2(target, MNT_DETACH), IsOk());
    }
    below_.clear();
    if (export_.empty()) return;
    EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-u",
                          absl::StrCat("127.0.0.1:", export_)}),
                IsOk());
  }

  // Where this case mounts its FUSE file system.
  std::string FuseDir() const {
    return absl::StrCat(TestTmp(), "/fuse_", case_);
  }

  // exportfs's own listing of this case's export: its path and the options
  // it is exported with (what mountd hands the kernel).
  absl::StatusOr<std::string> ExportLine() const {
    std::vector<std::string> argv = {std::string(kChroot), std::string(kDebian),
                                     "/usr/sbin/exportfs", "-v"};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(argv[0], argv, Capture::kOutput));
    std::vector<std::string_view> lines = absl::StrSplit(run.output, '\n');
    for (size_t i = 0; i < lines.size(); ++i) {
      if (!absl::StartsWith(lines[i], export_)) continue;
      std::string found(lines[i]);
      if (i + 1 < lines.size() && absl::StartsWith(lines[i + 1], "\t")) {
        absl::StrAppend(&found, lines[i + 1]);
      }
      return found;
    }
    return NotFoundErrorBuilder()
           << export_ << " is not exported: " << run.output;
  }

  // Exports the case's directory again with subtree_check on: exportfs -o
  // alone leaves a live export as it is, so it is unexported first.
  absl::Status ExportWithSubtreeCheck(std::string_view extra = "") {
    RETURN_IF_ERROR(InDebian(
        {"/usr/sbin/exportfs", "-u", absl::StrCat("127.0.0.1:", export_)}));
    RETURN_IF_ERROR(Export(extra, true));
    // The kernel keeps what it was told of the export until it is asked.
    return InDebian({"/usr/sbin/exportfs", "-f"});
  }

  // The directory of the export as the server has it, from outside the image.
  std::string ServerDir() const { return Outside(export_); }

  // Mounts the export, `version` and `options` as mount(8) takes them, and
  // returns the mount point as this process sees it.
  // `below`: a directory in the export to mount in its place, as "/dir".
  absl::StatusOr<std::string> MountExport(NfsClientVersion version,
                                          std::string_view options = "",
                                          std::string_view below = "") {
    std::string inside = absl::StrCat("/nfs/", case_, "-", mount_serial_++);
    RETURN_IF_ERROR(Mkdir(Outside(inside)));
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(version, absl::StrCat("127.0.0.1:", export_, below),
                     inside, options))));
    mounts_.push_back(inside);
    return Outside(inside);
  }

  // Mounts the export again at `outside`, a mount point of this case as this
  // process sees it, with `options` (a mount of another superblock needs
  // nosharecache): over the mount that is there, or in its place. The case
  // does not track it: whoever mounts it unmounts it.
  absl::StatusOr<std::string> MountExportAgain(std::string_view outside,
                                               NfsClientVersion version,
                                               std::string_view options) {
    std::string inside(outside.substr(kDebian.size()));
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount", NfsMountArgs(version, absl::StrCat("127.0.0.1:", export_),
                                   inside, options))));
    return std::string(outside);
  }

  // Unmounts every mount of the case and mounts the export again: the client
  // is left with no dentry and no inode of it (a superblock lives while it is
  // mounted, so dropping caches leaves what a descriptor holds). Every
  // descriptor on the old mounts must be closed.
  absl::StatusOr<std::string> Remount(NfsClientVersion version,
                                      std::string_view options = "") {
    for (const std::string &mount : std::views::reverse(mounts_)) {
      RETURN_IF_ERROR(InDebian({"/bin/umount", "-f", "-R", mount}));
    }
    mounts_.clear();
    return MountExport(version, options);
  }

  // Unmounts every mount of the case.
  absl::Status UnmountAll() {
    for (const std::string &mount : std::views::reverse(mounts_)) {
      RETURN_IF_ERROR(InDebian({"/bin/umount", "-f", "-R", mount}));
    }
    mounts_.clear();
    return absl::OkStatus();
  }

  // A server restart with the disk below the export (MountBelow's) taken out
  // and mounted again: nfsd stopped, the export removed, the disk unmounted
  // and mounted, the export made again, nfsd started. Nothing of that disk is
  // cached on the server afterwards, which dropping caches cannot promise.
  absl::Status RestartServerWithTheBelowDiskRemounted(std::string_view device) {
    absl::Status status = TakeTheBelowDiskOutAndIn(device);
    if (!status.ok()) SuiteStatus() = status;
    return status;
  }

  absl::Status TakeTheBelowDiskOutAndIn(std::string_view device) {
    RETURN_IF_ERROR(UnmountAll());
    RETURN_IF_ERROR(Stack().StopNfsdThreads());
    RETURN_IF_ERROR(InDebian({"/usr/sbin/exportfs", "-ua"}));
    for (const std::string &target : below_) {
      RETURN_IF_ERROR(BackingUmount2(target, 0));
      RETURN_IF_ERROR(BackingMount(std::string(device).c_str(), target, "ext4",
                                   0, nullptr));
    }
    RETURN_IF_ERROR(Export(export_extra_, export_subtree_check_));
    return Stack().StartNfsdThreads();
  }

  // A server restart. A failure ends every case after it (nfsd may be down).
  static absl::Status RestartServer() {
    absl::Status restarted = Stack().RestartNfsd();
    if (!restarted.ok()) SuiteStatus() = restarted;
    return restarted;
  }

  // Writes a file for each of `held` on a mount of the export, takes its
  // handle, mounts the export again (the client then has nothing of any file
  // cached) and opens each by handle with the flags of its entry. Each
  // descriptor is then on a nameless dentry: /proc says "/" of it, and the
  // open needed a GETATTR. Returns the new mount point.
  // Pins what opening the old handles gives on a cold client or server.
  void PinTheOldHandles(OldHandleCase which,
                        std::array<const Handle *, 2> handles);

  absl::StatusOr<std::string> OpenByHandleWithNothingCached(
      NfsClientVersion version, std::string_view options, std::string_view tag,
      std::vector<Held> &held);

  // The open by handle of `handle` (of a file on this export) with each of
  // three sets of flags, on a client that has nothing cached before each:
  // the result, the calls, and where /proc puts the descriptor.
  // nfs_backing_test pins an O_PATH open by handle on NFSv4.2, so `skip_o_path`
  // leaves it out.
  absl::Status OpenByHandleOnEachFlag(NfsClientVersion version,
                                      std::string_view options,
                                      std::string_view tag,
                                      const Handle &handle, bool skip_o_path);

  static NfsStack &Stack() { return *StackPointer(); }

  // Suite-wide state, never destroyed: the process ends with the guest.
  static absl::Status &SuiteStatus() {
    static absl::NoDestructor<absl::Status> status(absl::OkStatus());
    return *status;
  }
  static std::unique_ptr<NfsStack> &StackPointer() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }
  static int &NextFsid() {
    static absl::NoDestructor<int> next(kFirstFsid);
    return *next;
  }

 private:
  std::string case_;
  std::string export_;
  int fsid_ = 0;
  int mount_serial_ = 0;
  std::string export_extra_;
  bool export_subtree_check_ = false;
  std::vector<std::string> mounts_;
  std::vector<std::string> below_;
};

// What /proc/self/fd/N says of the descriptor: where the kernel thinks the
// object is (d_path of its dentry).
absl::StatusOr<std::string> WhereIs(const FileDescriptor &fd) {
  std::string buffer(PATH_MAX, '\0');
  ASSIGN_OR_RETURN(size_t n, BackingReadlinkat(DirFd::Cwd(), ProcFdPath(fd),
                                               buffer.data(), buffer.size()));
  buffer.resize(n);
  return buffer;
}

// The names of `dir` that the client made (.nfs...), and the others.
struct Names {
  std::vector<std::string> silly;
  std::vector<std::string> other;
};

absl::StatusOr<Names> SplitNames(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> all, ListDirectory(dir));
  Names names;
  for (std::string &name : all) {
    (absl::StartsWith(name, ".nfs") ? names.silly : names.other)
        .push_back(std::move(name));
  }
  return names;
}

// A file of the server's own, which an NFS lookup of `dir` finds as `name`:
// the directory `dir` of a mount with the files `names` in it.
absl::Status MakeFiles(std::string_view dir,
                       std::initializer_list<std::string_view> names) {
  RETURN_IF_ERROR(Mkdir(dir));
  for (std::string_view name : names) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", name), "hello"));
  }
  return absl::OkStatus();
}

// The calls `action` makes on the mount `nfs`.
absl::StatusOr<OpCounts> Measure(const std::string &nfs,
                                 absl::FunctionRef<absl::Status()> action) {
  ASSIGN_OR_RETURN(OpCounts before, MountOps(nfs));
  RETURN_IF_ERROR(action());
  ASSIGN_OR_RETURN(OpCounts after, MountOps(nfs));
  return Delta(before, after);
}

// Waits for the REMOVEs under way in `dir`, which holds more than the file
// that is going: rmdir takes the rmdir_sem that they hold for read
// (fs/nfs/unlink.c:nfs_call_unlink; fs/nfs/dir.c:nfs_rmdir), and then fails.
absl::Status Settle(std::string_view dir) {
  absl::Status result = BackingUnlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR);
  if (StatusToErrno(result) == ENOTEMPTY) return absl::OkStatus();
  return InternalErrorBuilder()
         << "rmdir of " << dir << " gave " << Describe(result);
}

// The names in `dir`, the client's .nfs ones as ".nfs*".
absl::StatusOr<std::string> Listing(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  for (std::string &name : names) {
    if (absl::StartsWith(name, ".nfs")) name = ".nfs*";
  }
  return absl::StrJoin(names, ",");
}

absl::StatusOr<std::string> Contents(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (!text.ok()) return Describe(text.status());
  return *std::move(text);
}

// M6: an unlink beside a descriptor on a nameless dentry. On a client with
// nothing cached a file opened by handle gets a dentry with no name
// (fs/nfs/export.c:nfs_fh_to_dentry, d_obtain_alias); the unlink makes
// another dentry of the inode, whose count is 1, so fs/nfs/dir.c:nfs_unlink
// does not rename (it does only if d_count(dentry) > 1): the file is removed
// although it is open. What the held descriptor gives then, before and after
// the server restarts.
struct Held {
  std::string name;
  int flags;
  FileDescriptor fd;
};

void NfsFactsTest::PinTheOldHandles(OldHandleCase which,
                                    std::array<const Handle *, 2> handles) {
  constexpr std::string_view kDevice = "/dev/dcfs-scsi/sdb";
  auto [subtree, cold_server, tag] = which;
  const Handle &moved_before = *handles[0];
  const Handle &renamed_before = *handles[1];
  std::string where = cold_server ? "cold_server" : "cold_client";
  std::string cold;
  if (cold_server) {
    ASSERT_THAT(RestartServerWithTheBelowDiskRemounted(kDevice), IsOk());
    ASSERT_OK_AND_ASSIGN(cold, MountExport(NfsClientVersion::kV42));
  } else {
    ASSERT_OK_AND_ASSIGN(cold, Remount(NfsClientVersion::kV42));
  }
  // The handles are of the child file system: its mount is the one to
  // open them on.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mount_fd,
                       BackingOpenat(DirFd::Cwd(), absl::StrCat(cold, "/b"),
                                     O_RDONLY | O_DIRECTORY));
  for (const auto &[name, handle] :
       {std::pair<std::string_view, const Handle &>{"moved", moved_before},
        {"renamed", renamed_before}}) {
    absl::StatusOr<FileDescriptor> opened = handle.Open(mount_fd, O_RDONLY);
    // Stale only where the server has dropped the moved file's dentry and
    // the handle names the old parent: subtree_check, a move into another
    // directory (fs/exportfs/expfs.c:exportfs_decode_fh_raw).
    bool stale = subtree && cold_server && name == "moved";
    Pin(absl::StrCat("model.c.", tag, ".", where, ".old_handle_of_the_", name,
                     "_file"),
        opened.ok() ? absl::StrCat("OK read=", Describe(ReadOneByte(*opened)))
                    : Describe(opened),
        stale ? "ESTALE" : "OK read=OK");
  }
  // Looked up only now: the lookup connects the file in the server's
  // dentry cache, and the handles above are tried against a server that
  // has only the handle to go by.
  if (cold_server) {
    ASSERT_OK_AND_ASSIGN(
        Handle fresh, Handle::Of(absl::StrCat(cold, "/b/h_", tag, "/moved")));
    // With subtree_check the handle holds the parent
    // (fs/nfsd/nfsfh.c:_fh_update): a client that looks the moved file up
    // again gets another handle.
    Pin(absl::StrCat("model.c.", tag,
                     ".handle_of_a_moved_file_after_the_restart_changed"),
        moved_before.SameBytes(fresh) ? "no" : "yes", subtree ? "yes" : "no");
  }
}

absl::StatusOr<std::string> NfsFactsTest::OpenByHandleWithNothingCached(
    NfsClientVersion version, std::string_view options, std::string_view tag,
    std::vector<Held> &held) {
  ASSIGN_OR_RETURN(std::string warm, MountExport(version, options));
  std::vector<Handle> handles;
  for (const Held &h : held) {
    std::string path = absl::StrCat(warm, "/", h.name);
    RETURN_IF_ERROR(WriteFile(path, "hello"));
    ASSIGN_OR_RETURN(Handle handle, Handle::Of(path));
    handles.push_back(std::move(handle));
  }
  ASSIGN_OR_RETURN(std::string cold, Remount(version, options));
  ASSIGN_OR_RETURN(FileDescriptor mount_fd,
                   BackingOpenat(DirFd::Cwd(), cold, O_RDONLY | O_DIRECTORY));
  for (size_t i = 0; i < held.size(); ++i) {
    ASSIGN_OR_RETURN(OpCounts before, MountOps(cold));
    ASSIGN_OR_RETURN(held[i].fd, handles[i].Open(mount_fd, held[i].flags));
    ASSIGN_OR_RETURN(OpCounts after, MountOps(cold));
    EXPECT_GE(CallsOf(Delta(before, after), "GETATTR"), 1u)
        << held[i].name << " " << Describe(Delta(before, after));
    ASSIGN_OR_RETURN(std::string where, WhereIs(held[i].fd));
    Pin(absl::StrCat("m6.", tag, ".", held[i].name, ".link_of_the_open"), where,
        "/");
  }
  return cold;
}

absl::Status UnlinkBesideNamelessDentry(const std::string &nfs,
                                        std::string_view version, Held &held) {
  std::string path = absl::StrCat(nfs, "/", held.name);
  ASSIGN_OR_RETURN(uint64_t silly_before, SillyRenames(nfs));
  ASSIGN_OR_RETURN(OpCounts delta, Measure(nfs, [&] {
                     return BackingUnlinkat(DirFd::Cwd(), path, 0);
                   }));
  ASSIGN_OR_RETURN(uint64_t silly_after, SillyRenames(nfs));
  // The client's own count says the same: no silly rename was made.
  Pin(absl::StrCat("silly.", version, ".", held.name, ".nameless_unlink"),
      absl::StrCat("+", silly_after - silly_before), "+0");
  Fact(absl::StrCat("m6.", version, ".", held.name, ".unlink_ops"),
       Describe(delta));
  EXPECT_EQ(CallsOf(delta, "REMOVE"), 1u) << held.name;
  EXPECT_EQ(CallsOf(delta, "RENAME"), 0u) << held.name;
  // The name is gone and no .nfs name stands in its place.
  ASSIGN_OR_RETURN(std::string listed, Listing(nfs));
  std::vector<std::string_view> names = absl::StrSplit(listed, ',');
  EXPECT_FALSE(absl::c_linear_search(names, held.name)) << listed;
  EXPECT_FALSE(absl::StrContains(listed, ".nfs")) << listed;
  return absl::OkStatus();
}

// What a held descriptor gives after the unlink. The server's open state
// keeps the file for an open descriptor until the server forgets it (a
// restart); nothing else does.
void PinHeldAfterUnlink(const Held &held, std::string_view version,
                        std::string_view when, bool alive) {
  std::string prefix = absl::StrCat("m6.", version, ".", held.name, ".", when);
  absl::StatusOr<struct statx> sx = Fresh(held.fd);
  Pin(absl::StrCat(prefix, ".statx"),
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx),
      alive ? "OK nlink=0" : "ESTALE");
  Pin(absl::StrCat(prefix, ".reopen_read"), Describe(ReopenAndRead(held.fd)),
      "ESTALE");
  if (held.flags != O_PATH) {
    Pin(absl::StrCat(prefix, ".read"), Describe(ReadOneByte(held.fd)),
        alive ? "OK" : "ESTALE");
  }
}

class NfsStackEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { NfsFactsTest::StartStack(); }
  void TearDown() override { NfsFactsTest::StopStack(); }
};

const ::testing::Environment *const kNfsStackEnvironment =
    ::testing::AddGlobalTestEnvironment(new NfsStackEnvironment());

// The cases that need the server to give the client a delegation. After a
// recall it may refuse any by chance (NoRecallYet), so these cases run before
// all others, and nothing is recalled in them before the last that they need.
class NfsDelegationFactsTest : public NfsFactsTest {
 protected:
  void SetUp() override {
    NfsFactsTest::SetUp();
    ASSERT_THAT(NoRecallYet(), IsOk());
  }
};

// The suites run in the order of their first cases, so this one makes the suite
// the first.
TEST_F(NfsDelegationFactsTest, RunBeforeAnyRecall) {
  EXPECT_THAT(NoRecallYet(), IsOk());
}

// Why dcfs gives a removed file a hidden name of its own (russ, 2026-12-25:
// "If the kernel's NFS ever gets proper support for the O_PATH stuff, we
// should get alerted"). The two are the traces of the cases that pin the need.
constexpr std::string_view kNeedForHiddenNames =
    "If NFS keeps a removed file without a name now, dcfs's hidden names of "
    "removed files may no longer be needed: see row F3158. They can go only "
    "when every kernel and every server that dcfs supports does so.";
constexpr std::string_view kNeedForAnOpenFile =
    "This is a file that is open. If only this changed, the server keeps open "
    "files now (OPEN4_RESULT_PRESERVE_UNLINKED), a first sign and no reason "
    "to drop dcfs's hidden names: a holder of an O_PATH descriptor has no "
    "open at the server.";

std::string NeedFor(int flags) {
  if (flags == O_PATH) return std::string(kNeedForHiddenNames);
  return absl::StrCat(kNeedForHiddenNames, " ", kNeedForAnOpenFile);
}

// nfsd's threads are the kernel's own (PF_KTHREAD, include/linux/sched.h; the
// ninth field of /proc/PID/stat), so a server that reads whose request it
// answers finds no system call there, and knows not to look (F1045).
TEST_F(NfsFactsTest, ItsThreadsAreTheKernels) {
  constexpr uint64_t kPfKthread = 0x00200000;
  constexpr size_t kFlagsAfterName = 6;
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory("/proc"));
  int threads = 0;
  for (const std::string &name : names) {
    absl::StatusOr<std::string> stat =
        ReadFileToString(absl::StrCat("/proc/", name, "/stat"));
    // No process's, or of one that went.
    if (!stat.ok() || !absl::StrContains(*stat, "(nfsd) ")) continue;
    ++threads;
    std::vector<std::string_view> fields = absl::StrSplit(
        std::string_view(*stat).substr(stat->rfind(')') + 2), ' ');
    ASSERT_GT(fields.size(), kFlagsAfterName);
    uint64_t flags = 0;
    ASSERT_TRUE(absl::SimpleAtoi(fields[kFlagsAfterName], &flags)) << *stat;
    EXPECT_NE(flags & kPfKthread, 0u) << *stat;
  }
  EXPECT_GT(threads, 0);
}

TEST_F(NfsFactsTest, AnUnlinkBesideANamelessDentryRemovesTheFile) {
  std::vector<Held> held;
  held.push_back({.name = "path", .flags = O_PATH, .fd = {}});
  held.push_back({.name = "open", .flags = O_RDONLY, .fd = {}});
  ASSERT_OK_AND_ASSIGN(
      std::string nfs,
      OpenByHandleWithNothingCached(NfsClientVersion::kV42, "", "v4_2", held));
  for (Held &h : held) {
    SCOPED_TRACE(NeedFor(h.flags));
    ASSERT_THAT(UnlinkBesideNamelessDentry(nfs, "v4_2", h), IsOk());
  }
  for (const Held &h : held) {
    SCOPED_TRACE(NeedFor(h.flags));
    PinHeldAfterUnlink(h, "v4_2", "before_restart", h.flags != O_PATH);
  }
  ASSERT_THAT(RestartServer(), IsOk());
  for (const Held &h : held) {
    SCOPED_TRACE(NeedFor(h.flags));
    PinHeldAfterUnlink(h, "v4_2", "after_restart", false);
  }
}

// M6 where the version changes the answer: NFSv4.1 (the same sessions and open
// by handle as 4.2) and NFSv3 (no open state on the server: its file has
// nothing that keeps it).
TEST_F(NfsFactsTest, AnUnlinkBesideANamelessDentryOnOtherVersions) {
  for (const auto &[version, protocol, options, open_keeps_file] :
       {std::tuple<std::string_view, NfsClientVersion, std::string_view, bool>{
            "v4_1", NfsClientVersion::kV41, "", true},
        {"v3", NfsClientVersion::kV3, "nolock", false}}) {
    std::vector<Held> held;
    held.push_back(
        {.name = absl::StrCat(version, "path"), .flags = O_PATH, .fd = {}});
    held.push_back(
        {.name = absl::StrCat(version, "open"), .flags = O_RDONLY, .fd = {}});
    ASSERT_OK_AND_ASSIGN(
        std::string nfs,
        OpenByHandleWithNothingCached(protocol, options, version, held));
    for (Held &h : held) {
      SCOPED_TRACE(NeedFor(h.flags));
      ASSERT_THAT(UnlinkBesideNamelessDentry(nfs, version, h), IsOk());
    }
    for (const Held &h : held) {
      SCOPED_TRACE(NeedFor(h.flags));
      PinHeldAfterUnlink(h, version, "before_restart",
                         h.flags != O_PATH && open_keeps_file);
    }
  }
}

// Whether the server has given a client a delegation of the file `inode`.
absl::StatusOr<bool> ServerDelegated(uint64_t inode) {
  std::string clients = Outside("/proc/fs/nfsd/clients");
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(clients));
  for (const std::string &client : names) {
    ASSIGN_OR_RETURN(std::string states, ReadFileToString(absl::StrCat(
                                             clients, "/", client, "/states")));
    for (std::string_view line : absl::StrSplit(states, '\n')) {
      if (absl::StrContains(line, absl::StrCat(":", inode, "\"")) &&
          absl::StrContains(line, "type: deleg")) {
        return true;
      }
    }
  }
  return false;
}

// The end of what the server holds of a file for its client, which close(2)
// does not wait for: a READ's end wakes the reader first and lets go of the
// open after that (fs/nfs/read.c:nfs_read_completion, Linux v7.3.9), and the
// last to let go sends the CLOSE. Until the server has closed the file, a
// removed one still answers, with no links. It answers a CLOSE and a
// DELEGRETURN once it has closed the file.
class ServerCloses {
 public:
  ServerCloses() = default;
  ServerCloses(const ServerCloses &) = delete;
  ServerCloses &operator=(const ServerCloses &) = delete;
  ServerCloses(ServerCloses &&) = delete;
  ServerCloses &operator=(ServerCloses &&) = delete;

  // `fd` is of the file.
  absl::Status Start(const FileDescriptor &fd) {
    RETURN_IF_ERROR(NewInstance(kInstance));
    RETURN_IF_ERROR(lines_.Open(kInstance));
    for (std::string_view event :
         {"nfs4_getattr", "nfs4_close", "nfs4_delegreturn_exit"}) {
      RETURN_IF_ERROR(
          Write(TracefsPath(kInstance,
                            absl::StrCat("events/nfs4/", event, "/enable")),
                "1"));
    }
    // A DELEGRETURN is traced with the hash of the file handle alone.
    ASSIGN_OR_RETURN(struct statx sx, Fresh(fd));
    ASSIGN_OR_RETURN(
        std::string line,
        lines_.NextWith(
            {"nfs4_getattr: error=0 ",
             absl::StrFormat(" fileid=%02x:%02x:%d ", sx.stx_dev_major,
                             sx.stx_dev_minor, sx.stx_ino)}));
    size_t handle = line.find(" fhandle=");
    RET_CHECK(handle != std::string::npos) << line;
    handle_ = line.substr(handle, line.find(' ', handle + 1) - handle + 1);
    return absl::OkStatus();
  }

  ~ServerCloses() {
    lines_.Close();
    RemoveInstance(kInstance);
  }

  // Waits for a CLOSE of the file and, if it was `delegated`, the delegation's
  // return, in whatever order.
  absl::Status Wait(bool delegated) {
    bool closed = false;
    bool returned = !delegated;
    while (!closed || !returned) {
      ASSIGN_OR_RETURN(std::string line,
                       lines_.NextWith({": error=0 ", handle_}));
      closed |= absl::StrContains(line, " nfs4_close: ");
      returned |= absl::StrContains(line, " nfs4_delegreturn_exit: ");
    }
    return absl::OkStatus();
  }

 private:
  static constexpr std::string_view kInstance = "server_closes";
  TraceLines lines_;
  std::string handle_;
};

// Pins what a holder of a removed file has: its attributes, with `links`
// links, and its bytes through a new open, or ESTALE for both.
void PinRemovedFile(std::string_view prefix, const FileDescriptor &fd,
                    std::string_view statx, std::string_view reopen) {
  absl::StatusOr<struct statx> sx = Fresh(fd);
  Pin(absl::StrCat(prefix, ".statx"),
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx), statx);
  Pin(absl::StrCat(prefix, ".reopen_read"), Describe(ReopenAndRead(fd)),
      reopen);
}

// The name keeps a removed file, not the protocol. A holder that opened it by
// name has a .nfs name made for it, and works as long as that is there: once
// it is removed on the server, an O_PATH descriptor is of no more use, and an
// open one only for what the server still has open, until it restarts. (With
// no .nfs name, as after an open by handle: the two cases above.) The file is
// made on the server: an OPEN by this client, for a program that wrote it, may
// be what a later server says PRESERVE_UNLINKED to, and the client then makes
// no .nfs name for anybody.
TEST_F(NfsFactsTest, ARemovedFileWithoutANameIsGone) {
  for (const auto &[version, protocol] :
       {std::pair<std::string_view, NfsClientVersion>{"v4_1",
                                                      NfsClientVersion::kV41},
        {"v4_2", NfsClientVersion::kV42}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(protocol));
    std::vector<Held> held;
    for (const auto &[kind, flags] :
         {std::pair<std::string_view, int>{"path", O_PATH},
          {"open", O_RDONLY}}) {
      SCOPED_TRACE(NeedFor(flags));
      std::string name = absl::StrCat(version, "_", kind);
      std::string dir = absl::StrCat(nfs, "/", name);
      std::string at_server = absl::StrCat(ServerDir(), "/", name);
      ASSERT_THAT(MakeFiles(at_server, {"f"}), IsOk());
      std::string file = absl::StrCat(dir, "/f");
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                           BackingOpenat(DirFd::Cwd(), file, flags));
      ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), file, 0), IsOk());
      ASSERT_OK_AND_ASSIGN(Names names, SplitNames(dir));
      Pin(absl::StrCat("need.", name, ".silly_names"),
          absl::StrCat(names.silly.size()), "1");
      for (const std::string &silly : names.silly) {
        ServerCloses closes;
        ASSERT_THAT(closes.Start(fd), IsOk());
        ASSERT_OK_AND_ASSIGN(struct statx sx, Fresh(fd));
        // Open until after the unlink, which recalls a delegation: the client
        // then opens the file at the server before it returns that, so a CLOSE
        // comes whether the server gave an open, a delegation or both.
        ASSERT_OK_AND_ASSIGN(
            FileDescriptor again,
            BackingOpenat(DirFd::Cwd(), ProcFdPath(fd), O_RDONLY));
        ASSERT_OK_AND_ASSIGN(bool delegated, ServerDelegated(sx.stx_ino));
        PinRemovedFile(absl::StrCat("need.", name, ".named"), fd, "OK nlink=1",
                       "OK");
        ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(),
                                    absl::StrCat(at_server, "/", silly), 0),
                    IsOk());
        ASSERT_THAT(again.Close(), IsOk());
        // Else `fd` is itself open.
        if (flags == O_PATH) ASSERT_THAT(closes.Wait(delegated), IsOk());
      }
      PinRemovedFile(absl::StrCat("need.", name, ".nameless"), fd,
                     flags == O_PATH ? "ESTALE" : "OK nlink=0", "ESTALE");
      held.push_back({.name = name, .flags = flags, .fd = std::move(fd)});
    }
    ASSERT_THAT(RestartServer(), IsOk());
    for (const Held &h : held) {
      SCOPED_TRACE(NeedFor(h.flags));
      PinRemovedFile(absl::StrCat("need.", h.name, ".after_restart"), h.fd,
                     "ESTALE", "ESTALE");
    }
  }
}

// A FIFO is opened by the kernel's own operations (fs/inode.c:
// init_special_inode), so the server never hears of the open: whoever has one
// open holds it as an O_PATH descriptor does. A socket's and a device's node
// too.
TEST_F(NfsFactsTest, ARemovedFifoWithoutANameIsGone) {
  SCOPED_TRACE(kNeedForHiddenNames);
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  std::string fifo = absl::StrCat(dir, "/fifo");
  constexpr mode_t kMode = 0600;
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), fifo, S_IFIFO | kMode, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), fifo, O_RDWR | O_NONBLOCK));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), fifo, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(Names names, SplitNames(dir));
  Pin("need.fifo.silly_names", absl::StrCat(names.silly.size()), "1");
  for (const std::string &silly : names.silly) {
    Pin("need.fifo.named.fchmod", Describe(BackingFchmod(held, kMode)), "OK");
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(),
                                absl::StrCat(ServerDir(), "/d/", silly), 0),
                IsOk());
  }
  Pin("need.fifo.nameless.statx", Describe(Fresh(held)), "ESTALE");
  Pin("need.fifo.nameless.fchmod", Describe(BackingFchmod(held, kMode)),
      "ESTALE");
}

struct KernelVersion {
  int major;
  int minor;
};
constexpr KernelVersion kLinux617 = {.major = 6, .minor = 17};
constexpr KernelVersion kLinux618 = {.major = 6, .minor = 18};
constexpr KernelVersion kLinux73 = {.major = 7, .minor = 3};

// Whether the kernel is at least `least`, by its release string.
bool KernelAtLeast(KernelVersion least) {
  absl::StatusOr<std::string> release =
      ReadFileToString("/proc/sys/kernel/osrelease");
  if (!release.ok()) {
    ADD_FAILURE() << "osrelease: " << release.status();
    return false;
  }
  std::vector<std::string_view> parts = absl::StrSplit(
      absl::StripAsciiWhitespace(*release), absl::ByAnyChar(".-"));
  int found_major = 0;
  int found_minor = 0;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &found_major) ||
      !absl::SimpleAtoi(parts[1], &found_minor)) {
    return false;
  }
  return found_major != least.major ? found_major > least.major
                                    : found_minor >= least.minor;
}

// What the version changes in the attributes: the birth time. NFSv4.1 and
// later carry it, with a client from Linux 6.17 (4b5427414749 adds
// NFS_INO_INVALID_BTIME: earlier ones never ask for it); NFSv3 has none.
// nfs_backing_test pins 4.2's.
TEST_F(NfsFactsTest, TheBirthTimeOnOtherVersions) {
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/f"), "hello"), IsOk());
  for (const auto &[version, protocol, options] :
       {std::tuple<std::string_view, NfsClientVersion, std::string_view>{
            "v4_1", NfsClientVersion::kV41, ""},
        {"v3", NfsClientVersion::kV3, "nolock"}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(protocol, options));
    ASSERT_OK_AND_ASSIGN(struct statx sx, Fresh(absl::StrCat(nfs, "/f")));
    bool expected =
        protocol != NfsClientVersion::kV3 && KernelAtLeast(kLinux617);
    Pin(absl::StrCat("m3b.", version, ".btime_in_the_answer"),
        (sx.stx_mask & STATX_BTIME) != 0 ? "yes" : "no",
        expected ? "yes" : "no");
  }
}

// The plain case, with the name's own dentry held: an O_PATH descriptor from
// a path lookup makes d_count(dentry) 2 at the unlink, so the client renames
// the file to .nfs<fileid><counter> and sends REMOVE only when the last user
// of the dentry is gone (fs/nfs/dir.c:nfs_unlink, fs/nfs/unlink.c:
// nfs_complete_unlink from fs/nfs/dir.c:nfs_dentry_iput). The directory
// changes twice: at the rename, and at the deferred REMOVE, which no request
// of the caller makes.
TEST_F(NfsFactsTest,
       AnUnlinkBesideAHeldNameRenamesAndTheParentChangesAtTheClose) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(dir, {"keep", "f"}), IsOk());
  std::string path = absl::StrCat(dir, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), path, O_PATH));
  ASSERT_THAT(AgeTheDirectory(absl::StrCat(ServerDir(), "/d")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx dir_before, Fresh(dir));
  ASSERT_OK_AND_ASSIGN(OpCounts ops_before, MountOps(nfs));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(OpCounts ops_unlinked, MountOps(nfs));
  OpCounts at_unlink = Delta(ops_before, ops_unlinked);
  Fact("m6.rename.unlink_ops", Describe(at_unlink));
  EXPECT_EQ(CallsOf(at_unlink, "RENAME"), 1u);
  EXPECT_EQ(CallsOf(at_unlink, "REMOVE"), 0u);

  ASSERT_OK_AND_ASSIGN(Names names, SplitNames(dir));
  ASSERT_EQ(names.silly.size(), 1u);
  EXPECT_EQ(names.other, std::vector<std::string>{"keep"});
  std::string silly = absl::StrCat(dir, "/", names.silly[0]);
  Pin("m6.rename.rmdir_while_held",
      Describe(BackingUnlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR)), "ENOTEMPTY");
  absl::StatusOr<struct statx> held_stat = Fresh(held);
  Pin("m6.rename.held_statx",
      held_stat.ok() ? absl::StrCat("OK nlink=", held_stat->stx_nlink)
                     : Describe(held_stat),
      "OK nlink=1");

  ASSERT_OK_AND_ASSIGN(struct statx dir_renamed, Fresh(dir));
  Pin("m6.rename.dir_times_moved_by_rename",
      Times(dir_renamed) != Times(dir_before) ? "yes" : "no", "yes");

  ASSERT_THAT(AgeTheDirectory(absl::StrCat(ServerDir(), "/d")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx dir_aged, Fresh(dir));

  // The close: the last user of the dentry goes. close(2) returns after the
  // client has queued the REMOVE (task work runs the dput before the return
  // to user space), which has not been counted yet.
  ASSERT_THAT(held.Close(), IsOk());
  // rmdir takes the directory's rmdir_sem, which the REMOVE holds for read
  // until it is done (fs/nfs/unlink.c:nfs_call_unlink,
  // nfs_async_unlink_release; fs/nfs/dir.c:nfs_rmdir): it returns after the
  // REMOVE, and fails for "keep".
  Pin("m6.rename.rmdir_barrier",
      Describe(BackingUnlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR)), "ENOTEMPTY");
  ASSERT_OK_AND_ASSIGN(struct statx dir_after, Fresh(dir));
  Pin("m6.rename.dir_times_moved_by_close",
      Times(dir_after) != Times(dir_aged) ? "yes" : "no", "yes");
  ASSERT_OK_AND_ASSIGN(Names names_after, SplitNames(dir));
  EXPECT_TRUE(names_after.silly.empty());
  EXPECT_EQ(StatusToErrno(Fresh(silly).status()), ENOENT);
}

// M8: a lookup of the .nfs name after the closing close(2) does not wait for
// the REMOVE it queued. nfs_async_unlink copies only the name and its length
// into data->args.name, so its hash is 0, and nfs_call_unlink files the
// in-lookup alias under that hash (fs/nfs/unlink.c; fs/dcache.c:
// d_alloc_parallel files by name->hash): a lookup with the true hash never
// meets it (v6.12, v6.18, v7.3-rc7 alike). With no time in it: the server's
// disk is frozen, so the REMOVE cannot finish, and a lookup that waited for it
// would never return: that wrong fact is a hang to the guest's limit, which
// nothing without a clock tells from a slow lookup (the log says what waits).
TEST_F(NfsFactsTest, TheLookupOfADotNfsNameDoesNotWaitForTheRemove) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/d");
  // The files are the server's own: the client has none of them open, so
  // holds no delegation of them, and nothing at the close writes to the frozen
  // disk (the DELEGRETURN of Linux 7.3 carries a SETATTR, which would wait for
  // the thaw too).
  ASSERT_THAT(Mkdir(absl::StrCat(ServerDir(), "/d")), IsOk());
  for (std::string_view name : {"f", "keep"}) {
    ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/d/", name), "hello"),
                IsOk());
  }
  std::string path = absl::StrCat(dir, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), path, O_PATH));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(Names names, SplitNames(dir));
  ASSERT_EQ(names.silly.size(), 1u);
  std::string silly = absl::StrCat(dir, "/", names.silly[0]);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
  bool frozen = true;
  absl::Cleanup thaw = [&] {
    if (frozen) EXPECT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  };
  ASSERT_THAT(held.Close(), IsOk());
  // The REMOVE is queued and cannot be done: the name is still there.
  LOG(INFO) << "looking up " << silly << " with the server's disk frozen";
  EXPECT_THAT(Fresh(silly), IsOk());
  ASSERT_OK_AND_ASSIGN(Names while_frozen, SplitNames(dir));
  EXPECT_EQ(while_frozen.silly.size(), 1u);
  ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  frozen = false;
  // rmdir takes the directory's rmdir_sem, which the REMOVE holds for read
  // until it is done (fs/nfs/unlink.c:nfs_call_unlink,
  // nfs_async_unlink_release; fs/nfs/dir.c:nfs_rmdir), so it returns after the
  // REMOVE: the directory is not empty ("keep").
  EXPECT_EQ(StatusToErrno(BackingUnlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR)),
            ENOTEMPTY);
  EXPECT_EQ(StatusToErrno(Fresh(silly).status()), ENOENT);
}

// A program killed in its unlink of a file it has open leaves no .nfs name.
// The client queues the REMOVE of that name before it renames the file to it
// (fs/nfs/unlink.c:nfs_sillyrename), and only the program's wait for the RENAME
// ends with the signal: the RENAME is done, and the REMOVE follows it. The
// server's disk is frozen meanwhile, so the RENAME cannot have ended.
TEST_F(NfsFactsTest, AProgramKilledInItsUnlinkLeavesNoDotNfsName) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  // The server's own files, held by an O_PATH: no delegation to give back.
  std::string at_server = absl::StrCat(ServerDir(), "/killed");
  ASSERT_THAT(MakeFiles(at_server, {"f", "keep"}), IsOk());
  std::string dir = absl::StrCat(nfs, "/killed");
  std::string path = absl::StrCat(dir, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), path, O_PATH));

  static constexpr std::string_view kOperations = "nfsd_operations";
  ASSERT_THAT(NewInstance(kOperations), IsOk());
  TraceLines done;
  absl::Cleanup untrace = [&done] {
    done.Close();
    RemoveInstance(kOperations);
  };
  ASSERT_THAT(done.Open(kOperations), IsOk());
  // An event for each operation of a COMPOUND that nfsd has done.
  ASSERT_THAT(
      Write(TracefsPath(kOperations, "events/nfsd/nfsd_compound_status/enable"),
            "1"),
      IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
  bool frozen = true;
  absl::Cleanup thaw = [&] {
    if (frozen) EXPECT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  };
  {
    // Killed and waited for at the end of the block.
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Background> program,
                         Background::Fork(
                             [&path] {
                               LogIfFailed(
                                   BackingUnlinkat(DirFd::Cwd(), path, 0),
                                   "the case: no RENAME will be sent");
                             },
                             "the unlinking program", SIGKILL));
    ASSERT_THAT(held.Close(), IsOk());
    // An operation before the RENAME, in one COMPOUND with it.
    ASSERT_THAT(done.NextWith({"OP_SAVEFH"}), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string before, Listing(at_server));
  Pin("killed_in_unlink.at_the_kill", before, "f,keep");
  ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  frozen = false;
  ASSERT_THAT(done.NextWith({"OP_REMOVE"}), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string after, Listing(at_server));
  Pin("killed_in_unlink.in_the_end", after, "keep");
}

// The change of a program that was killed is done before its machine, booted
// again, has a session, so nothing the machine reads then is from before it.
// The server says NFS4ERR_DELAY to the new client's CREATE_SESSION while a call
// of the old one's is being done (fs/nfsd/nfs4state.c:nfsd4_create_session,
// mark_client_expired_locked, cl_rpc_users), and refuses the old one's calls
// afterwards, whose session has gone. The disk is frozen, as above.
TEST_F(NfsFactsTest, ABootedClientWaitsForTheOldOnesCalls) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string at_server = absl::StrCat(ServerDir(), "/d");
  ASSERT_THAT(MakeFiles(at_server, {"old"}), IsOk());
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(Fresh(absl::StrCat(dir, "/old")), IsOk());

  static constexpr std::string_view kOperations = "nfsd_booted";
  ASSERT_THAT(NewInstance(kOperations), IsOk());
  TraceLines done;
  absl::Cleanup untrace = [&done] {
    done.Close();
    RemoveInstance(kOperations);
  };
  ASSERT_THAT(done.Open(kOperations), IsOk());
  ASSERT_THAT(
      Write(TracefsPath(kOperations, "events/nfsd/nfsd_compound_status/enable"),
            "1"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
  bool frozen = true;
  absl::Cleanup thaw = [&] {
    if (frozen) EXPECT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  };
  {
    // Killed and waited for at the end of the block.
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<Background> program,
        Background::Fork(
            [&dir] {
              LogIfFailed(
                  BackingRenameat2(DirFd::Cwd(), absl::StrCat(dir, "/old"),
                                   DirFd::Cwd(), absl::StrCat(dir, "/new"), 0),
                  "the case: no RENAME will be sent");
            },
            "the renaming program", SIGKILL));
    ASSERT_THAT(done.NextWith({"OP_SAVEFH"}), IsOk());
  }
  EXPECT_THAT(CreateSessionAfterABoot(), IsOkAndHolds(kNfs4ErrDelay));
  ASSERT_OK_AND_ASSIGN(std::string before, Listing(at_server));
  Pin("booted_client.while_it_waits", before, "old");

  ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
  frozen = false;
  uint32_t answer = kNfs4ErrDelay;
  while (answer == kNfs4ErrDelay) {
    ASSERT_OK_AND_ASSIGN(answer, CreateSessionAfterABoot());
  }
  EXPECT_EQ(answer, 0u);
  ASSERT_OK_AND_ASSIGN(std::string after, Listing(at_server));
  Pin("booted_client.once_it_has_a_session", after, "new");
}

// A make whose answer a soft mount gave up waiting for, and that the server did
// all the same: the client had found the name absent before, and finds it now,
// with every attribute it has cached still good. A LINK drops the dentry before
// its call (fs/nfs/dir.c:nfs_link). A failed MKDIR marks the directory changed
// (fs/nfs/nfs3proc.c:nfs3_do_create, nfs_post_op_update_inode), so that the
// name is asked for again (Linux v6.18). Read, not pinned: NFSv4 shares
// nfs_link, and gives up only once the connection is lost
// (net/sunrpc/clnt.c:rpc_check_timeout), which a frozen disk does not do.
TEST_F(NfsFactsTest, AMakeWhoseAnswerWasLostShowsItsName) {
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/f"), "hello"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor server_disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string nfs,
                       MountExport(NfsClientVersion::kV3,
                                   "soft,timeo=1,retrans=1,actimeo=3600"));
  std::string f = absl::StrCat(nfs, "/f");
  ASSERT_THAT(Fresh(f), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor names, syscalls::inotify_init1(0));
  ASSERT_THAT(syscalls::inotify_add_watch(names, ServerDir(), IN_CREATE),
              IsOk());
  for (std::string_view made : {"mkdir", "link"}) {
    std::string path = absl::StrCat(nfs, "/", made);
    ASSERT_EQ(StatusToErrno(Fresh(path).status()), ENOENT);
    ASSERT_THAT(BackingIoctl<FIFREEZE>(server_disk, 0), IsOk());
    absl::Status failed =
        made == "mkdir" ? Mkdir(path)
                        : BackingLinkat(DirFd::Cwd(), f, DirFd::Cwd(), path, 0);
    ASSERT_THAT(BackingIoctl<FITHAW>(server_disk, 0), IsOk());
    Pin(absl::StrCat("lost_answer.", made), Describe(failed), "EIO");
    // Returns once the server's thread, which goes on now, has made the name.
    std::array<char, kPage> event = {};
    ASSERT_THAT(BackingRead(names, event.data(), event.size()), IsOk());
    ASSERT_THAT(Fresh(absl::StrCat(ServerDir(), "/", made)), IsOk());
    Pin(absl::StrCat("lost_answer.", made, ".stat"),
        Describe(BackingStatx(DirFd::Cwd(), path, 0, STATX_TYPE)), "OK");
  }
}

// A shared read-only mapping of the start of a file, unmapped when it goes (a
// failed ASSERT leaves no mapping to keep a mount busy).
class Mapping {
 public:
  static absl::StatusOr<Mapping> Of(const FileDescriptor &fd, size_t length,
                                    int prot = PROT_READ) {
    ASSIGN_OR_RETURN(void *address,
                     syscalls::mmap(nullptr, length, prot, MAP_SHARED, fd, 0));
    return Mapping(address, length);
  }
  Mapping(Mapping &&other) noexcept
      : address_(std::exchange(other.address_, nullptr)),
        length_(other.length_) {}
  Mapping &operator=(Mapping &&) = delete;
  Mapping(const Mapping &) = delete;
  Mapping &operator=(const Mapping &) = delete;
  // NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
  ~Mapping() {
    if (address_ != nullptr) EXPECT_THAT(Unmap(), IsOk());
  }

  char FirstByte() const { return *static_cast<const char *>(address_); }
  std::span<char> Data() {
    return SpanOf(static_cast<char *>(address_), length_);
  }
  absl::Status Sync() { return syscalls::msync(address_, length_, MS_SYNC); }
  absl::Status Unmap() {
    return syscalls::munmap(std::exchange(address_, nullptr), length_);
  }

 private:
  Mapping(void *absl_nonnull address, size_t length)
      : address_(address), length_(length) {}
  void *absl_nullable address_;
  size_t length_;
};

// A holder of the file at `path`, other than the descriptor of the name: an
// O_PATH descriptor, an open one, or a mapping that outlives its descriptor.
struct Holder {
  FileDescriptor fd;
  std::optional<Mapping> mapping;
};

absl::StatusOr<Holder> HoldFile(std::string_view kind, std::string_view path) {
  Holder holder;
  if (kind == "path") {
    ASSIGN_OR_RETURN(holder.fd, BackingOpenat(DirFd::Cwd(), path, O_PATH));
    return holder;
  }
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  if (kind == "open") {
    holder.fd = std::move(fd);
    return holder;
  }
  ASSIGN_OR_RETURN(Mapping mapping, Mapping::Of(fd, kPage));
  holder.mapping.emplace(std::move(mapping));
  return holder;
}

absl::Status ReleaseHolder(Holder &holder) {
  if (holder.mapping.has_value()) {
    absl::Status unmapped = holder.mapping->Unmap();
    holder.mapping.reset();
    return unmapped;
  }
  return holder.fd.Close();
}

// A rename of the .nfs name of a held file to another directory is refused:
// EBUSY from the VFS (fs/namei.c:may_delete, for a dentry with
// DCACHE_NFSFS_RENAMED), before the client is asked. The close changes d, as
// the REMOVE does.
absl::Status MoveASillyName(const std::string &nfs, std::string_view server_dir,
                            std::string_view kind) {
  std::string tag = absl::StrCat("model.", kind);
  std::string d = absl::StrCat(nfs, "/d_", kind);
  std::string h = absl::StrCat(nfs, "/h_", kind);
  RETURN_IF_ERROR(MakeFiles(d, {"keep", "f"}));
  RETURN_IF_ERROR(MakeFiles(h, {"keep"}));
  ASSIGN_OR_RETURN(Holder holder, HoldFile(kind, absl::StrCat(d, "/f")));
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"), 0));
  ASSIGN_OR_RETURN(Names names, SplitNames(d));
  if (names.silly.size() != 1) {
    return InternalErrorBuilder() << "no .nfs name in " << d;
  }
  RETURN_IF_ERROR(AgeTheDirectory(absl::StrCat(server_dir, "/d_", kind)));
  ASSIGN_OR_RETURN(struct statx d_before, Fresh(d));
  absl::Status renamed =
      BackingRenameat2(DirFd::Cwd(), absl::StrCat(d, "/", names.silly[0]),
                       DirFd::Cwd(), absl::StrCat(h, "/x"), 0);
  Pin(absl::StrCat(tag, ".rename_to_h"), Describe(renamed), "EBUSY");
  ASSIGN_OR_RETURN(std::string d_while, Listing(d));
  ASSIGN_OR_RETURN(std::string h_while, Listing(h));
  Pin(absl::StrCat(tag, ".d_while_held"), d_while, ".nfs*,keep");
  Pin(absl::StrCat(tag, ".h_while_held"), h_while, "keep");
  ASSIGN_OR_RETURN(struct statx d_renamed, Fresh(d));
  RETURN_IF_ERROR(AgeTheDirectory(absl::StrCat(server_dir, "/d_", kind)));
  ASSIGN_OR_RETURN(struct statx d_aged, Fresh(d));
  RETURN_IF_ERROR(ReleaseHolder(holder));
  RETURN_IF_ERROR(Settle(d));
  ASSIGN_OR_RETURN(std::string d_after, Listing(d));
  ASSIGN_OR_RETURN(struct statx d_final, Fresh(d));
  Pin(absl::StrCat(tag, ".d_after_close"), d_after, "keep");
  // The refused rename changes nothing; the close does, in d.
  Pin(absl::StrCat(tag, ".d_times_moved_by_the_rename"),
      Times(d_renamed) != Times(d_before) ? "yes" : "no", "no");
  Pin(absl::StrCat(tag, ".d_times_moved_by_the_close"),
      Times(d_final) != Times(d_aged) ? "yes" : "no", "yes");
  return absl::OkStatus();
}

// (a): see MoveASillyName; one holder is enough, the scheme does not move
// .nfs names.
TEST_F(NfsFactsTest, ARenameOfADotNfsNameToAnotherDirectory) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_THAT(MoveASillyName(nfs, ServerDir(), "path"), IsOk());
}

// (c): the rename of a held file that is not removed, into another
// directory: the calls it makes, the names, and whether the handle taken
// before and the descriptors still work. The client's cache answers for the
// held inode, so the old handle is tried again on a cold client below.
TEST_F(NfsFactsTest, ARenameOfAHeldFileIntoAnotherDirectory) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  std::string h = absl::StrCat(nfs, "/h");
  ASSERT_THAT(MakeFiles(d, {"keep", "f"}), IsOk());
  ASSERT_THAT(MakeFiles(h, {"keep"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), absl::StrCat(d, "/f"), O_PATH));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor open_held,
      BackingOpenat(DirFd::Cwd(), absl::StrCat(d, "/f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(OpCounts delta, Measure(nfs, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(d, "/f"), DirFd::Cwd(),
                             absl::StrCat(h, "/f"), 0);
                       }));
  // A DELEGRETURN may come first, or a directory delegation's recall.
  EXPECT_EQ(CallsOf(delta, "RENAME"), 1u) << Describe(delta);
  EXPECT_EQ(CallsOf(delta, "REMOVE"), 0u) << Describe(delta);
  ASSERT_OK_AND_ASSIGN(std::string d_names, Listing(d));
  ASSERT_OK_AND_ASSIGN(std::string h_names, Listing(h));
  Pin("model.c.names_d", d_names, "keep");
  Pin("model.c.names_h", h_names, "f,keep");
  absl::StatusOr<struct statx> sx = Fresh(held);
  Pin("model.c.held_o_path_statx",
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx),
      "OK nlink=1");
  Pin("model.c.held_open_read", Describe(ReadOneByte(open_held)), "OK");
  Pin("model.c.reopen_of_o_path", Describe(ReopenAndRead(held)), "OK");
}

// (c), the old handle: a file moved to another directory, then every
// descriptor closed and the export mounted again, so that nothing of the file
// is cached; the handle taken before the move is opened. With subtree_check
// the handle holds the parent (fs/nfsd/nfsfh.c:_fh_update), which the move
// changes; without it the handle does not.
TEST_F(NfsFactsTest, TheOldHandleOfAMovedFileOnAColdClient) {
  // The files are on the second disk, a file system below the export, which
  // is mounted on the client as an automounted child (crossmnt) and which the
  // cold server case takes out and mounts again.
  constexpr std::string_view kDevice = "/dev/dcfs-scsi/sdb";
  ASSERT_THAT(MountBelow(kDevice, "b"), IsOk());
  ASSERT_THAT(Export(",crossmnt"), IsOk());
  for (bool subtree : {false, true}) {
    std::string tag = subtree ? "subtree_check" : "no_subtree_check";
    if (subtree) ASSERT_THAT(ExportWithSubtreeCheck(",crossmnt"), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string export_line, ExportLine());
    EXPECT_EQ(absl::StrContains(export_line, "no_subtree_check"), !subtree)
        << export_line;
    ASSERT_OK_AND_ASSIGN(std::string nfs,
                         subtree ? Remount(NfsClientVersion::kV42)
                                 : MountExport(NfsClientVersion::kV42));
    std::string d = absl::StrCat(nfs, "/b/d_", tag);
    std::string h = absl::StrCat(nfs, "/b/h_", tag);
    ASSERT_THAT(MakeFiles(d, {"keep", "moved", "renamed"}), IsOk());
    ASSERT_THAT(MakeFiles(h, {"keep"}), IsOk());
    ASSERT_OK_AND_ASSIGN(Handle moved_before,
                         Handle::Of(absl::StrCat(d, "/moved")));
    ASSERT_OK_AND_ASSIGN(Handle renamed_before,
                         Handle::Of(absl::StrCat(d, "/renamed")));
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), absl::StrCat(d, "/moved"),
                                 DirFd::Cwd(), absl::StrCat(h, "/moved"), 0),
                IsOk());
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), absl::StrCat(d, "/renamed"),
                                 DirFd::Cwd(), absl::StrCat(d, "/again"), 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(Handle moved_after,
                         Handle::Of(absl::StrCat(h, "/moved")));
    ASSERT_OK_AND_ASSIGN(Handle renamed_after,
                         Handle::Of(absl::StrCat(d, "/again")));
    // The client has the file's handle from its first lookup: a move changes
    // nothing it says.
    Pin(absl::StrCat("model.c.", tag, ".handle_of_a_moved_file_changed"),
        moved_before.SameBytes(moved_after) ? "no" : "yes", "no");
    Pin(absl::StrCat("model.c.", tag, ".handle_of_a_renamed_file_changed"),
        renamed_before.SameBytes(renamed_after) ? "no" : "yes", "no");
    for (bool cold_server : {false, true}) {
      ASSERT_NO_FATAL_FAILURE(PinTheOldHandles(
          {.subtree = subtree, .cold_server = cold_server, .tag = tag},
          {&moved_before, &renamed_before}));
    }
  }
}

// B3: a rename over a file that is held. The client renames the held file to
// a .nfs name first and then renames the new one over the name: two RENAMEs
// and a .nfs name, for an O_PATH, an open or a mapping hold of the name's
// dentry (fs/nfs/dir.c:nfs_rename, nfs_sillyrename of the replaced file). A
// file held through a nameless dentry only is replaced in place: one RENAME,
// no .nfs name, and the descriptor gets ESTALE.
TEST_F(NfsFactsTest, ARenameOverAFileThatIsHeld) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  for (std::string_view kind : {"path", "open", "mapping"}) {
    std::string d = absl::StrCat(nfs, "/d_", kind);
    ASSERT_THAT(MakeFiles(d, {"keep", "f"}), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(d, "/g"), "new"), IsOk());
    ASSERT_OK_AND_ASSIGN(Holder holder, HoldFile(kind, absl::StrCat(d, "/f")));
    ASSERT_OK_AND_ASSIGN(OpCounts delta, Measure(nfs, [&] {
                           return BackingRenameat2(
                               DirFd::Cwd(), absl::StrCat(d, "/g"),
                               DirFd::Cwd(), absl::StrCat(d, "/f"), 0);
                         }));
    Pin(absl::StrCat("model.b3.", kind, ".renames"),
        absl::StrCat(CallsOf(delta, "RENAME"), " renames, ",
                     CallsOf(delta, "REMOVE"), " removes"),
        "2 renames, 0 removes");
    ASSERT_OK_AND_ASSIGN(std::string listed, Listing(d));
    Pin(absl::StrCat("model.b3.", kind, ".listing_while_held"), listed,
        ".nfs*,f,keep");
    Pin(absl::StrCat("model.b3.", kind, ".new_name_holds"),
        *Contents(absl::StrCat(d, "/f")), "new");
    if (holder.mapping.has_value()) {
      EXPECT_EQ(holder.mapping->FirstByte(), 'h');
    } else {
      Pin(absl::StrCat("model.b3.", kind, ".held_file_reads"),
          Describe(ReopenAndRead(holder.fd)), "OK");
    }
    ASSERT_THAT(ReleaseHolder(holder), IsOk());
    ASSERT_THAT(Settle(d), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string after, Listing(d));
    Pin(absl::StrCat("model.b3.", kind, ".listing_after_release"), after,
        "f,keep");
  }

  std::string d = absl::StrCat(nfs, "/d_nameless");
  ASSERT_THAT(MakeFiles(d, {"keep", "f"}), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(d, "/g"), "new"), IsOk());
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(absl::StrCat(d, "/f")));
  ASSERT_OK_AND_ASSIGN(std::string cold, Remount(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::Cwd(), cold, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor nameless, handle.Open(mount_fd, O_PATH));
  std::string cold_d = absl::StrCat(cold, "/d_nameless");
  ASSERT_OK_AND_ASSIGN(OpCounts delta, Measure(cold, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(cold_d, "/g"),
                             DirFd::Cwd(), absl::StrCat(cold_d, "/f"), 0);
                       }));
  Pin("model.b3.nameless.renames",
      absl::StrCat(CallsOf(delta, "RENAME"), " renames, ",
                   CallsOf(delta, "REMOVE"), " removes"),
      "1 renames, 0 removes");
  ASSERT_OK_AND_ASSIGN(std::string listed, Listing(cold_d));
  Pin("model.b3.nameless.listing", listed, "f,keep");
  Pin("model.b3.nameless.held_statx", Describe(Fresh(nameless)), "ESTALE");
}

// (d), (e): a name replaced by a rename (or removed) with nobody holding the
// file: the calls, and whether a .nfs name appears, with a second link to
// the file (d) and with the handle of an earlier open by handle, since closed
// (e).
TEST_F(NfsFactsTest, ARenameOverAFileNobodyHolds) {
  ASSERT_OK_AND_ASSIGN(std::string warm, MountExport(NfsClientVersion::kV42));
  std::string nfs = warm;
  std::string d = absl::StrCat(nfs, "/d");
  std::string h = absl::StrCat(nfs, "/h");
  ASSERT_THAT(MakeFiles(d, {"keep", "f", "g", "u", "v", "w"}), IsOk());
  ASSERT_THAT(MakeFiles(h, {"keep"}), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(d, "/g"), "new"), IsOk());
  // (d) f also has a link in h; g replaces f.
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), absl::StrCat(d, "/f"), DirFd::Cwd(),
                            absl::StrCat(h, "/x"), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(OpCounts over_link, Measure(nfs, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(d, "/g"), DirFd::Cwd(),
                             absl::StrCat(d, "/f"), 0);
                       }));
  // The replaced name is not held, so the client renames in place: one RENAME
  // (a DELEGRETURN of the file first, if it held a delegation), no .nfs name.
  EXPECT_EQ(CallsOf(over_link, "RENAME"), 1u) << Describe(over_link);
  EXPECT_EQ(CallsOf(over_link, "REMOVE"), 0u);
  ASSERT_THAT(Settle(d), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string d_names, Listing(d));
  Pin("model.d.names_in_d", d_names, "f,keep,u,v,w");
  Pin("model.d.content_of_the_other_link", *Contents(absl::StrCat(h, "/x")),
      "hello");
  Pin("model.d.content_of_the_new_f", *Contents(absl::StrCat(d, "/f")), "new");

  // (e) nobody holds u (never opened), v and w (opened by handle on a client
  // with nothing cached, and closed: the nameless dentry stays cached).
  ASSERT_OK_AND_ASSIGN(Handle v_handle, Handle::Of(absl::StrCat(d, "/v")));
  ASSERT_OK_AND_ASSIGN(Handle w_handle, Handle::Of(absl::StrCat(d, "/w")));
  ASSERT_OK_AND_ASSIGN(nfs, Remount(NfsClientVersion::kV42));
  d = absl::StrCat(nfs, "/d");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor mount_fd,
        BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor v_open,
                         v_handle.Open(mount_fd, O_PATH));
    ASSERT_OK_AND_ASSIGN(FileDescriptor w_open,
                         w_handle.Open(mount_fd, O_PATH));
    ASSERT_THAT(v_open.Close(), IsOk());
    ASSERT_THAT(w_open.Close(), IsOk());
  }
  for (std::string_view name : {"u", "v"}) {
    ASSERT_THAT(AgeTheDirectory(absl::StrCat(ServerDir(), "/d")), IsOk());
    ASSERT_OK_AND_ASSIGN(struct statx before, Fresh(d));
    ASSERT_OK_AND_ASSIGN(OpCounts removed, Measure(nfs, [&] {
                           return BackingUnlinkat(
                               DirFd::Cwd(), absl::StrCat(d, "/", name), 0);
                         }));
    EXPECT_EQ(CallsOf(removed, "REMOVE"), 1u) << name << Describe(removed);
    EXPECT_EQ(CallsOf(removed, "RENAME"), 0u) << name;
    ASSERT_THAT(Settle(d), IsOk());
    ASSERT_OK_AND_ASSIGN(struct statx after, Fresh(d));
    Pin(absl::StrCat("model.e.times_moved_by_unlink_of_", name),
        Times(before) != Times(after) ? "yes" : "no", "yes");
    ASSERT_OK_AND_ASSIGN(std::string listed, Listing(d));
    EXPECT_FALSE(absl::StrContains(listed, ".nfs")) << listed;
  }
  // The rename over a file nobody holds, one with a handle opened and closed.
  ASSERT_THAT(WriteFile(absl::StrCat(d, "/y"), "y"), IsOk());
  ASSERT_OK_AND_ASSIGN(OpCounts over_w, Measure(nfs, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(d, "/y"), DirFd::Cwd(),
                             absl::StrCat(d, "/w"), 0);
                       }));
  EXPECT_EQ(CallsOf(over_w, "RENAME"), 1u) << Describe(over_w);
  EXPECT_EQ(CallsOf(over_w, "REMOVE"), 0u);
  ASSERT_THAT(Settle(d), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string final_names, Listing(d));
  Pin("model.e.names_in_d_at_the_end", final_names, "f,keep,w");
}

// What a program that has a file with the names d/b and e/c open sees of the
// two directories in the end, on `root`, whose directories are those at
// `server`.
struct TwoNames {
  std::string_view tag;
  std::string root;
  std::string server;
  bool opened_by_b = false;
  // Whether d/b's removal leaves a name there, until the close.
  bool keeps = false;
};

absl::StatusOr<bool> TimesMove(const TwoNames &c, std::string_view name,
                               absl::FunctionRef<absl::Status()> action) {
  std::string dir = absl::StrCat(c.root, "/", name);
  RETURN_IF_ERROR(AgeTheDirectory(absl::StrCat(c.server, "/", name)));
  ASSIGN_OR_RETURN(struct statx before, Fresh(dir));
  RETURN_IF_ERROR(action());
  ASSIGN_OR_RETURN(struct statx after, Fresh(dir));
  return Times(before) != Times(after);
}

absl::Status SeeTwoNames(const TwoNames &c) {
  auto at = [&c](std::string_view name) {
    return absl::StrCat(c.root, "/", c.tag, "_", name);
  };
  std::string d = absl::StrCat(c.tag, "_d");
  std::string gone = at("gone");
  RETURN_IF_ERROR(MakeFiles(at("d"), {"keep", "b"}));
  RETURN_IF_ERROR(MakeFiles(gone, {"b"}));
  RETURN_IF_ERROR(MakeFiles(at("e"), {"keep"}));
  std::string c_name = absl::StrCat(at("e"), "/c");
  std::string other = absl::StrCat(at("e"), "/other");
  std::string b_name = absl::StrCat(at("d"), "/b");
  std::string b_gone = absl::StrCat(gone, "/b");
  RETURN_IF_ERROR(BackingLinkat(DirFd::Cwd(), b_name, DirFd::Cwd(), c_name, 0));
  RETURN_IF_ERROR(BackingLinkat(DirFd::Cwd(), b_gone, DirFd::Cwd(), other, 0));
  ASSIGN_OR_RETURN(
      FileDescriptor in_d,
      BackingOpenat(DirFd::Cwd(), c.opened_by_b ? b_name : c_name, O_RDONLY));
  ASSIGN_OR_RETURN(
      FileDescriptor in_gone,
      BackingOpenat(DirFd::Cwd(), c.opened_by_b ? b_gone : other, O_RDONLY));
  auto pin = [&c](std::string_view what, std::string_view got,
                  std::string_view want) {
    Pin(absl::StrCat("two_names.", c.tag, ".", what), got, want);
  };
  auto yes_no = [](bool yes) -> std::string_view { return yes ? "yes" : "no"; };

  RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), b_name, 0));
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), b_gone, 0));
  ASSIGN_OR_RETURN(std::string left, Listing(at("d")));
  pin("listing_while_open", left, c.keeps ? ".nfs*,keep" : "keep");
  ASSIGN_OR_RETURN(struct statx open, Fresh(c_name));
  pin("links_while_open", absl::StrCat(open.stx_nlink), c.keeps ? "2" : "1");
  pin("rmdir_while_open",
      Describe(BackingUnlinkat(DirFd::Cwd(), gone, AT_REMOVEDIR)),
      c.keeps ? "ENOTEMPTY" : "OK");
  ASSIGN_OR_RETURN(bool by_close, TimesMove(c, d, [&]() -> absl::Status {
                     RETURN_IF_ERROR(in_d.Close());
                     return Settle(at("d"));
                   }));
  RETURN_IF_ERROR(in_gone.Close());
  pin("d_moved_by_the_close", yes_no(by_close), yes_no(c.keeps));
  if (c.keeps) {
    pin("rmdir_after_the_close",
        Describe(BackingUnlinkat(DirFd::Cwd(), gone, AT_REMOVEDIR)), "OK");
  }
  // The last name goes, in the other directory; a program has the file open by
  // that one only.
  ASSIGN_OR_RETURN(FileDescriptor again,
                   BackingOpenat(DirFd::Cwd(), c_name, O_RDONLY));
  ASSIGN_OR_RETURN(bool by_last, TimesMove(c, d, [&]() -> absl::Status {
                     RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), c_name, 0));
                     RETURN_IF_ERROR(again.Close());
                     return Settle(at("e"));
                   }));
  pin("d_moved_by_the_last_name", yes_no(by_last), "no");
  return absl::OkStatus();
}

// A file with a name in each of two directories, one of them removed while a
// program has the file open: what the directory shows, whether an rmdir takes
// it, and which of the later steps move its times. The client keeps the name
// only for who opened the file by it (fs/nfs/dir.c:nfs_unlink), the server's
// own file system never. Once that program has closed the file, the removal of
// the other name moves no times of the first one's directory on either.
TEST_F(NfsFactsTest, ANameIsKeptInItsDirectoryForWhoOpenedItAlone) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  for (const TwoNames &c :
       {TwoNames{.tag = "nfs_by_b",
                 .root = nfs,
                 .server = ServerDir(),
                 .opened_by_b = true,
                 .keeps = true},
        TwoNames{.tag = "nfs_by_c", .root = nfs, .server = ServerDir()},
        TwoNames{.tag = "local_by_b",
                 .root = ServerDir(),
                 .server = ServerDir(),
                 .opened_by_b = true},
        TwoNames{
            .tag = "local_by_c", .root = ServerDir(), .server = ServerDir()}}) {
    SCOPED_TRACE(c.tag);
    ASSERT_THAT(SeeTwoNames(c), IsOk());
  }
}

// What a removal did, by the client's own count: the silly renames the mount
// counted across `action`, and whether `dir` has a .nfs name after it.
absl::StatusOr<std::string> RemovalOutcomeBy(
    absl::FunctionRef<absl::StatusOr<uint64_t>()> count, std::string_view dir,
    absl::FunctionRef<absl::Status()> action) {
  ASSIGN_OR_RETURN(uint64_t before, count());
  ASSIGN_OR_RETURN(Names names_before, SplitNames(dir));
  RETURN_IF_ERROR(action());
  ASSIGN_OR_RETURN(uint64_t after, count());
  ASSIGN_OR_RETURN(Names names, SplitNames(dir));
  // A .nfs name that was not there before the action: one that an earlier
  // removal made may go meanwhile, which says nothing of this one.
  bool made = absl::c_any_of(names.silly, [&](const std::string &name) {
    return !absl::c_linear_search(names_before.silly, name);
  });
  return absl::StrCat("count+", after - before,
                      " silly_name=", made ? "new" : "no");
}

absl::StatusOr<std::string> RemovalOutcome(
    std::string_view mount, std::string_view dir,
    absl::FunctionRef<absl::Status()> action) {
  return RemovalOutcomeBy([&] { return SillyRenames(mount); }, dir, action);
}

// A file nobody has open: an unlink, and a rename over another, make no
// silly rename.
absl::Status PinUnheldRemovals(const std::string &nfs,
                               std::string_view version) {
  std::string d = absl::StrCat(nfs, "/unheld_", version);
  RETURN_IF_ERROR(MakeFiles(d, {"keep", "f", "g", "h"}));
  ASSIGN_OR_RETURN(std::string unlinked, RemovalOutcome(nfs, d, [&] {
                     return BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"),
                                            0);
                   }));
  Pin(absl::StrCat("silly.", version, ".unlink_of_a_file_nobody_holds"),
      unlinked, "count+0 silly_name=no");
  ASSIGN_OR_RETURN(std::string renamed, RemovalOutcome(nfs, d, [&] {
                     return BackingRenameat2(
                         DirFd::Cwd(), absl::StrCat(d, "/h"), DirFd::Cwd(),
                         absl::StrCat(d, "/g"), 0);
                   }));
  Pin(absl::StrCat("silly.", version, ".rename_over_a_file_nobody_holds"),
      renamed, "count+0 silly_name=no");
  return absl::OkStatus();
}

// A file held, by an O_PATH descriptor, an open one or a mapping of the
// name's dentry: an unlink and a rename over it each make one silly rename
// (the rename's second RENAME is the new name's).
absl::Status PinHeldRemovals(const std::string &nfs, std::string_view version,
                             std::string_view kind) {
  std::string d = absl::StrCat(nfs, "/held_", version, "_", kind);
  RETURN_IF_ERROR(MakeFiles(d, {"keep", "f", "g"}));
  ASSIGN_OR_RETURN(Holder unlink_holder, HoldFile(kind, absl::StrCat(d, "/f")));
  ASSIGN_OR_RETURN(std::string unlinked, RemovalOutcome(nfs, d, [&] {
                     return BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"),
                                            0);
                   }));
  Pin(absl::StrCat("silly.", version, ".unlink_of_a_file_held_by_", kind),
      unlinked, "count+1 silly_name=new");
  RETURN_IF_ERROR(ReleaseHolder(unlink_holder));
  RETURN_IF_ERROR(Settle(d));

  std::string e = absl::StrCat(nfs, "/over_", version, "_", kind);
  RETURN_IF_ERROR(MakeFiles(e, {"keep", "f"}));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(e, "/g"), "new"));
  ASSIGN_OR_RETURN(Holder rename_holder, HoldFile(kind, absl::StrCat(e, "/f")));
  ASSIGN_OR_RETURN(std::string renamed, RemovalOutcome(nfs, e, [&] {
                     return BackingRenameat2(
                         DirFd::Cwd(), absl::StrCat(e, "/g"), DirFd::Cwd(),
                         absl::StrCat(e, "/f"), 0);
                   }));
  Pin(absl::StrCat("silly.", version, ".rename_over_a_file_held_by_", kind),
      renamed, "count+1 silly_name=new");
  RETURN_IF_ERROR(ReleaseHolder(rename_holder));
  return Settle(e);
}

// The file held by open_by_handle_at on a client that already has the name's
// dentry: the descriptor is on that dentry, so it is a held name. (On a client
// with nothing cached it is on a nameless dentry, and the unlink makes no
// silly rename: AnUnlinkBesideANamelessDentryRemovesTheFile.)
absl::Status PinWarmHandleRemoval(const std::string &nfs,
                                  std::string_view version) {
  std::string d = absl::StrCat(nfs, "/warm_handle_", version);
  RETURN_IF_ERROR(MakeFiles(d, {"keep", "f"}));
  ASSIGN_OR_RETURN(Handle handle, Handle::Of(absl::StrCat(d, "/f")));
  ASSIGN_OR_RETURN(FileDescriptor mount_fd,
                   BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor held, handle.Open(mount_fd, O_RDONLY));
  ASSIGN_OR_RETURN(std::string where, WhereIs(held));
  Pin(absl::StrCat("silly.", version, ".warm_handle_descriptor_is_at"),
      absl::EndsWith(where, "/f") ? "the name" : where, "the name");
  ASSIGN_OR_RETURN(std::string unlinked, RemovalOutcome(nfs, d, [&] {
                     return BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"),
                                            0);
                   }));
  Pin(absl::StrCat("silly.", version,
                   ".unlink_of_a_file_held_by_a_warm_handle"),
      unlinked, "count+1 silly_name=new");
  RETURN_IF_ERROR(held.Close());
  return Settle(d);
}

// The count of silly renames in the mount's block of /proc/self/mountstats
// (NFSIOS_SILLYRENAME, the 22nd number of "events:") is what dcfs reads to
// know that a removal made no .nfs name: a file nobody holds is removed or
// replaced with no silly rename; a held one, by any of the descriptors, with
// exactly one. The line of the same shape on all of the versions. Nothing in
// knfsd sets NFS4_OPEN_RESULT_PRESERVE_UNLINKED (fs/nfs/nfs4proc.c sets
// NFS_INO_PRESERVE_UNLINKED only for it; fs/nfsd has no such flag), so
// nfs_unlink's skip of the silly rename (fs/nfs/dir.c) never applies: the held
// cases here, on NFSv4.2 and 4.1, show it.
TEST_F(NfsFactsTest, TheSillyRenameCountSaysWhetherARemovalMadeANfsName) {
  for (const auto &[version, protocol, options] :
       {std::tuple<std::string_view, NfsClientVersion, std::string_view>{
            "v4_2", NfsClientVersion::kV42, ""},
        {"v4_1", NfsClientVersion::kV41, ""},
        {"v3", NfsClientVersion::kV3, "nolock"}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(protocol, options));
    ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> events, MountEvents(nfs));
    Pin(absl::StrCat("silly.", version, ".numbers_in_the_events_line"),
        absl::StrCat(events.size()), absl::StrCat(kEventCounters));
    ASSERT_THAT(PinUnheldRemovals(nfs, version), IsOk());
    for (std::string_view kind : {"path", "open", "mapping"}) {
      ASSERT_THAT(PinHeldRemovals(nfs, version, kind), IsOk());
    }
    ASSERT_THAT(PinWarmHandleRemoval(nfs, version), IsOk());
  }
}

// The count in the block of the original mount when the removal goes through
// a detached clone of it (open_tree, as dcfs does), with another mount on
// top of the original's path, and once the original is unmounted: no block.
TEST_F(NfsFactsTest, TheSillyRenameCountThroughACloneOfTheMount) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f", "g", "h", "k", "m"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::Cwd(), nfs, 1 /* OPEN_TREE_CLONE */));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(clone.Close(), IsOk());
  std::string through = absl::StrCat(ProcFdPath(root), "/d");

  ASSERT_OK_AND_ASSIGN(std::string unheld, RemovalOutcome(nfs, through, [&] {
                         return BackingUnlinkat(root, "d/f", 0);
                       }));
  Pin("silly.clone.unlink_of_a_file_nobody_holds", unheld,
      "count+0 silly_name=no");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_g,
                       BackingOpenat(root, "d/g", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string held, RemovalOutcome(nfs, through, [&] {
                         return BackingUnlinkat(root, "d/g", 0);
                       }));
  Pin("silly.clone.unlink_of_a_held_file", held, "count+1 silly_name=new");

  // dcfs mounts its own file system on the source's path: another mount on
  // top of the original's.
  ASSERT_THAT(BackingMount("tmpfs", nfs, "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup uncover = [&] { EXPECT_THAT(BackingUmount2(nfs, 0), IsOk()); };
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_k,
                       BackingOpenat(root, "d/k", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string covered, RemovalOutcome(nfs, through, [&] {
                         return BackingUnlinkat(root, "d/k", 0);
                       }));
  Pin("silly.clone.unlink_of_a_held_file_under_another_mount", covered,
      "count+1 silly_name=new");
  std::move(uncover).Invoke();
  ASSERT_THAT(held_g.Close(), IsOk());
  ASSERT_THAT(held_k.Close(), IsOk());

  // The original unmounted while the clone lives: its block is gone, and the
  // clone still removes.
  ASSERT_THAT(UnmountAll(), IsOk());
  Pin("silly.clone.block_of_the_unmounted_original",
      absl::IsNotFound(SillyRenames(nfs).status()) ? "none" : "there", "none");
  Pin("silly.clone.unlink_after_the_original_is_unmounted",
      Describe(BackingUnlinkat(root, "d/m", 0)), "OK");
}

// A block found by the mount's path is another mount's when another mount of
// the export, of a superblock of its own (nosharecache), stands at the path:
// over the original, which is listed first, or in its place once the original
// is unmounted. Through the clone, which keeps the original's superblock, a
// held removal makes a .nfs name, and the count that the path gives is the
// other superblock's: the read by path is unsafe whenever the user can mount
// there.
TEST_F(NfsFactsTest, TheBlockFoundByPathIsAnotherMountsWhereAnotherStands) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f", "g"}), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneOf(nfs));
  ASSERT_THAT(MakePrivate(clone), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(clone));
  std::string through = absl::StrCat(ProcFdPath(root), "/d");

  // Over the original: the original's block is listed first, and is found.
  ASSERT_THAT(MountExportAgain(nfs, NfsClientVersion::kV42, "nosharecache"),
              IsOk());
  absl::Cleanup unmount_the_top = [&] {
    EXPECT_THAT(BackingUmount2(nfs, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_f,
                       BackingOpenat(root, "d/f", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string stacked, RemovalOutcome(nfs, through, [&] {
                         return BackingUnlinkat(root, "d/f", 0);
                       }));
  Pin("silly.path.another_mount_over_the_original", stacked,
      "count+1 silly_name=new");
  ASSERT_THAT(held_f.Close(), IsOk());
  ASSERT_THAT(Settle(through), IsOk());
  std::move(unmount_the_top).Invoke();

  // In its place: the block at the path is the other mount's.
  ASSERT_THAT(UnmountAll(), IsOk());
  ASSERT_THAT(MountExportAgain(nfs, NfsClientVersion::kV42, "nosharecache"),
              IsOk());
  absl::Cleanup unmount_the_other = [&] {
    EXPECT_THAT(BackingUmount2(nfs, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_g,
                       BackingOpenat(root, "d/g", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string replaced, RemovalOutcome(nfs, through, [&] {
                         return BackingUnlinkat(root, "d/g", 0);
                       }));
  Pin("silly.path.another_mount_in_its_place", replaced,
      "count+0 silly_name=new");
}

// Those of the options that the file system mounted at `mount_point` shows for
// itself (the last field of /proc/self/mountinfo) that start with one of
// `keys`, in the order shown. `mount_point` has nothing that is escaped there.
absl::StatusOr<std::string> ShownOptions(
    std::string_view mount_point,
    std::initializer_list<std::string_view> keys) {
  ASSIGN_OR_RETURN(std::string mounts,
                   ReadFileToString("/proc/self/mountinfo"));
  std::vector<std::string_view> named;
  for (std::string_view line : absl::StrSplit(mounts, '\n')) {
    if (!absl::StrContains(line, absl::StrCat(" ", mount_point, " "))) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    for (std::string_view option : absl::StrSplit(fields.back(), ',')) {
      if (absl::c_any_of(keys, [&](std::string_view key) {
            return absl::StartsWith(option, key);
          })) {
        named.push_back(option);
      }
    }
  }
  return absl::StrJoin(named, " ");
}

// How /proc/self/mountinfo names the version of a mount, in the options that
// its last field shows (fs/nfs/super.c:nfs_show_nfs_version). dcfs tells by it
// whether the client can have delegations.
TEST_F(NfsFactsTest, TheMountTableNamesTheVersion) {
  for (const auto &[version, want] :
       {std::pair<NfsClientVersion, std::string_view>(NfsClientVersion::kV3,
                                                      "vers=3"),
        {NfsClientVersion::kV40, "vers=4.0"},
        {NfsClientVersion::kV41, "vers=4.1"},
        {NfsClientVersion::kV42, "vers=4.2"}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(version));
    EXPECT_THAT(ShownOptions(nfs, {"vers="}), IsOkAndHolds(want));
  }
}

// What dcfs looks at in the options that a mount shows, but for the version.
constexpr std::initializer_list<std::string_view> kAskedOptions = {
    "hard", "soft", "fatal_neterrors=", "sec="};

// A mount shows each option that dcfs refuses by the name that it is refused
// by, and a mount that asked for nothing shows the defaults
// (fs/nfs/super.c:nfs_show_mount_options). Linux v6.12 has no fatal_neterrors.
// Read, not pinned: krb5, krb5i and krb5p show as sec= too
// (fs/nfs/super.c:nfs_pseudoflavour_to_name), which takes a Kerberos server.
TEST_F(NfsFactsTest, AMountShowsWhatDcfsAsksOfItsOptions) {
  ASSERT_OK_AND_ASSIGN(std::string plain, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(std::string shown, ShownOptions(plain, kAskedOptions));
  bool has_fatal = absl::StrContains(shown, "fatal_neterrors=");
  std::string_view waits = has_fatal ? "fatal_neterrors=none " : "";
  EXPECT_EQ(shown, absl::StrCat("hard ", waits, "sec=sys"));
  // softerr takes softreval with it (fs/nfs/fs_context.c:Opt_softerr).
  for (const auto &[option, first] :
       {std::pair<std::string_view, std::string_view>("soft", "soft"),
        {"softerr", "softerr softreval"},
        {"softreval", "hard softreval"}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs,
                         Remount(NfsClientVersion::kV42, option));
    EXPECT_THAT(ShownOptions(nfs, kAskedOptions),
                IsOkAndHolds(absl::StrCat(first, " ", waits, "sec=sys")));
  }
  if (has_fatal) {
    ASSERT_OK_AND_ASSIGN(std::string nfs,
                         Remount(NfsClientVersion::kV42,
                                 "fatal_neterrors=ENETDOWN:ENETUNREACH"));
    EXPECT_THAT(
        ShownOptions(nfs, kAskedOptions),
        IsOkAndHolds("hard fatal_neterrors=ENETDOWN:ENETUNREACH sec=sys"));
  }
}

// The caps of a mount say whether it sends ids as numbers: by what the client's
// parameter said when it was made, whatever that says later, and no more once
// the server has refused a number, as knfsd does while it maps names itself.
// Before it has, a new mount doesn't show that it will.
TEST_F(NfsFactsTest, AMountShowsWhetherItSendsIdsAsNumbers) {
  constexpr std::string_view kServerTakesNumbers =
      "/sys/module/nfsd/parameters/nfs4_disable_idmapping";
  constexpr uid_t kNobodysUid = 54321;
  auto sends_numbers = [](std::string_view nfs) -> absl::StatusOr<bool> {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(FileDescriptor stats, OpenMountStats(root));
    ASSIGN_OR_RETURN(std::string text, ReadProcFile(stats));
    absl::Status refused = RefuseMountWithIdsByName(text);
    if (!refused.ok()) {
      RET_CHECK(absl::StrContains(refused.ToString(), "users' names"))
          << refused;
    }
    return refused.ok();
  };
  ASSERT_THAT(ReadProcFile(kNumericIdsFile), IsOkAndHolds("Y\n"));
  ASSERT_THAT(ReadProcFile(kServerTakesNumbers), IsOkAndHolds("Y\n"));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(WriteStringToFile(kNumericIdsFile, "Y"), IsOk());
    EXPECT_THAT(WriteStringToFile(kServerTakesNumbers, "Y"), IsOk());
  };
  for (NfsClientVersion version :
       {NfsClientVersion::kV41, NfsClientVersion::kV42}) {
    ASSERT_THAT(WriteStringToFile(kNumericIdsFile, "N"), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string nfs, Remount(version));
    ASSERT_THAT(WriteStringToFile(kNumericIdsFile, "Y"), IsOk());
    EXPECT_THAT(sends_numbers(nfs), IsOkAndHolds(false));

    ASSERT_OK_AND_ASSIGN(nfs, Remount(version));
    EXPECT_THAT(sends_numbers(nfs), IsOkAndHolds(true));
    std::string file = absl::StrCat(nfs, "/f");
    ASSERT_THAT(WriteStringToFile(file, ""), IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), file, kNobodysUid, 0, 0), IsOk());
    EXPECT_THAT(sends_numbers(nfs), IsOkAndHolds(true));
    ASSERT_THAT(WriteStringToFile(kServerTakesNumbers, "N"), IsOk());
    ASSERT_OK_AND_ASSIGN(nfs, Remount(version));
    file = absl::StrCat(nfs, "/f");
    EXPECT_THAT(sends_numbers(nfs), IsOkAndHolds(true));
    EXPECT_THAT(BackingFchownat(DirFd::Cwd(), file, kNobodysUid + 1, 0, 0),
                testing::Not(IsOk()));
    ASSERT_THAT(WriteStringToFile(kServerTakesNumbers, "Y"), IsOk());
    EXPECT_THAT(sends_numbers(nfs), IsOkAndHolds(false));
  }
}

// removexattr of a name that no file has, by root on the root of a mount, says
// whether the server takes root for somebody else: it looks whether the caller
// may write first (fs/nfsd/vfs.c:nfsd_removexattr, nfsd_permission), and for a
// read-only export and an immutable directory before that. Once the client has
// asked what these credentials may do, as the open here makes it, it says
// EACCES by itself if that has no write, for any of those reasons
// (fs/nfs/nfs4proc.c:nfs4_xattr_set_nfs4_user), so dcfs asks with others
// (RemoveNobodysXattr). User xattrs came with NFSv4.2.
TEST_F(NfsFactsTest, ARemovalOfAnXattrTellsASquashedRoot) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor exported,
      BackingOpenat(DirFd::Cwd(), ServerDir(), O_RDONLY | O_DIRECTORY));
  auto set_flags = [&exported](int flags) {
    return BackingIoctl<FS_IOC_SETFLAGS>(exported, &flags).status();
  };
  struct Case {
    std::string_view name;
    std::string_view extra = {};  // of the export's options
    NfsClientVersion version = NfsClientVersion::kV42;
    int flags = 0;
    std::string_view known = "EACCES";  // to the credentials of the open
    std::string_view want = {};
  };
  for (const Case &c : {
           Case{.name = "root", .known = "ENODATA", .want = "ENODATA"},
           Case{.name = "root_squash",
                .extra = ",root_squash",
                .want = "EACCES"},
           Case{.name = "all_squash", .extra = ",all_squash", .want = "EACCES"},
           Case{.name = "read_only", .extra = ",ro", .want = "EROFS"},
           Case{.name = "read_only_and_root_squash",
                .extra = ",ro,root_squash",
                .want = "EROFS"},
           Case{.name = "immutable", .flags = FS_IMMUTABLE_FL, .want = "EPERM"},
           Case{.name = "v4_1",
                .version = NfsClientVersion::kV41,
                .known = "EOPNOTSUPP",
                .want = "EOPNOTSUPP"},
       }) {
    ASSERT_THAT(Export(c.extra), IsOk());
    ASSERT_THAT(set_flags(c.flags), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string nfs, Remount(c.version));
    absl::StatusOr<FileDescriptor> root =
        BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY);
    absl::Status known = BackingRemovexattr(nfs, "user.nobody_has_this");
    absl::Status removed =
        root.ok() ? RemoveNobodysXattr(*root) : root.status();
    ASSERT_THAT(set_flags(0), IsOk());
    ASSERT_THAT(root, IsOk());
    Pin(absl::StrCat("squash.removexattr_known.", c.name), Describe(known),
        c.known);
    Pin(absl::StrCat("squash.removexattr.", c.name), Describe(removed), c.want);
  }
}

// A remount that asks for another of them leaves the mount as it is, so what a
// start of dcfs has seen stays so while it runs. It fails
// (fs/nfs/super.c:nfs_compare_remount_data); but one with another sec= is said
// to have worked, as mount(8) passes the old one too and either will do
// (fs/nfs/fs_context.c:nfs_parse_security_flavors).
TEST_F(NfsFactsTest, ARemountChangesNoneOfTheOptionsThatDcfsAsksFor) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(
      std::string before,
      ShownOptions(nfs, {"vers=", "hard", "soft", "fatal_neterrors=", "sec="}));
  std::string inside = nfs.substr(kDebian.size());
  for (std::string_view option :
       {"soft", "softerr", "softreval", "vers=4.1",
        "fatal_neterrors=ENETDOWN:ENETUNREACH", "sec=krb5"}) {
    EXPECT_EQ(
        InDebian({"/bin/mount", "-o", absl::StrCat("remount,", option), inside})
            .ok(),
        option == "sec=krb5")
        << option;
    EXPECT_THAT(ShownOptions(
                    nfs, {"vers=", "hard", "soft", "fatal_neterrors=", "sec="}),
                IsOkAndHolds(before))
        << option;
  }
}

// A mount point of /proc/self/mountinfo with its octal escapes decoded (\040
// for a space, \011, \012 and \134).
absl::StatusOr<std::string> DecodeMountPoint(std::string_view escaped) {
  constexpr size_t kDigits = 3;
  constexpr int kBase = 8;
  std::string decoded;
  for (size_t i = 0; i < escaped.size(); ++i) {
    if (escaped[i] != '\\') {
      decoded.push_back(escaped[i]);
      continue;
    }
    RET_CHECK_LE(i + kDigits + 1, escaped.size()) << escaped;
    int value = 0;
    for (char digit : escaped.substr(i + 1, kDigits)) {
      RET_CHECK(digit >= '0' && digit <= '7') << escaped;
      value = (value * kBase) + (digit - '0');
    }
    decoded.push_back(static_cast<char>(value));
    i += kDigits;
  }
  return decoded;
}

// The mount points of the namespace that a process of dcfs's own is to
// detach, each once for each mount at it: all but the root, the mounts that
// the new root's directory `base` lies in (a detach would take it along) and
// what is below `base`.
absl::StatusOr<std::vector<std::string>> MountPointsToDetach(
    const FileDescriptor &mountinfo_file, std::string_view base) {
  constexpr size_t kMountPointField = 4;  // proc(5): mountinfo's fifth field
  ASSIGN_OR_RETURN(std::string mountinfo, ReadAllFrom(mountinfo_file));
  std::vector<std::string> points;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kMountPointField) continue;
    ASSIGN_OR_RETURN(std::string point,
                     DecodeMountPoint(fields[kMountPointField]));
    bool above =
        point == "/" || absl::StartsWith(base, absl::StrCat(point, "/"));
    bool inside =
        point == base || absl::StartsWith(point, absl::StrCat(base, "/"));
    if (!above && !inside) points.push_back(std::move(point));
  }
  return points;
}

// What the process that holds the clone alone does, in its own mount
// namespace: mounts private, a tmpfs root with the clone moved into it, every
// other mount detached (unshare copied the user's; each would keep its
// superblock busy as long as the namespace lives), the tmpfs its root. Only
// the topmost points go, once for each mount at one: MNT_DETACH takes the
// subtree, and a walk of every point would meet stacked and hidden mounts, a
// space in a name, an expiring automount, and the children of a dead NFS
// server's mount. Not pivot_root (the guest's root is an initramfs). The tmpfs
// stays beside the clone: a namespace of one mount never ends its mountstats
// on 6.12 and 6.18.
absl::Status MakeTheNamespaceOfTheClone(const FileDescriptor &clone) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  std::string base = absl::StrCat(TestTmp(), "/clone_alone");
  RETURN_IF_ERROR(Mkdir(base));
  RETURN_IF_ERROR(BackingMount("tmpfs", base, "tmpfs", 0, nullptr));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(base, "/nfs")));
  constexpr unsigned kMoveMountFromEmptyPath = 0x4;  // MOVE_MOUNT_F_EMPTY_PATH
  RETURN_IF_ERROR(syscalls::move_mount(clone, "", DirFd::Cwd(),
                                       absl::StrCat(base, "/nfs"),
                                       kMoveMountFromEmptyPath));
  // Opened now, read again after the detach (/proc goes with the rest).
  ASSIGN_OR_RETURN(
      FileDescriptor mountinfo_file,
      BackingOpenat(DirFd::Cwd(), "/proc/self/mountinfo", O_RDONLY));
  ASSIGN_OR_RETURN(std::vector<std::string> points,
                   MountPointsToDetach(mountinfo_file, base));
  absl::btree_map<std::string, int> mounts_at;
  for (const std::string &point : points) ++mounts_at[point];
  for (const auto &[point, count] : mounts_at) {
    bool below_another = absl::c_any_of(mounts_at, [&](const auto &other) {
      return absl::StartsWith(point, absl::StrCat(other.first, "/"));
    });
    if (below_another) continue;
    for (int i = 0; i < count; ++i) {
      RETURN_IF_ERROR(BackingUmount2(point, MNT_DETACH));
    }
  }
  ASSIGN_OR_RETURN(std::vector<std::string> left,
                   MountPointsToDetach(mountinfo_file, base));
  RET_CHECK(left.empty()) << "a mount of the user's is left: " << left.front();
  RETURN_IF_ERROR(syscalls::chroot(base));
  return syscalls::chdir("/");
}

// A process in a mount namespace that holds `clone`, and a descriptor of its
// /proc/PID/mountstats, which lists the mounts below the process's root: the
// tmpfs and the clone (fs/proc_namespace.c:show_vfsstat skips the rest). The
// descriptor keeps the namespace and the root (mounts_open_common takes
// both), so the process may end. It is a file of a process, not of a thread
// (tid_base_stuff in fs/proc/base.c has none). The process says its pid on a
// socket; one that ends without a word ends the wait too (the socket closes).
struct CloneAlone {
  std::unique_ptr<Background> absl_nullable holder;
  FileDescriptor stats;
};

absl::StatusOr<CloneAlone> HoldTheCloneAlone(const FileDescriptor &clone) {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  FileDescriptor mine = std::move(ends.first);
  FileDescriptor theirs = std::move(ends.second);
  ASSIGN_OR_RETURN(
      std::unique_ptr<Background> holder,
      Background::Fork(
          [&] {
            absl::Status made = MakeTheNamespaceOfTheClone(clone);
            if (!made.ok()) {
              LOG(ERROR) << "the namespace of the clone: " << made;
            }
            std::string word =
                made.ok() ? absl::StrCat(syscalls::getpid()) : "failed";
            absl::StatusOr<size_t> wrote =
                BackingWrite(theirs, word.data(), word.size());
            if (!wrote.ok()) {
              LOG(ERROR) << "the holder's pid did not reach the parent: "
                         << wrote.status();
              return;
            }
            // pause(2) only returns on a caught signal (EINTR); the parent
            // ends this holder with SIGKILL.
            LogIfFailed(syscalls::pause(), "the clone holder woke early");
          },
          "the holder of the clone"));
  RETURN_IF_ERROR(theirs.Close());
  std::array<syscalls::PollEntry, 1> events = {
      syscalls::PollEntry{.fd = mine, .events = POLLIN}};
  RETURN_IF_ERROR(syscalls::poll(events, absl::InfiniteDuration()).status());
  std::array<char, kPage> word = {};
  ASSIGN_OR_RETURN(size_t n, BackingRead(mine, word.data(), word.size()));
  RET_CHECK_GT(n, 0u) << "the holder ended without a word";
  std::string said(word.data(), n);
  RET_CHECK_NE(said, "failed") << "the holder could not make its namespace";
  ASSIGN_OR_RETURN(
      FileDescriptor stats,
      BackingOpenat(DirFd::Cwd(), absl::StrCat("/proc/", said, "/mountstats"),
                    O_RDONLY));
  return CloneAlone{.holder = std::move(holder), .stats = std::move(stats)};
}

// How many mounts the mountstats text lists.
size_t DevicesListed(std::string_view text) {
  size_t count = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::StartsWith(line, "device ")) ++count;
  }
  return count;
}

// A namespace that dcfs alone holds, with a second clone of the mount in it
// for its block: the working clone stays dissolved, as CloneSource makes it,
// so that a walk into an automount point does not mount, and the second has
// the same superblock, so the same counters. The block counts what is done
// through the working clone, whoever mounts at the original's path or
// unmounts it; lists one NFS block however many mounts the user had; holds no
// disk the user unmounts; and, read from offset 0 again, is fresh each time.
TEST_F(NfsFactsTest, TheSillyRenameCountInANamespaceThatHoldsTheCloneAlone) {
  constexpr std::string_view kUsbDevice = "/dev/dcfs-scsi/sdc";
  ASSERT_THAT(MountBelow("/dev/dcfs-scsi/sdb", "child"), IsOk());
  ASSERT_THAT(Export(",crossmnt"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f", "g", "h"}), IsOk());

  // The user's mounts before the namespace is made: binds of the NFS mount, and
  // a disk.
  std::vector<std::string> binds;
  absl::Cleanup unbind = [&] {
    for (const std::string &target : std::views::reverse(binds)) {
      EXPECT_THAT(BackingUmount2(target, 0), IsOk());
    }
  };
  constexpr int kBinds = 99;
  for (int i = 0; i < kBinds; ++i) {
    std::string target = absl::StrCat(TestTmp(), "/bind_", i);
    ASSERT_THAT(Mkdir(target), IsOk());
    ASSERT_THAT(BackingMount(nfs.c_str(), target, nullptr, MS_BIND, nullptr),
                IsOk());
    binds.push_back(target);
  }
  // The mounts that a walk of every point would not manage: a name with a
  // space, a mount stacked on another, one nested in another, and one hidden
  // under another that was mounted after it.
  std::string users = absl::StrCat(TestTmp(), "/users");
  std::vector<std::string> user_mounts;
  absl::Cleanup unmount_users = [&] {
    for (const std::string &point : std::views::reverse(user_mounts)) {
      EXPECT_THAT(BackingUmount2(point, 0), IsOk());
    }
  };
  ASSERT_THAT(Mkdir(users), IsOk());
  auto mount_tmpfs = [&](const std::string &where) {
    absl::Status mounted = BackingMount("tmpfs", where, "tmpfs", 0, nullptr);
    if (mounted.ok()) user_mounts.push_back(where);
    return mounted;
  };
  for (std::string_view name : {"a b", "stacked", "nested", "hidden"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(users, "/", name)), IsOk());
  }
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/a b")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/stacked")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/stacked")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/nested")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(users, "/nested/inner")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/nested/inner")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/hidden")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(users, "/hidden/sub")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/hidden/sub")), IsOk());
  ASSERT_THAT(mount_tmpfs(absl::StrCat(users, "/hidden")), IsOk());
  std::string usb = absl::StrCat(TestTmp(), "/usb");
  ASSERT_THAT(Mkdir(usb), IsOk());
  ASSERT_THAT(
      BackingMount(std::string(kUsbDevice).c_str(), usb, "ext4", 0, nullptr),
      IsOk());
  bool usb_mounted = true;
  absl::Cleanup unmount_usb = [&] {
    if (usb_mounted) EXPECT_THAT(BackingUmount2(usb, 0), IsOk());
  };

  // As CloneSource: the working clone, a descriptor of its root, its own
  // descriptor closed. And the second one, for the namespace.
  ASSERT_OK_AND_ASSIGN(FileDescriptor working, CloneOf(nfs));
  ASSERT_THAT(MakePrivate(working), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenRoot(working));
  ASSERT_THAT(working.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor second, CloneOf(nfs));
  ASSERT_THAT(MakePrivate(second), IsOk());
  ASSERT_OK_AND_ASSIGN(CloneAlone alone, HoldTheCloneAlone(second));
  ASSERT_THAT(second.Close(), IsOk());
  const FileDescriptor &stats = alone.stats;
  std::string through = absl::StrCat(ProcFdPath(root), "/d");
  constexpr std::string_view kInside = "/nfs";
  auto count = [&] { return SillyRenamesThrough(stats, kInside); };

  // The block is there, though 99 binds and a disk were mounted before, and the
  // working clone still does not mount an automount point.
  ASSERT_OK_AND_ASSIGN(std::string listed, ReadAllFrom(stats));
  Pin("silly.ns.devices_listed", absl::StrCat(DevicesListed(listed)), "2");
  Pin("silly.ns.block_is_found", Describe(count().status()), "OK");
  Pin("silly.ns.the_working_clone_walks_into_no_automount",
      Describe(BackingOpenat(root, "child", O_PATH | O_DIRECTORY)), "EINVAL");

  // The user unmounts the disk: nothing of the namespace holds its device.
  ASSERT_THAT(BackingUmount2(usb, 0), IsOk());
  usb_mounted = false;
  Pin("silly.ns.a_disk_unmounted_after_is_not_held",
      Describe(BackingOpenat(DirFd::Cwd(), kUsbDevice, O_RDONLY | O_EXCL)),
      "OK");

  // A held removal through the working clone: the namespace's block counts
  // it, and so does the user's block of the original.
  ASSERT_OK_AND_ASSIGN(uint64_t users_before, SillyRenames(nfs));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_f,
                       BackingOpenat(root, "d/f", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string held, RemovalOutcomeBy(count, through, [&] {
                         return BackingUnlinkat(root, "d/f", 0);
                       }));
  Pin("silly.ns.held_unlink_by_the_working_clone", held,
      "count+1 silly_name=new");
  ASSERT_OK_AND_ASSIGN(uint64_t users_after, SillyRenames(nfs));
  Pin("silly.ns.the_users_block_counts_it_too",
      absl::StrCat("+", users_after - users_before), "+1");
  ASSERT_THAT(held_f.Close(), IsOk());
  ASSERT_THAT(Settle(through), IsOk());

  // The user unmounts the original, and mounts another superblock at its path
  // (the path read of the user's namespace is then the other's, as pinned in
  // TheBlockFoundByPathIsAnotherMountsWhereAnotherStands): the namespace's
  // block still counts the clone's removals.
  ASSERT_THAT(UnmountAll(), IsOk());
  ASSERT_THAT(MountExportAgain(nfs, NfsClientVersion::kV42, "nosharecache"),
              IsOk());
  absl::Cleanup unmount_the_other = [&] {
    EXPECT_THAT(BackingUmount2(nfs, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_g,
                       BackingOpenat(root, "d/g", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(uint64_t other_before, SillyRenames(nfs));
  ASSERT_OK_AND_ASSIGN(std::string after_unmount,
                       RemovalOutcomeBy(count, through, [&] {
                         return BackingUnlinkat(root, "d/g", 0);
                       }));
  Pin("silly.ns.held_unlink_after_the_original_is_unmounted", after_unmount,
      "count+1 silly_name=new");
  ASSERT_OK_AND_ASSIGN(uint64_t other_after, SillyRenames(nfs));
  Pin("silly.ns.the_block_at_the_path_then_is_the_others",
      absl::StrCat("+", other_after - other_before), "+0");
  ASSERT_THAT(held_g.Close(), IsOk());

  // The holder ends: the descriptor keeps the namespace, and its block counts.
  alone.holder.reset();
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_h,
                       BackingOpenat(root, "d/h", O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string last, RemovalOutcomeBy(count, through, [&] {
                         return BackingUnlinkat(root, "d/h", 0);
                       }));
  Pin("silly.ns.held_unlink_after_the_holder_ended", last,
      "count+1 silly_name=new");
}

// nfs_rename silly-renames the target of a rename that is held, and then sends
// the rename itself: a rename that fails at the server (the source is
// immutable there: EPERM) still made the silly rename, so the syscall fails
// and the count has risen, and the target's name is gone from the directory
// with a .nfs name in its place. A reader of the count must read it after a
// failed removal too. That is also what a client leaves that loses its power
// between its two requests, and for ever: the .nfs name is a link like any
// other to the server, which counts it in what the file's other name says.
TEST_F(NfsFactsTest, ARenameThatFailsAtTheServerStillSillyRenamedTheTarget) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f", "g"}), IsOk());
  std::string other = absl::StrCat(ServerDir(), "/other");
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), absl::StrCat(ServerDir(), "/d/f"),
                            DirFd::Cwd(), other, 0),
              IsOk());
  // The server's own flag on the source: its rename is refused there.
  std::string server_g = absl::StrCat(ServerDir(), "/d/g");
  ASSERT_OK_AND_ASSIGN(FileDescriptor flagged,
                       BackingOpenat(DirFd::Cwd(), server_g, O_RDONLY));
  int immutable = FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(flagged, &immutable), IsOk());
  absl::Cleanup clear_the_flag = [&] {
    int none = 0;
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(flagged, &none), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(Holder holder, HoldFile("open", absl::StrCat(d, "/f")));
  ASSERT_OK_AND_ASSIGN(uint64_t before, SillyRenames(nfs));
  absl::Status renamed =
      BackingRenameat2(DirFd::Cwd(), absl::StrCat(d, "/g"), DirFd::Cwd(),
                       absl::StrCat(d, "/f"), 0);
  ASSERT_OK_AND_ASSIGN(uint64_t after, SillyRenames(nfs));
  Pin("silly.failing_rename.syscall", Describe(renamed), "EPERM");
  Pin("silly.failing_rename.count", absl::StrCat("+", after - before), "+1");
  ASSERT_OK_AND_ASSIGN(std::string listed, Listing(d));
  Pin("silly.failing_rename.names", listed, ".nfs*,g,keep");
  ASSERT_OK_AND_ASSIGN(struct statx at_server, Fresh(other));
  Pin("silly.failing_rename.links_at_the_server",
      absl::StrCat(at_server.stx_nlink), "2");
  Pin("silly.failing_rename.held_file_reads",
      Describe(ReopenAndRead(holder.fd)), "OK");
  ASSERT_THAT(ReleaseHolder(holder), IsOk());
}

// An open by handle takes the newest dentry of the file
// (fs/exportfs/expfs.c:exportfs_decode_fh_raw takes what nfs_fh_to_dentry
// gives, and that is fs/dcache.c:__d_find_any_alias, the head of the inode's
// list), not the one of the name whose handle it is. A new dentry is one of a
// name that was not cached: a lookup or a link makes one, but not a lookup of
// a cached name, nor a rename, which moves the dentry (nfs_rename: d_move). An
// unlink of the newest one's name leaves a .nfs name while the file is open;
// one of another name leaves none.
TEST_F(NfsFactsTest, AnOpenByHandleIsOnTheNewestDentry) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
  struct Case {
    std::string_view name;
    // What happens in the directory after the lookups of "b", "c" and "a", in
    // this order: that of the names and that of the links are others.
    absl::AnyInvocable<absl::Status(const std::string &dir) const> then;
    std::string_view newest;
    std::string_view other;
  };
  auto move = [](std::string_view from) {
    return [from](const std::string &dir) {
      return BackingRenameat2(DirFd::Cwd(), absl::StrCat(dir, "/", from),
                              DirFd::Cwd(), absl::StrCat(dir, "/renamed"), 0);
    };
  };
  Case cases[] = {
      {.name = "lookups",
       .then = [](const std::string &) { return absl::OkStatus(); },
       .newest = "a",
       .other = "b"},
      {.name = "oldest_looked_up_again",
       .then =
           [](const std::string &dir) {
             return Fresh(absl::StrCat(dir, "/b")).status();
           },
       .newest = "a",
       .other = "b"},
      {.name = "oldest_renamed",
       .then = move("b"),
       .newest = "a",
       .other = "renamed"},
      {.name = "newest_renamed",
       .then = move("a"),
       .newest = "renamed",
       .other = "b"},
      {.name = "linked",
       .then =
           [](const std::string &dir) {
             return BackingLinkat(DirFd::Cwd(), absl::StrCat(dir, "/b"),
                                  DirFd::Cwd(), absl::StrCat(dir, "/new"), 0);
           },
       .newest = "new",
       .other = "a"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    std::string dir = absl::StrCat("newest_", c.name);
    std::string at_server = absl::StrCat(ServerDir(), "/", dir);
    ASSERT_THAT(MakeFiles(at_server, {"a"}), IsOk());
    for (std::string_view link : {"b", "c"}) {
      ASSERT_THAT(
          BackingLinkat(DirFd::Cwd(), absl::StrCat(at_server, "/a"),
                        DirFd::Cwd(), absl::StrCat(at_server, "/", link), 0),
          IsOk());
    }
    std::string d = absl::StrCat(nfs, "/", dir);
    ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(absl::StrCat(d, "/b")));
    ASSERT_THAT(Fresh(absl::StrCat(d, "/c")), IsOk());
    ASSERT_THAT(Fresh(absl::StrCat(d, "/a")), IsOk());
    ASSERT_THAT(c.then(d), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor held, handle.Open(mount_fd, O_RDONLY));
    ASSERT_OK_AND_ASSIGN(std::string where, WhereIs(held));
    Pin(absl::StrCat(dir, ".open_is_at"), where.substr(where.rfind('/') + 1),
        c.newest);
    using Row =
        std::tuple<std::string_view, std::string_view, std::string_view>;
    for (const auto &[which, name, outcome] :
         {Row("other", c.other, "count+0 silly_name=no"),
          Row("newest", c.newest, "count+1 silly_name=new")}) {
      ASSERT_OK_AND_ASSIGN(std::string unlinked, RemovalOutcome(nfs, d, [&] {
                             return BackingUnlinkat(
                                 DirFd::Cwd(), absl::StrCat(d, "/", name), 0);
                           }));
      Pin(absl::StrCat(dir, ".unlink_of_", which), unlinked, outcome);
    }
    ASSERT_THAT(held.Close(), IsOk());
    ASSERT_THAT(Settle(d), IsOk());
  }
}

// The count says what was made for a name that is held: a hard link of a file
// that is held by its other name is removed plainly (no silly rename: the
// dentry of the removed name has no other user) and the file lives.
TEST_F(NfsFactsTest, AHardLinkHeldByItsOtherNameIsRemovedPlainly) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f"}), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), absl::StrCat(d, "/f"), DirFd::Cwd(),
                            absl::StrCat(d, "/other"), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder,
                       HoldFile("open", absl::StrCat(d, "/other")));
  ASSERT_OK_AND_ASSIGN(uint64_t count_before, SillyRenames(nfs));
  ASSERT_OK_AND_ASSIGN(OpCounts calls, Measure(nfs, [&] {
                         return BackingUnlinkat(DirFd::Cwd(),
                                                absl::StrCat(d, "/f"), 0);
                       }));
  ASSERT_OK_AND_ASSIGN(uint64_t count_after, SillyRenames(nfs));
  Pin("silly.hard_link.count", absl::StrCat("+", count_after - count_before),
      "+0");
  Pin("silly.hard_link.calls",
      absl::StrCat(CallsOf(calls, "REMOVE"), " REMOVE ",
                   CallsOf(calls, "RENAME"), " RENAME"),
      "1 REMOVE 0 RENAME");
  ASSERT_OK_AND_ASSIGN(std::string listed, Listing(d));
  Pin("silly.hard_link.names", listed, "keep,other");
  absl::StatusOr<struct statx> sx = Fresh(holder.fd);
  Pin("silly.hard_link.file_lives",
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx),
      "OK nlink=1");
  ASSERT_THAT(ReleaseHolder(holder), IsOk());
}

// Other targets of a held removal, each a count and a name: a held rename
// across directories makes its .nfs name in the target's directory; a held
// symlink is renamed like a file; a directory is never renamed away, held or
// not (nfs_rmdir and nfs_rename of a directory send the call, and the held
// descriptor is stale after it).
TEST_F(NfsFactsTest, TheSillyRenameCountForOtherTargetsOfARemoval) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string src = absl::StrCat(nfs, "/src");
  std::string dst = absl::StrCat(nfs, "/dst");
  ASSERT_THAT(MakeFiles(src, {"keep", "g"}), IsOk());
  ASSERT_THAT(MakeFiles(dst, {"keep", "f"}), IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder,
                       HoldFile("open", absl::StrCat(dst, "/f")));
  ASSERT_OK_AND_ASSIGN(std::string across, RemovalOutcome(nfs, dst, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(src, "/g"),
                             DirFd::Cwd(), absl::StrCat(dst, "/f"), 0);
                       }));
  Pin("silly.other.rename_across_directories_in_the_targets_directory", across,
      "count+1 silly_name=new");
  ASSERT_OK_AND_ASSIGN(Names in_src, SplitNames(src));
  Pin("silly.other.rename_across_directories_in_the_sources_directory",
      absl::StrCat(in_src.silly.size()), "0");
  ASSERT_THAT(ReleaseHolder(holder), IsOk());
  ASSERT_THAT(Settle(dst), IsOk());

  std::string links = absl::StrCat(nfs, "/links");
  ASSERT_THAT(MakeFiles(links, {"keep"}), IsOk());
  ASSERT_THAT(BackingSymlinkat("keep", DirFd::Cwd(), absl::StrCat(links, "/l")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_link,
                       BackingOpenat(DirFd::Cwd(), absl::StrCat(links, "/l"),
                                     O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(std::string symlink, RemovalOutcome(nfs, links, [&] {
                         return BackingUnlinkat(DirFd::Cwd(),
                                                absl::StrCat(links, "/l"), 0);
                       }));
  Pin("silly.other.unlink_of_a_held_symlink", symlink,
      "count+1 silly_name=new");
  ASSERT_THAT(held_link.Close(), IsOk());

  std::string dirs = absl::StrCat(nfs, "/dirs");
  ASSERT_THAT(MakeFiles(dirs, {"keep"}), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(dirs, "/empty")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_dir,
                       BackingOpenat(DirFd::Cwd(), absl::StrCat(dirs, "/empty"),
                                     O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string rmdir, RemovalOutcome(nfs, dirs, [&] {
                         return BackingUnlinkat(DirFd::Cwd(),
                                                absl::StrCat(dirs, "/empty"),
                                                AT_REMOVEDIR);
                       }));
  Pin("silly.other.rmdir_of_a_held_directory", rmdir, "count+0 silly_name=no");
  Pin("silly.other.the_held_directory_after_rmdir", Describe(Fresh(held_dir)),
      "ESTALE");
  ASSERT_THAT(Mkdir(absl::StrCat(dirs, "/over")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(dirs, "/mover")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_over,
                       BackingOpenat(DirFd::Cwd(), absl::StrCat(dirs, "/over"),
                                     O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string moved_over, RemovalOutcome(nfs, dirs, [&] {
                         return BackingRenameat2(
                             DirFd::Cwd(), absl::StrCat(dirs, "/mover"),
                             DirFd::Cwd(), absl::StrCat(dirs, "/over"), 0);
                       }));
  Pin("silly.other.rename_over_a_held_directory", moved_over,
      "count+0 silly_name=no");
}

// The same file held by name instead of by handle, on NFSv3: the descriptor
// is on the name's dentry, so the unlink renames the file (as on NFSv4) and
// the file stays readable; it is only a file held through a nameless dentry
// (above) that NFSv3 loses.
TEST_F(NfsFactsTest, AnUnlinkBesideANamedHolderOnNfsv3) {
  ASSERT_OK_AND_ASSIGN(std::string nfs,
                       MountExport(NfsClientVersion::kV3, "nolock"));
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(dir, {"keep", "f"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor open_by_name,
      BackingOpenat(DirFd::Cwd(), absl::StrCat(dir, "/f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(OpCounts delta, Measure(nfs, [&] {
                         return BackingUnlinkat(DirFd::Cwd(),
                                                absl::StrCat(dir, "/f"), 0);
                       }));
  EXPECT_EQ(CallsOf(delta, "RENAME"), 1u) << Describe(delta);
  EXPECT_EQ(CallsOf(delta, "REMOVE"), 0u);
  Pin("m6.v3.by_name.read", Describe(ReadOneByte(open_by_name)), "OK");
  absl::StatusOr<struct statx> sx = Fresh(open_by_name);
  Pin("m6.v3.by_name.statx",
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx),
      "OK nlink=1");
  ASSERT_OK_AND_ASSIGN(std::string listed, Listing(dir));
  Pin("m6.v3.by_name.listing", listed, ".nfs*,keep");
}

// M3: open_by_handle_at of a file on a client with nothing cached, on each
// version of the protocol. NFSv4.1 and later open by the handle alone (an OPEN
// with CLAIM_FH, fs/nfs/nfs4proc.c:_nfs4_do_open); NFSv3 has no OPEN; NFSv4.0
// makes no handle at all (below). The descriptor is on a nameless dentry
// (/proc says "/") and the open needed a GETATTR.
absl::Status NfsFactsTest::OpenByHandleOnEachFlag(NfsClientVersion version,
                                                  std::string_view options,
                                                  std::string_view tag,
                                                  const Handle &handle,
                                                  bool skip_o_path) {
  for (const auto &[flags_name, flags] :
       {std::pair<std::string_view, int>{"o_path", O_PATH},
        {"o_rdonly", O_RDONLY},
        {"o_rdwr", O_RDWR}}) {
    if (flags == O_PATH && skip_o_path) continue;
    ASSIGN_OR_RETURN(std::string cold, Remount(version, options));
    ASSIGN_OR_RETURN(FileDescriptor mount_fd,
                     BackingOpenat(DirFd::Cwd(), cold, O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(OpCounts before, MountOps(cold));
    absl::StatusOr<FileDescriptor> fd = handle.Open(mount_fd, flags);
    ASSIGN_OR_RETURN(OpCounts after, MountOps(cold));
    std::string result = Describe(fd);
    if (fd.ok()) {
      ASSIGN_OR_RETURN(std::string where, WhereIs(*fd));
      absl::StrAppend(&result, " link=", where);
      if (flags != O_PATH) {
        absl::StrAppend(&result, " read=", Describe(ReadOneByte(*fd)));
      }
    }
    Pin(absl::StrCat("m3.", tag, ".", flags_name), result,
        flags == O_PATH ? "OK link=/" : "OK link=/ read=OK");
    EXPECT_GE(CallsOf(Delta(before, after), "GETATTR"), 1u)
        << tag << " " << flags_name << " " << Describe(Delta(before, after));
  }
  return absl::OkStatus();
}

// A statx with AT_STATX_DONT_SYNC asks the server nothing, of a file with an
// unwritten change too (fs/nfs/inode.c:nfs_getattr), and a read moves no
// access time in the client's cache: its inodes are S_NOATIME
// (fs/nfs/inode.c:nfs_fhget). On NFSv3, which has no delegation: a
// client that holds one of the times (Linux v7.3-rc7) starts the control's
// write and does not wait for it.
TEST_F(NfsFactsTest, AStatxThatNeedNotSyncAsksNothingAndAReadMovesNoAtime) {
  // Only what the statx asks for is written back.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_OK_AND_ASSIGN(std::string nfs,
                       MountExport(NfsClientVersion::kV3, "nolock"));
  std::string path = absl::StrCat(nfs, "/not_synced");
  ASSERT_THAT(WriteFile(path, "hello"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, path, O_RDWR));
  ASSERT_THAT(BackingPwrite(file, "j", 1, 0), IsOkAndHolds(1));
  auto calls = [&](int flags) -> absl::StatusOr<OpCounts> {
    return Measure(nfs, [&] {
      return BackingStatx(file, "", AT_EMPTY_PATH | flags, STATX_BASIC_STATS)
          .status();
    });
  };
  ASSERT_OK_AND_ASSIGN(OpCounts not_synced, calls(AT_STATX_DONT_SYNC));
  EXPECT_EQ(Describe(not_synced), "");
  // The control: the change was still unwritten.
  ASSERT_OK_AND_ASSIGN(OpCounts synced, calls(AT_STATX_FORCE_SYNC));
  EXPECT_EQ(CallsOf(synced, "WRITE"), 1u) << Describe(synced);
  EXPECT_EQ(CallsOf(synced, "GETATTR"), 1u) << Describe(synced);

  auto atime = [&]() -> absl::StatusOr<absl::Time> {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(file, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC,
                                  STATX_ATIME));
    return absl::FromUnixSeconds(stx.stx_atime.tv_sec) +
           absl::Nanoseconds(stx.stx_atime.tv_nsec);
  };
  ASSERT_OK_AND_ASSIGN(absl::Time before, atime());
  // An access time of the read would be a later one.
  ASSERT_THAT(WaitOutEveryStamp(), IsOk());
  ASSERT_THAT(ReadOneByte(file), IsOk());
  EXPECT_THAT(atime(), IsOkAndHolds(before));
}

TEST_F(NfsFactsTest, OpenByHandleWithNothingCachedOnEachVersion) {
  struct Version {
    std::string_view name;
    NfsClientVersion version;
    std::string_view options;
  };
  for (const Version &v :
       {Version{
            .name = "v4_2", .version = NfsClientVersion::kV42, .options = ""},
        Version{
            .name = "v4_1", .version = NfsClientVersion::kV41, .options = ""},
        Version{
            .name = "v4_0", .version = NfsClientVersion::kV40, .options = ""},
        Version{.name = "v3",
                .version = NfsClientVersion::kV3,
                .options = "nolock"}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(v.version, v.options));
    std::string path = absl::StrCat(nfs, "/", v.name);
    ASSERT_THAT(WriteFile(path, "hello"), IsOk());
    // NFSv4.0 has no export operations (fs/nfs/super.c:nfs_initialise_sb
    // sets s_export_op for NFSv3 and for NFSv4 only with
    // NFS_CAP_ATOMIC_OPEN_V1, which minor version 0 lacks), so there is no
    // handle to open.
    absl::StatusOr<Handle> made = Handle::Of(path);
    Fact(absl::StrCat("m3.", v.name, ".name_to_handle_at"), Describe(made));
    if (v.version == NfsClientVersion::kV40) {
      EXPECT_EQ(StatusToErrno(made.status()), EOPNOTSUPP);
      continue;
    }
    ASSERT_OK_AND_ASSIGN(Handle handle, std::move(made));
    ASSERT_THAT(OpenByHandleOnEachFlag(v.version, v.options, v.name, handle,
                                       v.version == NfsClientVersion::kV42),
                IsOk());
  }
}

constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
constexpr uint16_t kReadExecute = ACL_READ | ACL_EXECUTE;

// M5: a file with an ACL on the server. The server's mode shows the
// list's mask where the group's bits are; NFSv4 has no POSIX ACL to show the
// client, so a kernel that decides by the mode alone (dcfs's, with
// default_permissions) lets in a member of the group (not in the list,
// group::---) whom the server refuses: as a mode of 0640 with no list does.
// The refusals here are the server's, through the client.
TEST_F(NfsFactsTest, AnAclBehindAModeOfTheGroupsMask) {
  constexpr uid_t kOwner = 1000;
  constexpr uid_t kListed = 3000;
  constexpr uid_t kMember = 4000;
  constexpr gid_t kGroup = 2000;
  constexpr gid_t kOtherGroup = 5000;
  std::string with_list = absl::StrCat(ServerDir(), "/with_list");
  std::string plain = absl::StrCat(ServerDir(), "/plain");
  for (const std::string &path : {with_list, plain}) {
    ASSERT_THAT(WriteFile(path, "secret"), IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), path, kOwner, kGroup, 0), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), path, 0600, 0), IsOk());
  }
  // user::rw-, user:3000:r--, group::---, mask::r--, other::---.
  std::vector<uint8_t> acl =
      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                {.tag = ACL_USER, .perm = ACL_READ, .id = kListed},
                {.tag = ACL_GROUP_OBJ, .perm = 0},
                {.tag = ACL_MASK, .perm = ACL_READ},
                {.tag = ACL_OTHER, .perm = 0}});
  ASSERT_THAT(BackingSetxattr(with_list, "system.posix_acl_access", acl, 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx on_server, Fresh(with_list));
  Pin("m5.server_mode",
      absl::StrFormat("%o", on_server.stx_mode & kPermissionBits), "640");

  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string client_with = absl::StrCat(nfs, "/with_list");
  std::string client_plain = absl::StrCat(nfs, "/plain");
  ASSERT_OK_AND_ASSIGN(struct statx seen, Fresh(client_with));
  Pin("m5.client_mode", absl::StrFormat("%o", seen.stx_mode & kPermissionBits),
      "640");
  char buf[kXattrBuffer];
  Pin("m5.client_getxattr_posix_acl_access",
      Describe(BackingGetxattr(client_with, "system.posix_acl_access", buf,
                               sizeof buf)),
      "EOPNOTSUPP");
  Pin("m5.client_getxattr_nfs4_acl",
      Describe(
          BackingGetxattr(client_with, "system.nfs4_acl", buf, sizeof buf)),
      "OK");

  auto open_as = [](uid_t uid, gid_t gid, const std::string &path) {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(FileDescriptor fd,
                           BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
          RETURN_IF_ERROR(ReadOneByte(fd));
          return std::string("read");
        },
        Identity{.uid = uid, .gid = gid, .groups = {}});
  };
  Pin("m5.owner_opens_with_list",
      Describe(open_as(kOwner, kGroup, client_with)), "OK");
  Pin("m5.listed_opens_with_list",
      Describe(open_as(kListed, kOtherGroup, client_with)), "OK");
  Pin("m5.member_opens_with_list",
      Describe(open_as(kMember, kGroup, client_with)), "EACCES");
  Pin("m5.member_opens_with_list_on_the_server",
      Describe(open_as(kMember, kGroup, with_list)), "EACCES");
  Pin("m5.other_opens_with_list",
      Describe(open_as(kMember, kOtherGroup, client_with)), "EACCES");
  // The control: the same mode and no list. The server lets the member in
  // too, so the one difference the list makes is the refusal.
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), plain, 0640, 0), IsOk());
  Pin("m5.member_opens_plain_0640",
      Describe(open_as(kMember, kGroup, client_plain)), "OK");

  // NFSv3: no POSIX ACL either (the guest's knfsd has no NFSACL side
  // protocol: CONFIG_NFSD_V3_ACL is not selected), and the same refusals.
  ASSERT_OK_AND_ASSIGN(std::string nfs3,
                       MountExport(NfsClientVersion::kV3, "nolock"));
  std::string v3_with = absl::StrCat(nfs3, "/with_list");
  Pin("m5.v3.getxattr_posix_acl_access",
      Describe(
          BackingGetxattr(v3_with, "system.posix_acl_access", buf, sizeof buf)),
      "ENODATA");
  Pin("m5.v3.member_opens_with_list",
      Describe(open_as(kMember, kGroup, v3_with)), "EACCES");
  Pin("m5.v3.listed_opens_with_list",
      Describe(open_as(kListed, kOtherGroup, v3_with)), "OK");
}

// Users of these cases: the owner of the file, and one who is nobody to it.
constexpr uid_t kOwnerUid = 1000;
constexpr gid_t kOwnerGid = 2000;
constexpr uid_t kStrangerUid = 4000;
constexpr gid_t kStrangerGid = 5000;

// Makes `path` a file of kOwnerUid and kOwnerGid with `mode`.
absl::Status MakeOwned(const std::string &path, mode_t mode) {
  RETURN_IF_ERROR(WriteFile(path, "text"));
  RETURN_IF_ERROR(BackingFchownat(DirFd::Cwd(), path, kOwnerUid, kOwnerGid, 0));
  return BackingFchmodat(DirFd::Cwd(), path, mode, 0);
}

// What `fn` gives a program that is `uid` in `gid` and holds nothing more.
std::string ResultAs(uid_t uid, gid_t gid,
                     absl::FunctionRef<absl::Status()> fn) {
  return Describe(InChild(
      [&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(fn());
        return std::string();
      },
      Identity{.uid = uid, .gid = gid, .groups = {}}));
}

std::string ModeOf(const absl::StatusOr<struct statx> &stx) {
  if (!stx.ok()) return Describe(stx);
  return absl::StrFormat("%o", stx->stx_mode & kPermissionBits);
}

// access(2) through a descriptor that root opened is the server's answer for
// who asks, by the ACL and not by the mode, asked once by each process: the
// client remembers it (fs/nfs/dir.c:nfs_do_access).
TEST_F(NfsFactsTest, AccessThroughADescriptorIsTheServersAnswerForTheCaller) {
  constexpr uid_t kListed = 3000;
  std::string on_server = absl::StrCat(ServerDir(), "/f");
  ASSERT_THAT(MakeOwned(on_server, 0600), IsOk());
  ASSERT_THAT(BackingSetxattr(
                  on_server, "system.posix_acl_access",
                  PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                            {.tag = ACL_USER, .perm = ACL_READ, .id = kListed},
                            {.tag = ACL_GROUP_OBJ, .perm = 0},
                            {.tag = ACL_MASK, .perm = ACL_READ},
                            {.tag = ACL_OTHER, .perm = 0}}),
                  0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), absl::StrCat(nfs, "/f"), O_PATH));
  auto ask_twice = [&](uid_t uid, gid_t gid) {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          auto ask = [&] {
            return Describe(
                BackingFaccessat(fd, "", R_OK, AT_EMPTY_PATH | AT_EACCESS));
          };
          std::string first = ask();
          return absl::StrCat(first, ",", ask());
        },
        Identity{.uid = uid, .gid = gid, .groups = {}});
  };
  ASSERT_OK_AND_ASSIGN(OpCounts before, MountOps(nfs));
  EXPECT_THAT(ask_twice(kListed, kStrangerGid),
              absl_testing::IsOkAndHolds("OK,OK"));
  EXPECT_THAT(ask_twice(kStrangerUid, kOwnerGid),
              absl_testing::IsOkAndHolds("EACCES,EACCES"));
  ASSERT_OK_AND_ASSIGN(OpCounts after, MountOps(nfs));
  EXPECT_EQ(CallsOf(Delta(before, after), "ACCESS"), 2u)
      << Describe(Delta(before, after));
}

// A truncate by path is asked of the server as the caller. One by a descriptor
// goes as who opened that, whoever calls (fs/nfs/nfs4proc.c:
// nfs4_proc_setattr's ATTR_FILE).
TEST_F(NfsFactsTest, AnFtruncateGoesAsWhoOpenedTheDescriptor) {
  std::string on_server = absl::StrCat(ServerDir(), "/f");
  ASSERT_THAT(MakeOwned(on_server, 0600), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string path = absl::StrCat(nfs, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor roots,
                       BackingOpenat(DirFd::Cwd(), path, O_RDWR));
  Pin("truncate.stranger_by_path",
      ResultAs(kStrangerUid, kStrangerGid,
               [&] { return BackingTruncate(path, 1); }),
      "EACCES");
  Pin("truncate.stranger_by_roots_descriptor",
      ResultAs(kStrangerUid, kStrangerGid,
               [&] { return BackingFtruncate(roots, 1); }),
      "OK");
  ASSERT_OK_AND_ASSIGN(struct statx now, Fresh(on_server));
  EXPECT_EQ(now.stx_size, 1u);
}

// A truncate by a caller without CAP_FSETID takes setuid and setgid off a file
// on a disk. The NFS client leaves that to the server (fs/nfs/inode.c:
// nfs_setattr), and a Linux one keeps them (fs/nfsd/vfs.c:
// nfsd_sanitize_attrs).
TEST_F(NfsFactsTest, ATruncateKeepsSetuidOnTheServer) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  for (std::string_view where : {"disk", "nfs"}) {
    std::string on_server = absl::StrCat(ServerDir(), "/", where);
    ASSERT_THAT(MakeOwned(on_server, 06777), IsOk());
    std::string path =
        where == "disk" ? on_server : absl::StrCat(nfs, "/", where);
    EXPECT_EQ(ResultAs(kStrangerUid, kStrangerGid,
                       [&] { return BackingTruncate(path, 1); }),
              "OK")
        << where;
    Pin(absl::StrCat("truncate.setuid.", where), ModeOf(Fresh(on_server)),
        where == "disk" ? "777" : "6777");
  }
}

// A chown to the group that a file has, or to the owner, takes setuid, and
// setgid where the group may execute, from the mode that the server has by then
// (fs/nfsd/vfs.c: nfsd_sanitize_attrs), and its reply brings that mode to a
// client that had an older one (fs/nfs/nfs4proc.c:nfs4_do_setattr).
TEST_F(NfsFactsTest, AChownToTheIdItHasTakesSetuidFromTheServersMode) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  struct Case {
    std::string_view name;
    mode_t before;
    mode_t on_server;
    std::string_view after;
  };
  for (const Case &c : {Case{.name = "group_executes",
                             .before = 06755,
                             .on_server = 06715,
                             .after = "715"},
                        Case{.name = "group_does_not",
                             .before = 06755,
                             .on_server = 06705,
                             .after = "2705"}}) {
    for (bool by_owner : {false, true}) {
      std::string name = absl::StrCat(c.name, by_owner ? ".owner" : ".group");
      std::string on_server = absl::StrCat(ServerDir(), "/", name);
      std::string path = absl::StrCat(nfs, "/", name);
      ASSERT_THAT(MakeOwned(on_server, c.before), IsOk());
      auto known = [&] {
        return ModeOf(
            BackingStatx(DirFd::Cwd(), path, AT_STATX_DONT_SYNC, STATX_MODE));
      };
      ASSERT_THAT(Fresh(path), IsOk());
      ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), on_server, c.on_server, 0),
                  IsOk());
      EXPECT_EQ(known(), "6755") << name;
      ASSERT_THAT(
          BackingFchownat(DirFd::Cwd(), path,
                          by_owner ? kOwnerUid : static_cast<uid_t>(-1),
                          by_owner ? static_cast<gid_t>(-1) : kOwnerGid, 0),
          IsOk());
      Pin(absl::StrCat("chown.", name, ".on_the_server"),
          ModeOf(Fresh(on_server)), c.after);
      Pin(absl::StrCat("chown.", name, ".known_to_the_client"), known(),
          c.after);
    }
  }
}

// The names of an object's xattrs, for one who may not read it: a disk gives
// them all, a server refuses (fs/nfsd/nfs4proc.c:nfsd4_listxattrs), and a
// client that has already heard so leaves the user.* ones out
// (fs/nfs/nfs4proc.c:nfs4_listxattr_nfs4_user).
TEST_F(NfsFactsTest, ListingXattrsNeedsTheRightToReadTheObject) {
  std::string on_server = absl::StrCat(ServerDir(), "/f");
  ASSERT_THAT(MakeOwned(on_server, 0600), IsOk());
  ASSERT_THAT(
      BackingSetxattr(on_server, "user.a", std::vector<uint8_t>{'1'}, 0),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string path = absl::StrCat(nfs, "/f");
  auto names = [](const std::string &of, bool ask_first) {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          if (ask_first) {
            EXPECT_EQ(
                Describe(BackingFaccessat(DirFd::Cwd(), of, R_OK, AT_EACCESS)),
                "EACCES");
          }
          std::string list(kXattrBuffer, 0);
          ASSIGN_OR_RETURN(size_t size,
                           BackingListxattr(of, list.data(), list.size()));
          list.resize(size);
          return absl::StrReplaceAll(list, {{std::string(1, 0), ";"}});
        },
        Identity{.uid = kStrangerUid, .gid = kStrangerGid, .groups = {}});
  };
  EXPECT_THAT(names(on_server, /*ask_first=*/false),
              absl_testing::IsOkAndHolds("user.a;"));
  Pin("listxattr.first", Describe(names(path, /*ask_first=*/false)), "EACCES");
  EXPECT_THAT(names(path, /*ask_first=*/true),
              absl_testing::IsOkAndHolds("system.nfs4_acl;"));
}

// Whom the directory of an object lets search it, for a request that has only
// the object's handle, on a server that has nothing in memory. With
// subtree_check nfsd is the user who asks before it opens the handle
// (fs/nfsd/nfsfh.c:nfsd_set_fh_dentry), and the directory's owner, mode and ACL
// decide, with all the user's groups; without, nobody asks the directory.
TEST_F(NfsFactsTest, ADirectoryIsSearchedAsWhoSendsTheHandleOfWhatIsInIt) {
  std::vector<std::pair<std::string_view, Identity>> users = {
      {"stranger", {.uid = kStrangerUid, .gid = kStrangerGid, .groups = {}}},
      {"member",
       {.uid = kSearchMember, .gid = kStrangerGid, .groups = {kSearchers}}},
      {"listed", {.uid = kSearchListed, .gid = kStrangerGid, .groups = {}}}};
  ASSERT_NO_FATAL_FAILURE(MakeSearched());
  ASSERT_THAT(Export(",crossmnt"), IsOk());
  for (const auto &[who, user] : users) {
    ASSERT_OK_AND_ASSIGN(std::string read, ReadByHandle(user));
    Pin(absl::StrCat("search.plain.", who), read, "OK");
  }
  ASSERT_THAT(ExportWithSubtreeCheck(",crossmnt"), IsOk());
  for (const auto &[who, user] : users) {
    ASSERT_OK_AND_ASSIGN(std::string read, ReadByHandle(user));
    Pin(absl::StrCat("search.subtree.", who), read,
        who == "stranger" ? "ESTALE" : "OK");
  }
}

// The list that a Linux server makes of its own POSIX one
// (fs/nfsd/nfs4acl.c:_posix_to_nfsv4_one) names users and groups by their
// numbers (sec=sys; fs/nfsd/nfs4idmap.c:encode_name_from_id), and says, read as
// dcfs/nfs4_acl.h reads it, what that one did, but for the bits of each entry
// that the mask takes away.
TEST_F(NfsFactsTest, AnAclOfTheServersIsThePosixOneLessItsMasksBits) {
  constexpr uid_t kUser = 3000;
  constexpr gid_t kGroup = 6000;
  std::string on_server = absl::StrCat(ServerDir(), "/f");
  ASSERT_THAT(MakeOwned(on_server, 0600), IsOk());
  auto list = [&](uint16_t user, uint16_t group) {
    return PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                     {.tag = ACL_USER, .perm = user, .id = kUser},
                     {.tag = ACL_GROUP_OBJ, .perm = ACL_READ},
                     {.tag = ACL_GROUP, .perm = group, .id = kGroup},
                     {.tag = ACL_MASK, .perm = kReadExecute},
                     {.tag = ACL_OTHER, .perm = 0}});
  };
  ASSERT_THAT(BackingSetxattr(
                  on_server, "system.posix_acl_access",
                  list(kReadWrite | ACL_EXECUTE, ACL_WRITE | ACL_EXECUTE), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string nfs4(kXattrBuffer, 0);
  ASSERT_OK_AND_ASSIGN(
      size_t size, BackingGetxattr(absl::StrCat(nfs, "/f"), "system.nfs4_acl",
                                   nfs4.data(), nfs4.size()));
  nfs4.resize(size);
  EXPECT_THAT(nfs4, testing::HasSubstr("3000"));
  EXPECT_THAT(nfs4, testing::HasSubstr("6000"));
  ASSERT_OK_AND_ASSIGN(std::string posix,
                       PosixAclOf(nfs4, /*is_directory=*/false));
  EXPECT_THAT(std::vector<uint8_t>(posix.begin(), posix.end()),
              testing::ElementsAreArray(list(kReadExecute, ACL_EXECUTE)));
}

// A new ACL gives the file the mode that has the ACL's mask for the group
// (fs/posix_acl.c:posix_acl_equiv_mode). The client that sets it asks for that
// unless it has a delegation of the file: then it asks for no more than what it
// has marked, and the set does not mark the mode
// (fs/nfs/nfs4proc.c:__nfs4_proc_set_acl, nfs4_bitmap_copy_adjust). A chown to
// the same owner has it ask, always (nfs4_do_setattr).
TEST_F(NfsDelegationFactsTest, AChownHasTheClientAskForTheModeOfANewAcl) {
  constexpr char kList[] = "system.nfs4_acl";
  std::string listed = absl::StrCat(ServerDir(), "/listed");
  std::string on_server = absl::StrCat(ServerDir(), "/f");
  for (const std::string &path :
       {listed, on_server, absl::StrCat(ServerDir(), "/unopened")}) {
    ASSERT_THAT(MakeOwned(path, 0600), IsOk());
  }
  ASSERT_THAT(
      BackingSetxattr(listed, "system.posix_acl_access",
                      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                                {.tag = ACL_USER, .perm = ACL_READ, .id = 3000},
                                {.tag = ACL_GROUP_OBJ, .perm = 0},
                                {.tag = ACL_MASK, .perm = ACL_READ},
                                {.tag = ACL_OTHER, .perm = 0}}),
                      0),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string list(kXattrBuffer, 0);
  ASSERT_OK_AND_ASSIGN(size_t size,
                       BackingGetxattr(absl::StrCat(nfs, "/listed"), kList,
                                       list.data(), list.size()));
  list.resize(size);

  std::string file = absl::StrCat(nfs, "/f");
  auto mode_of = [](const std::string &path) {
    return ModeOf(BackingStatx(DirFd::Cwd(), path, 0, STATX_MODE));
  };
  // The client gets a delegation by its open.
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), file, O_RDWR));
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::Cwd(), on_server, 0, STATX_INO));
  EXPECT_THAT(ServerDelegated(stx.stx_ino), IsOkAndHolds(true));
  EXPECT_EQ(mode_of(file), "600");
  ASSERT_THAT(BackingSetxattr(file, kList, BlobOf(list), 0), IsOk());
  EXPECT_EQ(mode_of(file), "600");
  ASSERT_THAT(
      BackingFchownat(DirFd::Cwd(), file, kOwnerUid, static_cast<gid_t>(-1), 0),
      IsOk());
  EXPECT_EQ(mode_of(file), "640");
  EXPECT_EQ(mode_of(on_server), "640");

  // A file that nobody has opened has none, and the set is enough.
  std::string unopened = absl::StrCat(nfs, "/unopened");
  EXPECT_EQ(mode_of(unopened), "600");
  ASSERT_THAT(BackingSetxattr(unopened, kList, BlobOf(list), 0), IsOk());
  EXPECT_EQ(mode_of(unopened), "640");
}

// The calls made between one Note and the next, by the step it names.
class StepCounter {
 public:
  StepCounter(std::string mount, OpCounts start)
      : mount_(std::move(mount)), before_(std::move(start)) {}

  absl::Status Note(std::string_view step) {
    ASSIGN_OR_RETURN(OpCounts after, MountOps(mount_));
    for (const auto &[op, calls] : Delta(before_, after)) {
      steps_[std::string(step)][op] += calls;
    }
    before_ = std::move(after);
    return absl::OkStatus();
  }
  const absl::btree_map<std::string, OpCounts> &steps() const { return steps_; }

 private:
  std::string mount_;
  OpCounts before_;
  absl::btree_map<std::string, OpCounts> steps_;
};

// The calls of `step` in `steps`, none if it made none.
OpCounts StepCalls(const absl::btree_map<std::string, OpCounts> &steps,
                   std::string_view step) {
  auto found = steps.find(step);
  return found == steps.end() ? OpCounts() : found->second;
}

// The calls of each step over ten files, a DELEGRETURN left out (nfsd recalls
// delegations by itself): the open of the reopen is one OPEN each or, when the
// client holds a delegation, the ACCESS it checks first and no OPEN; the close
// of it is a CLOSE each on a client of Linux 6.12 and none from 6.18; then
// one GETACL and one LISTXATTRS each. A step that made no call is checked
// too: each of these is required.
void ExpectColdCalls(const absl::btree_map<std::string, OpCounts> &steps) {
  absl::btree_map<std::string, OpCounts> counted;
  for (const auto &[step, all] : steps) {
    OpCounts counts = all;
    counts.erase("DELEGRETURN");
    if (counts.empty()) continue;
    Fact(absl::StrCat("m11.", step, ".ten_files"), Describe(counts));
    counted[step] = std::move(counts);
  }
  OpCounts reopen = StepCalls(counted, "4_reopen_for_generation");
  EXPECT_EQ(CallsOf(reopen, "OPEN") + CallsOf(reopen, "OPEN_NOATTR") +
                CallsOf(reopen, "ACCESS"),
            10u)
      << Describe(reopen);
  OpCounts close = StepCalls(counted, "6_close_of_the_reopen");
  EXPECT_EQ(CallsOf(close, "CLOSE"), KernelAtLeast(kLinux618) ? 0u : 10u)
      << Describe(close);
  OpCounts access_list = StepCalls(counted, "7_access_list");
  EXPECT_EQ(CallsOf(access_list, "GETACL"), 10u) << Describe(access_list);
  OpCounts names = StepCalls(counted, "8_xattr_names");
  EXPECT_EQ(CallsOf(names, "LISTXATTRS"), 10u) << Describe(names);
  for (const auto &[step, counts] : counted) {
    if (step != "4_reopen_for_generation" && step != "6_close_of_the_reopen" &&
        step != "7_access_list" && step != "8_xattr_names") {
      ADD_FAILURE() << "calls in " << step << ": " << Describe(counts);
    }
  }
}

// M11: the calls of a cold listing, per regular file, as dcfs makes it
// (dcfs/backing.cc: an O_PATH open of the name, statx, the handle, the
// reopen for FS_IOC_GETVERSION, the ACL and the xattr names): the
// operations each step sends, summed over ten files on a client with nothing
// cached (the ioctl itself is nfs_backing_test's: ENOTTY).
TEST_F(NfsDelegationFactsTest, TheCallsOfAColdListingPerFile) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  constexpr int kFiles = 10;
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/f", i), "hello"), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(nfs, Remount(NfsClientVersion::kV42));
  dir = absl::StrCat(nfs, "/d");
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir_fd,
                       BackingOpenat(DirFd::Cwd(), dir, O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(OpCounts start, MountOps(nfs));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(dir));
  ASSERT_EQ(names.size(), static_cast<size_t>(kFiles));
  ASSERT_OK_AND_ASSIGN(OpCounts listed, MountOps(nfs));

  StepCounter counter(nfs, listed);
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(dir_fd, name, O_PATH | O_NOFOLLOW));
    ASSERT_THAT(counter.Note("1_open_o_path"), IsOk());
    ASSERT_THAT(BackingStatx(fd, "", AT_EMPTY_PATH, kMask), IsOk());
    ASSERT_THAT(counter.Note("2_statx"), IsOk());
    ASSERT_THAT(Handle::OfDescriptor(fd), IsOk());
    ASSERT_THAT(counter.Note("3_handle"), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor again,
          BackingOpenat(DirFd::Cwd(), ProcFdPath(fd), O_RDONLY));
      ASSERT_THAT(counter.Note("4_reopen_for_generation"), IsOk());
    }
    ASSERT_THAT(counter.Note("6_close_of_the_reopen"), IsOk());
    char buf[kXattrBuffer];
    ASSERT_THAT(
        BackingGetxattr(ProcFdPath(fd), "system.nfs4_acl", buf, sizeof buf),
        IsOk());
    ASSERT_THAT(counter.Note("7_access_list"), IsOk());
    ASSERT_THAT(BackingListxattr(ProcFdPath(fd), buf, sizeof buf), IsOk());
    ASSERT_THAT(counter.Note("8_xattr_names"), IsOk());
  }
  // The lookups and the attributes came with the READDIR (the client asks
  // for them with the names, and keeps them), so no step before the reopen
  // has a call.
  ExpectColdCalls(counter.steps());
  EXPECT_EQ(CallsOf(Delta(start, listed), "READDIR"), 1u);
}

// An NFS mount cannot be idmapped (no FS_ALLOW_IDMAP:
// fs/namespace.c:can_idmap_mount), so an automount point of its keeps the owner
// that it shows, whatever kernel.overflowuid is. A mount of the disk below the
// export can, so the refusal is of NFS.
TEST_F(NfsFactsTest, AnNfsMountCannotBeIdmapped) {
  constexpr uid_t kMappedTo = 1000;  // chosen
  ASSERT_THAT(Export(""), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(kMappedTo));
  auto idmap = [&](const std::string &mount) -> absl::Status {
    ASSIGN_OR_RETURN(
        FileDescriptor tree,
        syscalls::open_tree(DirFd::kCwd, mount, 1 /* OPEN_TREE_CLONE */));
    return IdmapDetachedMount(tree, userns);
  };
  EXPECT_THAT(idmap(ServerDir()), IsOk());
  EXPECT_EQ(StatusToErrno(idmap(nfs)), EINVAL);
}

// M2 and M1: a clone (open_tree) of an NFS mount and of its automounted
// child. The server exports a directory with crossmnt, with a file system
// of its own below it. In the clone of the parent the child is an
// automount point the kernel will not follow (a mount onto the clone fails:
// fs/namespace.c:do_add_mount, the clone is not in a namespace), which
// statx says by STATX_ATTR_AUTOMOUNT and a device of the parent's. The
// child's own clone is of the automounted mount.
TEST_F(NfsFactsTest, ACloneOfAnNfsMountAndOfItsAutomountedChild) {
  ASSERT_THAT(MountBelow("/dev/dcfs-scsi/sdb", "child"), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/top"), "top"), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/child/cf"), "child"),
              IsOk());
  ASSERT_THAT(Export(",crossmnt"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));

  constexpr unsigned kMountIdUnique = 0x4000;  // STATX_MNT_ID_UNIQUE
  constexpr unsigned kAutomount = 0x1000;      // STATX_ATTR_AUTOMOUNT
  auto describe = [&](const struct statx &sx) {
    return absl::StrCat("dev=", sx.stx_dev_major, ":", sx.stx_dev_minor,
                        " ino=", sx.stx_ino, " mnt_id=", sx.stx_mnt_id,
                        " automount=", (sx.stx_attributes & kAutomount) != 0);
  };
  ASSERT_OK_AND_ASSIGN(
      struct statx root,
      BackingStatx(DirFd::Cwd(), nfs, AT_NO_AUTOMOUNT, kMask | kMountIdUnique));
  Fact("m1.original_root", describe(root));

  // As dcfs's CloneSource does: the clone (an O_PATH descriptor in an
  // anonymous mount namespace), a real descriptor of its root, and the
  // clone's own closed, which dissolves the namespace (fs/namespace.c:
  // dissolve_on_fput): nothing can be mounted on the clone after that.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::Cwd(), nfs, 1 /* OPEN_TREE_CLONE */));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone_root_fd,
                       BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(clone.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct statx clone_root,
      BackingStatx(clone_root_fd, "", AT_EMPTY_PATH, kMask | kMountIdUnique));
  Fact("m1.clone_root", describe(clone_root));
  EXPECT_NE(clone_root.stx_mnt_id, root.stx_mnt_id);
  EXPECT_EQ(clone_root.stx_ino, root.stx_ino);

  // M2: the child, in the parent's clone.
  ASSERT_OK_AND_ASSIGN(struct statx child_in_clone,
                       BackingStatx(clone_root_fd, "child",
                                    AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT,
                                    kMask | kMountIdUnique));
  Fact("m2.child_in_clone_statx", describe(child_in_clone));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor child_path,
      BackingOpenat(clone_root_fd, "child", O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(
      struct statx child_by_fd,
      BackingStatx(child_path, "", AT_EMPTY_PATH, kMask | kMountIdUnique));
  Fact("m2.child_in_clone_by_o_path_fd", describe(child_by_fd));
  EXPECT_NE(child_by_fd.stx_attributes & kAutomount, 0u);
  EXPECT_NE(child_in_clone.stx_attributes & kAutomount, 0u);
  EXPECT_NE(child_in_clone.stx_ino, root.stx_ino);
  EXPECT_EQ(child_by_fd.stx_dev_major, root.stx_dev_major);
  EXPECT_EQ(child_by_fd.stx_dev_minor, root.stx_dev_minor);
  // An open with O_DIRECTORY follows the automount, which is refused on a
  // clone that is in no namespace (fs/namespace.c:do_add_mount, EINVAL). Not
  // an O_RDONLY open of the stub, which makes the kernel WARN
  // (fs/open.c:do_dentry_open).
  absl::StatusOr<FileDescriptor> followed =
      BackingOpenat(clone_root_fd, "child", O_PATH | O_DIRECTORY);
  Pin("m2.child_in_clone_followed", Describe(followed), "EINVAL");

  // M1, a handle opened on the clone of the parent.
  ASSERT_OK_AND_ASSIGN(Handle top, Handle::Of(absl::StrCat(nfs, "/top")));
  absl::StatusOr<FileDescriptor> by_handle = top.Open(clone_root_fd, O_RDONLY);
  Pin("m1.open_by_handle_on_the_clone",
      by_handle.ok()
          ? absl::StrCat("OK read=", Describe(ReadOneByte(*by_handle)))
          : Describe(by_handle),
      "OK read=OK");

  // M1, the automounted child: opening the path follows the automount, and
  // the clone is of the new mount.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor child_clone,
      syscalls::open_tree(DirFd::Cwd(), absl::StrCat(nfs, "/child"),
                          1 /* OPEN_TREE_CLONE */));
  ASSERT_OK_AND_ASSIGN(FileDescriptor child_dir,
                       BackingOpenat(child_clone, ".", O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(child_clone.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct statx child_root,
      BackingStatx(child_dir, "", AT_EMPTY_PATH, kMask | kMountIdUnique));
  Fact("m1.child_clone_root", describe(child_root));
  EXPECT_NE(child_root.stx_mnt_id, root.stx_mnt_id);
  EXPECT_NE(child_root.stx_mnt_id, clone_root.stx_mnt_id);
  EXPECT_EQ(child_root.stx_attributes & kAutomount, 0u);
  EXPECT_NE(child_root.stx_dev_minor, root.stx_dev_minor);
  ASSERT_OK_AND_ASSIGN(Handle cf, Handle::Of(absl::StrCat(nfs, "/child/cf")));
  absl::StatusOr<FileDescriptor> child_by_handle = cf.Open(child_dir, O_RDONLY);
  Pin("m1.open_by_handle_on_the_child_clone",
      child_by_handle.ok()
          ? absl::StrCat("OK read=", Describe(ReadOneByte(*child_by_handle)))
          : Describe(child_by_handle),
      "OK read=OK");

  // M2 again, now that the client has the child mounted on the original: in the
  // parent's clone the directory is the automount point it was.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor path_after,
      BackingOpenat(clone_root_fd, "child", O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(
      struct statx after,
      BackingStatx(path_after, "", AT_EMPTY_PATH, kMask | kMountIdUnique));
  Fact("m2.child_in_clone_after_the_automount", describe(after));
  EXPECT_EQ(describe(after), describe(child_by_fd));
}

// listxattr names the ACLs that NFSv4 makes from an object's other
// attributes for every object alike, but a symlink, which lists none: what it
// asks is the server's abilities, not the inode (fs/nfs/nfs4proc.c:
// nfs4_xattr_list_nfs4_acl and its two neighbours, Linux v6.18), and a
// symlink's inode has no listxattr. dcfs reads the names of the root alone.
TEST_F(NfsFactsTest, EveryObjectButASymlinkListsTheAcl) {
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/file")), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(ServerDir(), "/directory")), IsOk());
  ASSERT_THAT(BackingSymlinkat("file", DirFd::Cwd(),
                               absl::StrCat(ServerDir(), "/symlink")),
              IsOk());
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), absl::StrCat(ServerDir(), "/fifo"),
                             S_IFIFO | 0600, 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  auto lists = [&](const std::string &path) -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::Cwd(), path, O_PATH | O_NOFOLLOW));
    char buf[kXattrBuffer];
    ASSIGN_OR_RETURN(size_t size,
                     BackingListxattr(ProcFdPath(fd), buf, sizeof buf));
    std::vector<std::string_view> names =
        absl::StrSplit(std::string_view(buf, size), '\0', absl::SkipEmpty());
    std::erase_if(names, [](std::string_view name) {
      return !absl::StartsWith(name, "system.nfs4_");
    });
    return absl::StrJoin(names, " ");
  };
  ASSERT_OK_AND_ASSIGN(std::string root, lists(nfs));
  Fact("xattr.access_lists", root);
  EXPECT_THAT(root, testing::HasSubstr("system.nfs4_acl"));
  EXPECT_THAT(lists(absl::StrCat(nfs, "/symlink")),
              absl_testing::IsOkAndHolds(""));
  for (std::string_view name : {"/file", "/directory", "/fifo"}) {
    EXPECT_THAT(lists(absl::StrCat(nfs, name)),
                absl_testing::IsOkAndHolds(root))
        << name;
  }
}

// The server makes the list from the mode where the file has none of its own
// (fs/nfsd/nfs4acl.c:nfsd4_get_nfs4_acl, Linux v6.18): a chmod changes it.
TEST_F(NfsFactsTest, TheAclChangesWithTheMode) {
  ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/file")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string path = absl::StrCat(nfs, "/file");
  auto acl_at = [&](mode_t mode) -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, mode, 0));
    std::string value(kXattrBuffer, 0);
    ASSIGN_OR_RETURN(size_t size, BackingGetxattr(path, "system.nfs4_acl",
                                                  value.data(), value.size()));
    value.resize(size);
    return value;
  };
  ASSERT_OK_AND_ASSIGN(std::string owner_only, acl_at(0600));
  ASSERT_OK_AND_ASSIGN(std::string all_read, acl_at(0644));
  EXPECT_NE(owner_only, all_read);
  EXPECT_THAT(acl_at(0600), absl_testing::IsOkAndHolds(owner_only));
}

// The next names of the open directory `dir`, of one getdents64 (64 KiB, as
// dcfs reads them): empty at the end.
absl::StatusOr<std::vector<std::string>> NextNames(const FileDescriptor &dir) {
  constexpr size_t kBatchBytes = size_t{64} * 1024;
  std::vector<char> buf(kBatchBytes);
  ASSIGN_OR_RETURN(ssize_t size,
                   BackingGetdents64(dir, buf.data(), buf.size()));
  std::vector<std::string> names;
  RETURN_IF_ERROR(ForEachDirentName(
      std::span<const char>(buf).first(static_cast<size_t>(size)),
      [&](std::string_view name) { names.emplace_back(name); }));
  return names;
}

// Opens and stats each of `names`, as dcfs's probe of a child does.
absl::Status LookUp(const FileDescriptor &dir,
                    const std::vector<std::string> &names) {
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(dir, name, O_PATH | O_NOFOLLOW));
    RETURN_IF_ERROR(BackingStatx(fd, "", AT_EMPTY_PATH, kMask).status());
  }
  return absl::OkStatus();
}

// What a cold listing of a directory of many getdents64 batches asks the server
// for. The client asks for the handles and attributes with the names at a
// directory's start, and further on only if its entries were looked up since
// the last batch (fs/nfs/dir.c:nfs_use_readdirplus, Linux v6.12 and v6.18). So
// a reader that takes all names first, and then looks each up, pays a call for
// each name after the first batch; one that looks up a batch before it takes
// the next does not.
TEST_F(NfsFactsTest, TheCallsOfAColdListingOfManyNames) {
  constexpr int kFiles = 5000;
  for (std::string_view name : {"names_first", "in_turn"}) {
    std::string dir = absl::StrCat(ServerDir(), "/", name);
    ASSERT_THAT(Mkdir(dir), IsOk());
    for (int i = 0; i < kFiles; ++i) {
      ASSERT_THAT(WriteFile(absl::StrFormat("%s/file%05d", dir, i)), IsOk());
    }
  }
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));

  absl::btree_map<std::string, OpCounts> calls;
  for (std::string_view name : {"names_first", "in_turn"}) {
    bool in_turn = name == "in_turn";
    ASSERT_OK_AND_ASSIGN(OpCounts before, MountOps(nfs));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor dir,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(nfs, "/", name),
                      O_RDONLY | O_DIRECTORY));
    std::vector<std::string> all;
    while (true) {
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, NextNames(dir));
      if (names.empty()) break;
      if (in_turn) ASSERT_THAT(LookUp(dir, names), IsOk());
      all.insert(all.end(), names.begin(), names.end());
    }
    if (!in_turn) ASSERT_THAT(LookUp(dir, all), IsOk());
    EXPECT_EQ(all.size(), static_cast<size_t>(kFiles));
    ASSERT_OK_AND_ASSIGN(OpCounts after, MountOps(nfs));
    calls[std::string(name)] = Delta(before, after);
    Fact(absl::StrCat("m11.many.", name), Describe(calls[std::string(name)]));
  }
  // chosen: a tenth of the files; measured 4,687 and 1 on Linux 6.18.
  constexpr uint64_t kFew = kFiles / 10;
  EXPECT_GT(CallsOf(calls["names_first"], "LOOKUP"), kFiles - kFew);
  EXPECT_LT(CallsOf(calls["in_turn"], "LOOKUP"), kFew);
}

struct PassthroughOptions {
  // Keeps the server's own descriptor of the backing file after the open,
  // for a FLUSH to use; otherwise it is closed as soon as the kernel has
  // its own reference (the backing id), as dcfs does.
  bool keep_backing_open = false;
  // What a FLUSH is answered with: 0 (what dcfs does now), or the error of a
  // dup and close of the kept descriptor, which runs the NFS client's flush
  // as a program's own close(2) does (fs/open.c:filp_flush). An FSYNC is an
  // fsync(2) of the kept descriptor in both.
  enum class Flush { kNothing, kDupClose };
  Flush flush = Flush::kNothing;
};

// A FUSE server of one file, whose open registers a file of the NFS mount as
// the passthrough backing (what dcfs does for a regular file): LOOKUP of "f",
// GETATTR, OPEN with a backing id, and an answer for whatever else the kernel
// asks (no reply at all for FORGET, ENOSYS for the rest). It runs on a thread
// of its own until the mount goes (the device then reads ENODEV).
// clang's -Wthread-safety-negative reads `!mutex_` in an annotation through
// an operator! that answers the mutex itself, which absl::Mutex lacks (clang's
// thread safety analysis documentation, "Negative capabilities").
[[maybe_unused]] const absl::Mutex &operator!(const absl::Mutex &mutex) {
  // The analysis wants the mutex itself back, not a copy.
  // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter)
  return mutex;
}

class PassthroughServer {
 public:
  static constexpr std::string_view kName = "f";
  static constexpr uint64_t kFileNode = 2;
  // chosen: attributes and entries valid for as long as the test runs.
  static constexpr uint64_t kForever = uint64_t{1} << 40;
  static constexpr uint64_t kFileSize = 2 * kPage;

  static absl::StatusOr<std::unique_ptr<PassthroughServer>> Mount(
      std::string_view mountpoint, std::string_view backing_path,
      PassthroughOptions options = {}) {
    ASSIGN_OR_RETURN(
        FileDescriptor device,
        BackingOpenat(DirFd::Cwd(), "/dev/fuse", O_RDWR | O_NONBLOCK));
    std::string data = FuseMountData(device);
    // The directory may exist already: a case that fills the disk makes it
    // first.
    absl::Status made = Mkdir(mountpoint);
    if (!made.ok() && !absl::IsAlreadyExists(made)) return made;
    RETURN_IF_ERROR(
        BackingMount("nfs-passthrough", mountpoint, "fuse", 0, data.c_str()));
    ASSIGN_OR_RETURN(FileDescriptor stop, syscalls::eventfd(0));
    ASSIGN_OR_RETURN(FuseReadBuffer buffer,
                     FuseReadBuffer::OfSize(kFuseRequestBytes));
    std::unique_ptr<PassthroughServer> server(new PassthroughServer(
        std::move(device), std::move(buffer), std::move(stop),
        std::string(mountpoint), std::string(backing_path), options));
    server->thread_ = std::thread([raw = server.get()] { raw->Serve(); });
    return server;
  }

  // Unmounts and waits for the thread, which ends when the device is gone.
  absl::Status Unmount() {
    absl::Status unmounted = BackingUmount2(mountpoint_, 0);
    // A mount that stays (busy) must not keep the thread: it stops on the
    // event, and the device it closes ends the connection.
    absl::Status stopped =
        unmounted.ok() ? absl::OkStatus() : syscalls::eventfd_write(stop_, 1);
    if (thread_.joinable()) thread_.join();
    absl::Status result = unmounted;
    result.Update(stopped);
    return result;
  }

  // NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
  ~PassthroughServer() {
    if (thread_.joinable()) EXPECT_THAT(Unmount(), IsOk());
  }
  PassthroughServer(const PassthroughServer &) = delete;
  PassthroughServer &operator=(const PassthroughServer &) = delete;
  PassthroughServer(PassthroughServer &&) = delete;
  PassthroughServer &operator=(PassthroughServer &&) = delete;

  // How the INIT of this kernel went: the server's answer needs passthrough,
  // so a kernel that does not offer it is a failure of the case, not a skip.
  bool passthrough_offered() const { return passthrough_offered_; }
  int open_errors() const { return open_errors_; }
  // The READ and WRITE requests the server was sent: none when every byte
  // went through the backing file.
  int data_requests() const { return data_requests_; }

  // The file the next OPEN registers.
  void SetBackingPath(std::string path) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    backing_path_ = std::move(path);
  }

  // FUSE_DEV_IOC_BACKING_CLOSE of every id handed out: what a server does
  // once the program's open has returned (the kernel keeps its own reference
  // for each open file). Not before: the kernel looks the id up when the
  // reply is processed.
  absl::Status CloseBackingIds() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    if (!device_.valid()) return absl::OkStatus();
    for (uint32_t id : ids_) {
      RETURN_IF_ERROR(
          BackingIoctl<FUSE_DEV_IOC_BACKING_CLOSE>(device_, &id).status());
    }
    ids_.clear();
    return absl::OkStatus();
  }

 private:
  PassthroughServer(FileDescriptor device, FuseReadBuffer buffer,
                    FileDescriptor stop, std::string mountpoint,
                    std::string backing_path, PassthroughOptions options)
      : options_(options),
        buffer_(std::move(buffer)),
        device_(std::move(device)),
        stop_(std::move(stop)),
        mountpoint_(std::move(mountpoint)),
        backing_path_(std::move(backing_path)) {}

  void Reply(uint64_t unique, int error, const void *absl_nullable body,
             size_t size) {
    fuse_out_header header = {};
    header.len = static_cast<uint32_t>(sizeof header + size);
    header.error = -error;
    header.unique = unique;
    std::string bytes(reinterpret_cast<const char *>(&header), sizeof header);
    if (size > 0) bytes.append(static_cast<const char *>(body), size);
    // ENOENT: the request was interrupted meanwhile.
    absl::StatusOr<size_t> written =
        BackingWrite(device_, bytes.data(), bytes.size());
    if (!written.ok() && StatusToErrno(written.status()) != ENOENT) {
      ADD_FAILURE() << "reply failed: " << written.status();
    }
  }

  static fuse_attr AttrOf(uint64_t node) {
    fuse_attr attr = {};
    attr.ino = node;
    attr.mode =
        node == FUSE_ROOT_ID ? (S_IFDIR | kDirMode) : (S_IFREG | kFileMode);
    attr.nlink = node == FUSE_ROOT_ID ? 2 : 1;
    attr.size = node == FUSE_ROOT_ID ? 0 : kFileSize;
    attr.blksize = kPage;
    return attr;
  }

  // Closes the device on every way out of the thread, so that the kernel
  // ends a request its caller waits on with an error at once.
  class ClosesDevice {
   public:
    explicit ClosesDevice(PassthroughServer &server) : server_(server) {}
    ~ClosesDevice() { server_.CloseDevice(); }
    ClosesDevice(const ClosesDevice &) = delete;
    ClosesDevice &operator=(const ClosesDevice &) = delete;
    ClosesDevice(ClosesDevice &&) = delete;
    ClosesDevice &operator=(ClosesDevice &&) = delete;

   private:
    PassthroughServer &server_;
  };

  void CloseDevice() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    device_ = FileDescriptor();
  }

  // Waits for a request on the device; false when the server is to stop.
  bool RequestWaits() {
    std::array<syscalls::PollEntry, 2> events = {
        syscalls::PollEntry{.fd = device_, .events = POLLIN},
        syscalls::PollEntry{.fd = stop_, .events = POLLIN}};
    absl::StatusOr<int> ready =
        syscalls::poll(events, absl::InfiniteDuration());
    if (!ready.ok()) ADD_FAILURE() << ready.status();
    return ready.ok() && events[1].revents == 0;
  }

  void Serve() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    ClosesDevice closes(*this);
    while (RequestWaits()) {
      absl::StatusOr<std::span<const char>> message = buffer_.Read(device_);
      if (!message.ok()) {
        int error = StatusToErrno(message.status());
        if (error == ENOENT || error == EAGAIN) continue;
        if (error != ENODEV) ADD_FAILURE() << message.status();
        return;
      }
      Answer(Load<fuse_in_header>(*message),
             message->subspan(sizeof(fuse_in_header)));
    }
  }

  void Answer(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    switch (header.opcode) {
      case FUSE_INIT:
        OnInit(header, body);
        break;
      case FUSE_LOOKUP:
        OnLookup(header, body);
        break;
      case FUSE_GETATTR:
        OnGetattr(header);
        break;
      case FUSE_OPEN:
        OnOpen(header, body);
        break;
      case FUSE_READ:
      case FUSE_WRITE:
        ++data_requests_;
        Reply(header.unique, ENOSYS, nullptr, 0);
        break;
      case FUSE_FORGET:
      case FUSE_BATCH_FORGET:
        break;  // no reply is read for these
      case FUSE_FLUSH:
        OnFlush(header);
        break;
      case FUSE_RELEASE: {
        // The kept descriptor goes with the last release of the file.
        absl::MutexLock lock(mutex_);
        kept_backing_ = FileDescriptor();
        Reply(header.unique, 0, nullptr, 0);
        break;
      }
      case FUSE_FSYNC:
        OnFsync(header);
        break;
      case FUSE_GETXATTR:
        Reply(header.unique, ENODATA, nullptr, 0);
        break;
      default:
        Reply(header.unique, ENOSYS, nullptr, 0);
        break;
    }
  }

  void OnInit(const fuse_in_header &header, std::span<const char> body) {
    fuse_init_in in = Load<fuse_init_in>(body);
    passthrough_offered_ = ((static_cast<uint64_t>(in.flags2) << kFlags2Shift) &
                            FUSE_PASSTHROUGH) != 0;
    fuse_init_out out = {};
    out.major = FUSE_KERNEL_VERSION;
    out.minor = in.minor;
    out.flags = FUSE_INIT_EXT;
    out.flags2 = static_cast<uint32_t>(FUSE_PASSTHROUGH >> kFlags2Shift);
    out.max_stack_depth = 1;
    out.max_write = kFuseMaxWrite;
    Reply(header.unique, 0, &out, sizeof out);
  }

  void OnLookup(const fuse_in_header &header, std::span<const char> body) {
    std::string_view name(body.begin(), body.end());
    if (name.substr(0, name.find('\0')) != kName) {
      Reply(header.unique, ENOENT, nullptr, 0);
      return;
    }
    fuse_entry_out out = {};
    out.nodeid = kFileNode;
    out.generation = 1;
    out.entry_valid = kForever;
    out.attr_valid = kForever;
    out.attr = AttrOf(kFileNode);
    Reply(header.unique, 0, &out, sizeof out);
  }

  void OnGetattr(const fuse_in_header &header) {
    fuse_attr_out out = {};
    out.attr_valid = kForever;
    out.attr = AttrOf(header.nodeid);
    Reply(header.unique, 0, &out, sizeof out);
  }

  // FSYNC: an fsync(2) of the kept descriptor, or 0 if the server keeps none.
  void OnFsync(const fuse_in_header &header)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::Status result = absl::OkStatus();
    {
      absl::MutexLock lock(mutex_);
      if (kept_backing_.valid()) result = BackingFsync(kept_backing_);
    }
    Reply(header.unique, result.ok() ? 0 : StatusToErrno(result), nullptr, 0);
  }

  // FLUSH, sent for each close(2) of any descriptor of the open file.
  void OnFlush(const fuse_in_header &header)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::Status result = absl::OkStatus();
    {
      absl::MutexLock lock(mutex_);
      if (options_.flush == PassthroughOptions::Flush::kDupClose &&
          kept_backing_.valid()) {
        absl::StatusOr<FileDescriptor> again = syscalls::dup(kept_backing_);
        result = again.ok() ? again->Close() : again.status();
      }
    }
    Reply(header.unique, result.ok() ? 0 : StatusToErrno(result), nullptr, 0);
  }

  // OPEN of the file: the NFS file, opened here (as dcfs opens the backing
  // file) and registered as the passthrough backing.
  void OnOpen(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    fuse_open_in in = Load<fuse_open_in>(body);
    // The backing file is opened with the program's flags, as dcfs does.
    int flags = static_cast<int>(in.flags) & ~(O_CREAT | O_EXCL | O_NOCTTY);
    std::string path;
    {
      absl::MutexLock lock(mutex_);
      path = backing_path_;
    }
    absl::StatusOr<FileDescriptor> backing =
        BackingOpenat(DirFd::Cwd(), path, flags);
    absl::StatusOr<int> id =
        backing.ok()
            ? BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device_, *backing)
            : absl::StatusOr<int>(backing.status());
    if (!id.ok()) {
      ++open_errors_;
      Reply(header.unique, StatusToErrno(id.status()), nullptr, 0);
      return;
    }
    {
      absl::MutexLock lock(mutex_);
      ids_.push_back(static_cast<uint32_t>(*id));
      // The kernel has its own reference now: our descriptor goes before the
      // reply, so that nothing of ours is what holds the file after it.
      if (options_.keep_backing_open) {
        kept_backing_ = *std::move(backing);
      }
    }
    backing = FileDescriptor();
    fuse_open_out out = {};
    out.fh = 1;
    out.open_flags = FOPEN_PASSTHROUGH;
    out.backing_id = *id;
    Reply(header.unique, 0, &out, sizeof out);
  }

  PassthroughOptions options_;
  FuseReadBuffer buffer_;  // the serving thread's
  FileDescriptor device_;  // closed by the thread when it ends, under mutex_
  FileDescriptor kept_backing_;  // under mutex_
  FileDescriptor stop_;
  std::string mountpoint_;
  absl::Mutex mutex_;
  std::string backing_path_;   // under mutex_
  std::vector<uint32_t> ids_;  // under mutex_
  std::thread thread_;
  // Written by the server's thread, read after the mount has gone or while
  // the test is between calls that the server has answered.
  std::atomic<bool> passthrough_offered_ = false;
  std::atomic<int> open_errors_ = 0;
  std::atomic<int> data_requests_ = 0;
};

// M10: FUSE passthrough on an NFS file. The kernel registers it
// (fs/fuse/backing.c:fuse_backing_open: a regular file, a stack depth of the
// file system below the limit, which NFS's 0 is; nothing in fs/fuse/iomode.c
// looks at the backing's type), and reads, writes and a shared mapping of the
// FUSE file are the NFS file's: its content is the server's.
TEST_F(NfsFactsTest, PassthroughOnAnNfsFile) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string backing = absl::StrCat(nfs, "/backing");
  std::string content(kFileBytes, 'a');
  ASSERT_THAT(WriteFile(backing, content), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Mount(FuseDir(), backing));
  std::string served = absl::StrCat(FuseDir(), "/f");
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), served, O_RDWR));
    EXPECT_EQ(server->open_errors(), 0);
    EXPECT_TRUE(server->passthrough_offered());
    std::string read(content.size(), '\0');
    ASSERT_OK_AND_ASSIGN(size_t n,
                         BackingPread(fd, read.data(), read.size(), 0));
    EXPECT_EQ(n, read.size());
    EXPECT_EQ(read, content);
    std::string written(kPage, 'b');
    ASSERT_OK_AND_ASSIGN(
        size_t w, BackingPwrite(fd, written.data(), written.size(), kPage));
    EXPECT_EQ(w, written.size());
    ASSERT_OK_AND_ASSIGN(Mapping mapping,
                         Mapping::Of(fd, kFileBytes, PROT_READ | PROT_WRITE));
    EXPECT_EQ(mapping.Data()[0], 'a');
    EXPECT_EQ(mapping.Data()[kPage], 'b');
    mapping.Data()[1] = 'c';
    ASSERT_THAT(mapping.Sync(), IsOk());
    ASSERT_THAT(mapping.Unmap(), IsOk());
    ASSERT_THAT(fd.Close(), IsOk());
  }
  // What the NFS file holds, read where the server keeps it.
  ASSERT_OK_AND_ASSIGN(std::string on_server,
                       ReadFileToString(absl::StrCat(ServerDir(), "/backing")));
  std::string expected = content;
  expected.replace(1, 1, "c");
  expected.replace(kPage, kPage, std::string(kPage, 'b'));
  EXPECT_EQ(on_server, expected);
  EXPECT_EQ(server->data_requests(), 0);
  ASSERT_THAT(server->Unmount(), IsOk());
}

// The NFS client refuses an append with O_DIRECT (EINVAL), which makes the
// server's own open fail; every other open is a passthrough open on which the
// server is asked for no data.
std::string_view ExpectedPassthroughOpen(int flags) {
  if (flags == (O_RDWR | O_DIRECT | O_APPEND)) return "EINVAL server_asked=0";
  switch (flags & O_ACCMODE) {
    case O_RDONLY:
      return "OK read=OK server_asked=0";
    case O_WRONLY:
      return "OK write=OK server_asked=0";
    default:
      return "OK read=OK write=OK server_asked=0";
  }
}

// M10, which opens get passthrough: the server opens the NFS file with the
// program's flags, so an open the NFS client refuses (O_DIRECT with O_APPEND:
// fs/nfs/direct.c, EINVAL) is the server's failure and the program's. For
// each open that works: the read and write through it, and whether the
// server was asked for any (none: the backing file did it).
TEST_F(NfsFactsTest, WhichOpensGetPassthroughOnAnNfsFile) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string backing = absl::StrCat(nfs, "/backing");
  ASSERT_THAT(WriteFile(backing, std::string(kFileBytes, 'a')), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<PassthroughServer> server,
                       PassthroughServer::Mount(FuseDir(), backing));
  std::string served = absl::StrCat(FuseDir(), "/f");
  alignas(kPage) static std::array<char, kPage> buffer;  // for O_DIRECT
  for (const auto &[name, flags] :
       {std::pair<std::string_view, int>{"o_rdonly", O_RDONLY},
        {"o_wronly", O_WRONLY},
        {"o_rdwr", O_RDWR},
        {"o_rdwr_o_append", O_RDWR | O_APPEND},
        {"o_rdwr_o_sync", O_RDWR | O_SYNC},
        {"o_rdwr_o_direct", O_RDWR | O_DIRECT},
        {"o_rdwr_o_direct_o_append", O_RDWR | O_DIRECT | O_APPEND}}) {
    int before = server->data_requests();
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::Cwd(), served, flags);
    std::string result = Describe(fd);
    if (fd.ok()) {
      if ((flags & O_ACCMODE) != O_WRONLY) {
        absl::StrAppend(&result, " read=",
                        Describe(BackingPread(*fd, buffer.data(), kPage, 0)));
      }
      if ((flags & O_ACCMODE) != O_RDONLY) {
        absl::StrAppend(&result, " write=",
                        Describe(BackingPwrite(*fd, buffer.data(), kPage, 0)));
      }
    }
    absl::StrAppend(&result,
                    " server_asked=", server->data_requests() - before);
    Pin(absl::StrCat("m10.open.", name), result,
        ExpectedPassthroughOpen(flags));
  }
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  ASSERT_THAT(server->Unmount(), IsOk());
}

// An inotify watch of a directory of the server, for the removal of a .nfs
// name there: the event that the client's deferred REMOVE has been done,
// which nothing else tells a program (no call of the client is a barrier).
// The wait is on the state, the name's absence in the directory, which is
// looked at after the watch exists; the events only wake it. A removal that
// is done before the wait starts, or whose event an earlier wait read with
// another's, leaves the name absent, so the wait does not depend on when the
// removal came.
class NfsRemovalWatch {
 public:
  static absl::StatusOr<NfsRemovalWatch> Of(std::string_view dir) {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::inotify_init1(0));
    RETURN_IF_ERROR(syscalls::inotify_add_watch(fd, dir, IN_DELETE).status());
    return NfsRemovalWatch(std::move(fd), std::string(dir));
  }

  // Waits for the .nfs name `wanted` not to be in the directory.
  absl::Status WaitForRemoval(std::string_view wanted) {
    std::string path = absl::StrCat(dir_, "/", wanted);
    while (true) {
      absl::StatusOr<struct statx> present =
          BackingStatx(DirFd::Cwd(), path,
                       AT_SYMLINK_NOFOLLOW | AT_STATX_FORCE_SYNC, STATX_TYPE);
      if (!present.ok()) {
        return StatusToErrno(present.status()) == ENOENT ? absl::OkStatus()
                                                         : present.status();
      }
      LOG(INFO) << "waiting for the server to remove " << wanted;
      std::array<char, kPage> events = {};
      // Wakes at an event of the directory; whose, the next look says.
      RETURN_IF_ERROR(BackingRead(fd_, events.data(), events.size()).status());
    }
  }

 private:
  NfsRemovalWatch(FileDescriptor fd, std::string dir)
      : fd_(std::move(fd)), dir_(std::move(dir)) {}
  FileDescriptor fd_;
  std::string dir_;
};

// The wait for a .nfs name's removal does not depend on the order of the
// removal and the wait: a removal done before the watch exists, and one whose
// event a wait for another name has read, are found at the wait, which does
// not block.
TEST_F(NfsFactsTest, TheWaitForARemovalFindsAnEarlierRemoval) {
  std::string dir = absl::StrCat(ServerDir(), "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  for (std::string_view name : {"a", "b"}) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/", name), "x"), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(NfsRemovalWatch early, NfsRemovalWatch::Of(dir));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(dir, "/a"), 0),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(dir, "/b"), 0),
              IsOk());
  // The watch of a was made before its removal, and the wait for b reads the
  // events of both: the wait for a must still return.
  ASSERT_THAT(early.WaitForRemoval("b"), IsOk());
  ASSERT_THAT(early.WaitForRemoval("a"), IsOk());
  // A watch made after both removals has no event of them.
  ASSERT_OK_AND_ASSIGN(NfsRemovalWatch late, NfsRemovalWatch::Of(dir));
  ASSERT_THAT(late.WaitForRemoval("a"), IsOk());
  ASSERT_THAT(late.WaitForRemoval("b"), IsOk());
}

// A request for the file's pages keeps the dentry that it was made on, also
// once no program has the file (fs/nfs/pagelist.c:nfs_page_create takes the
// open's context, and fs/nfs/inode.c:alloc_nfs_open_context a reference to the
// dentry): here a store through a mapping that is gone, which nothing has
// written yet. A removal then makes a .nfs name that no program and no
// descriptor accounts for, and the client removes it once the request ends.
TEST_F(NfsFactsTest, AWriteOfNobodysKeepsARemovedName) {
  constexpr std::string_view kWriteback =
      "/proc/sys/vm/dirty_writeback_centisecs";
  ASSERT_OK_AND_ASSIGN(std::string was, ReadFileToString(kWriteback));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(WriteStringToFile(kWriteback, was), IsOk());
  };
  ASSERT_THAT(WriteStringToFile(kWriteback, "0"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(d, {"keep", "f"}), IsOk());
  std::string path = absl::StrCat(d, "/f");
  std::string at_server = absl::StrCat(ServerDir(), "/d");
  ASSERT_OK_AND_ASSIGN(NfsRemovalWatch removals,
                       NfsRemovalWatch::Of(at_server));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    ASSERT_OK_AND_ASSIGN(Mapping mapping,
                         Mapping::Of(fd, kPage, PROT_READ | PROT_WRITE));
    ASSERT_THAT(fd.Close(), IsOk());
    mapping.Data()[0] = 'x';
  }
  ASSERT_OK_AND_ASSIGN(uint64_t before, SillyRenames(nfs));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), path, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t after, SillyRenames(nfs));
  Pin("silly.nobodys_write.count", absl::StrCat("+", after - before), "+1");
  // The request ends, and with it the reference.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingSyncfs(root), IsOk());
  ASSERT_OK_AND_ASSIGN(Names left, SplitNames(at_server));
  for (const std::string &name : left.silly) {
    ASSERT_THAT(removals.WaitForRemoval(name), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string listed, Listing(at_server));
  Pin("silly.nobodys_write.names_in_the_end", listed, "keep");
}

// M10, the file after the server has let go: the program's passthrough open
// is a user of the NFS file's dentry (the backing file was opened through
// the name), so an unlink of the name renames the file, and the .nfs name
// goes when the program closes (fs/fuse/file.c:fuse_file_put puts the backing
// file at close(2)). The same for a shared mapping, which keeps the backing
// file (fuse_passthrough_mmap, backing_file_mmap) after its descriptor's close.
TEST_F(NfsFactsTest, PassthroughHoldsTheNfsFileAfterTheServerLetsGo) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(
      MakeFiles(dir, {"keep", "p_open", "p_dirty", "p_late", "p_ctl", "p_map"}),
      IsOk());
  ASSERT_OK_AND_ASSIGN(NfsRemovalWatch removals,
                       NfsRemovalWatch::Of(absl::StrCat(ServerDir(), "/d")));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<PassthroughServer> server,
      PassthroughServer::Mount(FuseDir(), absl::StrCat(dir, "/p_open")));
  std::string served = absl::StrCat(FuseDir(), "/f");
  // Unlinks `name` (held by the program, so renamed): the calls, and the .nfs
  // name that is new in the directory since `known`.
  auto unlink_held =
      [&](std::string_view name,
          std::string_view known) -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(OpCounts delta, Measure(nfs, [&] {
                       return BackingUnlinkat(DirFd::Cwd(),
                                              absl::StrCat(dir, "/", name), 0);
                     }));
    EXPECT_EQ(CallsOf(delta, "RENAME"), 1u) << name << Describe(delta);
    EXPECT_EQ(CallsOf(delta, "REMOVE"), 0u) << name;
    ASSIGN_OR_RETURN(Names names, SplitNames(dir));
    for (const std::string &silly : names.silly) {
      if (silly != known) return silly;
    }
    return InternalErrorBuilder() << "no new .nfs name for " << name;
  };

  // The descriptor, read only.
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), served, O_RDWR));
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string open_silly, unlink_held("p_open", ""));
  ASSERT_OK_AND_ASSIGN(std::string held, Listing(dir));
  Pin("m10.after.listing_while_the_program_holds_it", held,
      ".nfs*,keep,p_ctl,p_dirty,p_late,p_map");
  Pin("m10.after.read_through_the_open", Describe(ReadOneByte(fd)), "OK");
  ASSERT_THAT(fd.Close(), IsOk());
  ASSERT_THAT(removals.WaitForRemoval(open_silly), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string after_close, Listing(dir));
  Pin("m10.after.listing_after_the_close", after_close,
      "keep,p_ctl,p_dirty,p_late,p_map");

  // The descriptor, written before the unlink: the unlink starts the
  // writeback of the inode itself (fs/nfs/dir.c:nfs_unlink, write_inode_now
  // before nfs_sillyrename), so the dirty page does not keep the file.
  server->SetBackingPath(absl::StrCat(dir, "/p_dirty"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dirty_fd,
                       BackingOpenat(DirFd::Cwd(), served, O_RDWR));
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  std::string byte(1, 'z');
  Pin("m10.after.write_through_the_open",
      Describe(BackingPwrite(dirty_fd, byte.data(), 1, 0)), "OK");
  ASSERT_OK_AND_ASSIGN(std::string dirty_silly, unlink_held("p_dirty", ""));
  ASSERT_THAT(dirty_fd.Close(), IsOk());
  ASSERT_THAT(removals.WaitForRemoval(dirty_silly), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string flushed, Listing(dir));
  Pin("m10.after.listing_after_the_close_of_a_written_file", flushed,
      "keep,p_ctl,p_late,p_map");

  // The descriptor, written after the unlink: the dirty page holds the
  // file's open context, so the .nfs file stays after the close until
  // writeback, which nothing starts by itself on a quiet guest. That the
  // REMOVE is not merely still to be queued is shown by a clean file closed
  // after it, whose .nfs name goes.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  server->SetBackingPath(absl::StrCat(dir, "/p_late"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor late_fd,
                       BackingOpenat(DirFd::Cwd(), served, O_RDWR));
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string late_silly, unlink_held("p_late", ""));
  Pin("m10.after.late_write_through_the_open",
      Describe(BackingPwrite(late_fd, byte.data(), 1, 0)), "OK");
  ASSERT_THAT(late_fd.Close(), IsOk());
  server->SetBackingPath(absl::StrCat(dir, "/p_ctl"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor ctl_fd,
                       BackingOpenat(DirFd::Cwd(), served, O_RDWR));
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string ctl_silly, unlink_held("p_ctl", late_silly));
  ASSERT_THAT(ctl_fd.Close(), IsOk());
  ASSERT_THAT(removals.WaitForRemoval(ctl_silly), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string late_listing, Listing(dir));
  Pin("m10.after.listing_after_the_close_of_a_late_write", late_listing,
      ".nfs*,keep,p_map");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir_fd,
      BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingSyncfs(dir_fd), IsOk());
  ASSERT_THAT(removals.WaitForRemoval(late_silly), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string late_flushed, Listing(dir));
  Pin("m10.after.listing_after_the_writeback", late_flushed, "keep,p_map");

  // The mapping, its descriptor closed.
  server->SetBackingPath(absl::StrCat(dir, "/p_map"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapped_fd,
                       BackingOpenat(DirFd::Cwd(), served, O_RDONLY));
  ASSERT_THAT(server->CloseBackingIds(), IsOk());
  ASSERT_OK_AND_ASSIGN(Mapping mapping, Mapping::Of(mapped_fd, kPage));
  ASSERT_THAT(mapped_fd.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string map_silly, unlink_held("p_map", ""));
  EXPECT_EQ(mapping.FirstByte(), 'h');
  ASSERT_OK_AND_ASSIGN(std::string map_held, Listing(dir));
  Pin("m10.after.listing_while_the_mapping_holds_it", map_held, ".nfs*,keep");
  ASSERT_THAT(mapping.Unmap(), IsOk());
  ASSERT_THAT(removals.WaitForRemoval(map_silly), IsOk());
  ASSERT_THAT(Settle(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string map_after, Listing(dir));
  Pin("m10.after.listing_after_the_munmap", map_after, "keep");
  ASSERT_THAT(server->Unmount(), IsOk());
}

// The calls of a program that writes to a full server, and what each gave: the
// write, the close of a dup, an fsync after it, the close of the original.
struct WriteOutcome {
  std::string write;
  std::string close_of_dup;
  std::string fsync_after;
  std::string close_of_original;
  std::string ToString() const {
    return absl::StrCat("write=", write, " close_of_dup=", close_of_dup,
                        " fsync_after=", fsync_after,
                        " close_of_original=", close_of_original);
  }
};

// Fills the disk of the server's directory `dir` with the file `filler`, for
// root too, and then with pages written to `pages`. A write of a page and a
// fallocate meet one check (fs/ext4/balloc.c:ext4_has_free_clusters, which
// counts what the server's journal has still to release and what delayed
// allocation has reserved), but the fallocate stops where it would need more
// than one cluster (an extent block with the data): a few clusters are left,
// which the next page written takes. So the fill is made, committed (syncfs)
// and made again, and then pages are written until one gives ENOSPC: the
// server then refuses every write, nfsd's too.
absl::Status FillTheServer(const FileDescriptor &filler, std::string_view dir,
                           std::string_view pages) {
  ASSIGN_OR_RETURN(FileDescriptor disk,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  off_t filled = 0;
  for (int pass = 0; pass < 2; ++pass) {
    for (off_t step : {kMegabyte, static_cast<off_t>(kPage)}) {
      while (BackingFallocate(filler, 0, filled, step).ok()) filled += step;
    }
    RETURN_IF_ERROR(BackingSyncfs(disk));
  }
  ASSIGN_OR_RETURN(
      FileDescriptor pages_fd,
      BackingOpenat(DirFd::Cwd(), pages, O_WRONLY | O_CREAT, 0644));
  std::string page(kPage, 'p');
  off_t at = 0;
  while (BackingPwrite(pages_fd, page.data(), page.size(), at).ok()) {
    at += static_cast<off_t>(kPage);
  }
  absl::Status refused =
      BackingPwrite(pages_fd, page.data(), page.size(), at).status();
  if (StatusToErrno(refused) != ENOSPC) {
    return InternalErrorBuilder()
           << "the server's disk is not full: a write of a page gave "
           << Describe(refused);
  }
  return absl::OkStatus();
}

absl::StatusOr<WriteOutcome> WriteToAFullServer(FileDescriptor fd) {
  WriteOutcome outcome;
  std::string data(kPage, 'w');
  // Past the block the file has: an overwrite needs no space.
  absl::StatusOr<size_t> n =
      BackingPwrite(fd, data.data(), data.size(), 2 * kPage);
  outcome.write = Describe(n);
  ASSIGN_OR_RETURN(FileDescriptor again, syscalls::dup(fd));
  outcome.close_of_dup = Describe(again.Close());
  outcome.fsync_after = Describe(BackingFsync(fd));
  outcome.close_of_original = Describe(fd.Close());
  return outcome;
}

// Two opens of one file, each with a page written that the full server refuses:
// each close is told, until something takes the error, an fsync say (fs/nfs/
// nfs4file.c:nfs4_file_flush samples an error that nobody has seen as none,
// lib/errseq.c:errseq_sample, Linux v6.12 and v6.18). A server of the file that
// closes a dup of a descriptor of its own for each of them is told the same.
TEST_F(NfsFactsTest, EachCloseOfTwoOpensTellsTheError) {
  constexpr mode_t kMode = 0644;
  constexpr off_t kFirstAt = 2 * kPage;
  constexpr off_t kSecondAt = 4 * kPage;
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  for (std::string_view how : {"native", "dup_of_one"}) {
    ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/", how), "x"), IsOk());
  }
  std::string filler = absl::StrCat(ServerDir(), "/filler");
  std::string pages = absl::StrCat(ServerDir(), "/pages");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor filler_fd,
      BackingOpenat(DirFd::Cwd(), filler, O_WRONLY | O_CREAT, kMode));
  absl::Cleanup remove = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), filler, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), pages, 0), IsOk());
  };
  ASSERT_THAT(FillTheServer(filler_fd, ServerDir(), pages), IsOk());
  std::string data(kPage, 'w');
  for (std::string_view how : {"native", "dup_of_one"}) {
    std::string file = absl::StrCat(nfs, "/", how);
    ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                         BackingOpenat(DirFd::Cwd(), file, O_WRONLY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                         BackingOpenat(DirFd::Cwd(), file, O_WRONLY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor own,
                         BackingOpenat(DirFd::Cwd(), file, O_WRONLY));
    std::string writes = absl::StrCat(
        Describe(BackingPwrite(first, data.data(), data.size(), kFirstAt)), ",",
        Describe(BackingPwrite(second, data.data(), data.size(), kSecondAt)));
    ASSERT_OK_AND_ASSIGN(FileDescriptor for_first, syscalls::dup(own));
    ASSERT_OK_AND_ASSIGN(FileDescriptor for_second, syscalls::dup(own));
    bool native = how == "native";
    std::string closes =
        absl::StrCat(Describe((native ? first : for_first).Close()), ",",
                     Describe((native ? second : for_second).Close()));
    Fact(absl::StrCat("m4.two_opens.", how),
         absl::StrCat("writes=", writes, " closes=", closes));
    if (KernelAtLeast(kLinux618)) {
      EXPECT_EQ(closes, "ENOSPC,ENOSPC") << how;
    } else {
      // Linux 6.12: the write may be told instead, as PinTheFullServerOutcomes
      // says; one of the two is.
      EXPECT_TRUE(absl::StrContains(writes, "ENOSPC") ||
                  absl::StrContains(closes, "ENOSPC"))
          << how << ": " << writes << " " << closes;
    }
  }
}

// The time a program gave a directory, against what is removed there later. An
// unlink of a file that somebody holds, by O_PATH too, is a rename, and the
// REMOVE at the last close moves the time the program set since. An rmdir finds
// the .nfs name until then. A file that nobody holds goes before the unlink
// returns. Whoever renames a file himself and removes it later, as dcfs does,
// is as late.
TEST_F(NfsFactsTest, ALateRemoveMovesTheTimeAProgramSet) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  constexpr time_t kSet = 1000000000;
  auto set_time = [](const std::string &dir) {
    struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                {.tv_sec = kSet, .tv_nsec = 0}};
    return BackingUtimensat(DirFd::Cwd(), dir, times, 0);
  };
  auto time_kept = [this](std::string_view dir) -> std::string {
    absl::StatusOr<struct statx> stx =
        Fresh(absl::StrCat(ServerDir(), "/", dir));
    if (!stx.ok()) return Describe(stx.status());
    return stx->stx_mtime.tv_sec == kSet ? "kept" : "moved";
  };
  for (std::string_view kind : {"path", "open", "mapping"}) {
    std::string name = absl::StrCat("d_", kind);
    std::string d = absl::StrCat(nfs, "/", name);
    ASSERT_THAT(MakeFiles(d, {"f"}), IsOk());
    ASSERT_OK_AND_ASSIGN(Holder holder, HoldFile(kind, absl::StrCat(d, "/f")));
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"), 0),
                IsOk());
    ASSERT_THAT(set_time(d), IsOk());
    Pin(absl::StrCat("late.", kind, ".held"), time_kept(name), "kept");
    Pin(absl::StrCat("late.", kind, ".rmdir_while_held"),
        Describe(BackingUnlinkat(DirFd::Cwd(), d, AT_REMOVEDIR)), "ENOTEMPTY");
    ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/", name, "/keep"), "x"),
                IsOk());
    ASSERT_THAT(set_time(d), IsOk());
    ASSERT_THAT(Settle(d), IsOk());
    Pin(absl::StrCat("late.", kind, ".set_again"), time_kept(name), "kept");
    ASSERT_THAT(ReleaseHolder(holder), IsOk());
    ASSERT_THAT(Settle(d), IsOk());
    Pin(absl::StrCat("late.", kind, ".released"), time_kept(name), "moved");
  }
  std::string d = absl::StrCat(nfs, "/d_nobody");
  ASSERT_THAT(MakeFiles(d, {"f", "g"}), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/f"), 0), IsOk());
  ASSERT_THAT(set_time(d), IsOk());
  Pin("late.nobody", time_kept("d_nobody"), "kept");
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), absl::StrCat(d, "/g"),
                               DirFd::Cwd(), absl::StrCat(d, "/h"), 0),
              IsOk());
  ASSERT_THAT(set_time(d), IsOk());
  Pin("late.own_rename.set_again", time_kept("d_nobody"), "kept");
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d, "/h"), 0), IsOk());
  Pin("late.own_rename", time_kept("d_nobody"), "moved");
}

// Fills the one block of the last of the three empty directories `dirs` with
// names, so that a name more makes it grow; the others are for finding out
// how many names that takes.
absl::Status FillTheLastBlock(const std::vector<std::string> &dirs) {
  ASSIGN_OR_RETURN(struct stat empty, BackingFstatat(DirFd::Cwd(), dirs[0]));
  auto name_of = [](size_t size, int number) {
    return absl::StrFormat("%0*d", static_cast<int>(size), number);
  };
  std::vector<std::string> names;
  size_t next_dir = 0;
  // Long names, then short ones: each round's last name made its directory
  // grow, so the next directory gets all names but that one.
  for (size_t size : {size_t{64}, size_t{3}}) {
    const std::string &dir = dirs[next_dir++];
    for (const std::string &name : names) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", name), ""));
    }
    for (int number = 0;; ++number) {
      std::string name = name_of(size, number);
      RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", name), ""));
      ASSIGN_OR_RETURN(struct stat now, BackingFstatat(DirFd::Cwd(), dir));
      if (now.st_size != empty.st_size) break;
      names.push_back(std::move(name));
    }
  }
  for (const std::string &name : names) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dirs[next_dir], "/", name), ""));
  }
  return absl::OkStatus();
}

// A full disk, and a directory of ext4 whose block is full. A name more needs
// a block, so a rename to a longer name in the directory gives ENOSPC, and so
// does the unlink of a file that somebody holds, by O_PATH too. A rename
// over it fails with ETXTBSY: the client renames the file first
// (fs/nfs/unlink.c:nfs_sillyrename), and fs/nfs/dir.c:nfs_rename does not
// hand on why it could not. An unlink of a file that nobody holds needs no
// space, nor does a rename over one.
TEST_F(NfsFactsTest, ARemovalOnAFullDisk) {
  constexpr mode_t kMode = 0644;
  // chosen: the files the case takes, and a length above every name's.
  constexpr size_t kFiles = 4;
  constexpr size_t kLonger = 68;
  std::vector<std::string> dirs;
  for (std::string_view name : {"p1", "p2", "d"}) {
    dirs.push_back(absl::StrCat(ServerDir(), "/", name));
    ASSERT_THAT(Mkdir(dirs.back()), IsOk());
  }
  ASSERT_THAT(FillTheLastBlock(dirs), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string d = absl::StrCat(nfs, "/d");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(d));
  absl::c_sort(names);
  ASSERT_GE(names.size(), kFiles);
  auto file = [&](size_t i) { return absl::StrCat(d, "/", names[i]); };
  std::string longer = absl::StrCat(d, "/", std::string(kLonger, 'h'));
  std::string filler = absl::StrCat(ServerDir(), "/filler");
  std::string pages = absl::StrCat(ServerDir(), "/pages");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor filler_fd,
      BackingOpenat(DirFd::Cwd(), filler, O_WRONLY | O_CREAT, kMode));
  absl::Cleanup remove = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), filler, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), pages, 0), IsOk());
  };
  ASSERT_THAT(FillTheServer(filler_fd, ServerDir(), pages), IsOk());
  auto rename = [](const std::string &from, const std::string &to) {
    return Describe(BackingRenameat2(DirFd::Cwd(), from, DirFd::Cwd(), to, 0));
  };
  auto unlink = [](const std::string &path) {
    return Describe(BackingUnlinkat(DirFd::Cwd(), path, 0));
  };
  Pin("full.rename_to_a_longer_name", rename(file(0), longer), "ENOSPC");
  Pin("full.link",
      Describe(BackingLinkat(DirFd::Cwd(), file(0), DirFd::Cwd(), longer, 0)),
      "ENOSPC");
  for (std::string_view kind : {"path", "open"}) {
    ASSERT_OK_AND_ASSIGN(Holder holder, HoldFile(kind, file(1)));
    Pin(absl::StrCat("full.", kind, ".unlink"), unlink(file(1)), "ENOSPC");
    Pin(absl::StrCat("full.", kind, ".rename_over"), rename(file(2), file(1)),
        absl::StrCat("errno ", ETXTBSY));
    ASSERT_THAT(ReleaseHolder(holder), IsOk());
  }
  Pin("full.nobody.rename_over", rename(file(2), file(1)), "OK");
  Pin("full.nobody.unlink", unlink(file(kFiles - 1)), "OK");
}

// A file with as many links as ext4 allows (fs/ext4/ext4.h:EXT4_LINK_MAX)
// takes no other, but a rename over one of them is served, and the file
// stays, by its other names.
TEST_F(NfsFactsTest, ARenameOverAFileWithTheMostLinks) {
  constexpr int kMostLinks = 65000;
  std::string server = absl::StrCat(ServerDir(), "/d");
  ASSERT_THAT(MakeFiles(server, {"f", "g"}), IsOk());
  for (int links = 1; links < kMostLinks; ++links) {
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), absl::StrCat(server, "/f"), DirFd::Cwd(),
                      absl::StrCat(server, "/", links), 0),
        IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string f = absl::StrCat(nfs, "/d/f");
  Pin("most_links.link",
      Describe(BackingLinkat(DirFd::Cwd(), f, DirFd::Cwd(),
                             absl::StrCat(nfs, "/d/more"), 0)),
      absl::StrCat("errno ", EMLINK));
  Pin("most_links.rename_over",
      Describe(BackingRenameat2(DirFd::Cwd(), absl::StrCat(nfs, "/d/g"),
                                DirFd::Cwd(), f, 0)),
      "OK");
  ASSERT_OK_AND_ASSIGN(struct statx other, Fresh(absl::StrCat(nfs, "/d/1")));
  EXPECT_EQ(other.stx_nlink, uint32_t{kMostLinks - 1});
}

// The same of a write that the server refuses after the last close, a store
// through a mapping whose file has a hole there: a new open is told of it while
// a descriptor pins the inode, and hears nothing and reads what the server has
// once the inode went (fs/inode.c:inode_lru_isolate asks for no error). The
// superblock keeps it: a syncfs by a descriptor from before the failure hears
// it even then (fs/sync.c:syncfs).
TEST_F(NfsFactsTest, AnEvictedInodeTakesItsWriteErrorWithIt) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  for (std::string_view name : {"pinned", "evicted"}) {
    std::string file = absl::StrCat(ServerDir(), "/", name);
    ASSERT_THAT(WriteFile(file, ""), IsOk());
    ASSERT_THAT(BackingTruncate(file, kPage), IsOk());
  }
  std::string filler = absl::StrCat(ServerDir(), "/filler");
  std::string pages = absl::StrCat(ServerDir(), "/pages");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor filler_fd,
      BackingOpenat(DirFd::Cwd(), filler, O_WRONLY | O_CREAT, kFileMode));
  absl::Cleanup remove = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), filler, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), pages, 0), IsOk());
  };
  ASSERT_THAT(FillTheServer(filler_fd, ServerDir(), pages), IsOk());
  for (std::string_view name : {"pinned", "evicted"}) {
    std::string file = absl::StrCat(nfs, "/", name);
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor from_before,
        BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
    std::optional<FileDescriptor> pin;
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                           BackingOpenat(DirFd::Cwd(), file, O_RDWR));
      ASSERT_OK_AND_ASSIGN(Mapping mapping,
                           Mapping::Of(fd, kPage, PROT_READ | PROT_WRITE));
      ASSERT_THAT(fd.Close(), IsOk());
      mapping.Data()[0] = 'x';
      ASSERT_THAT(mapping.Unmap(), IsOk());
    }
    if (name == "pinned") {
      ASSERT_OK_AND_ASSIGN(pin, BackingOpenat(DirFd::Cwd(), file, O_PATH));
    }
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
      Pin(absl::StrCat("late_error.", name, ".syncfs"),
          Describe(BackingSyncfs(root)), "ENOSPC");
    }
    // Passes: as in file_data_error_test.
    for (int pass = 0; pass < kEvictingPasses; ++pass) {
      ASSERT_THAT(DropKernelCaches(), IsOk());
    }
    Pin(absl::StrCat("late_error.", name, ".syncfs_after_the_drop"),
        Describe(BackingSyncfs(from_before)), "ENOSPC");
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), file, O_RDWR));
    char byte = '?';
    Pin(absl::StrCat("late_error.", name, ".fsync_of_a_new_open"),
        Describe(BackingFsync(fd)), name == "pinned" ? "ENOSPC" : "OK");
    ASSERT_THAT(BackingPread(fd, &byte, 1, 0), absl_testing::IsOkAndHolds(1));
    EXPECT_EQ(byte, 0) << name << ": the server's";
  }
}

// The same of a COMMIT that fails, of a WRITE that the server took. A syncfs
// that begins with the COMMIT under way returns after it, and is told. One that
// begins before the WRITE's answer may return 0 with the COMMIT under way: it
// has passed the inode when the answer comes, and waits for the page alone.
// Read, not pinned: fs/fs-writeback.c:sync_inodes_sb, v6.18
TEST_F(NfsFactsTest, AnEvictedInodeTakesItsCommitErrorWithIt) {
  constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdd";
  std::string linear = absl::StrCat(kDisk, " 0");
  constexpr uint64_t kSectors = 8 * kMegabyte / 512;
  ASSERT_OK_AND_ASSIGN(DmDevice disk,
                       DmDevice::Create("commits", kSectors, "linear", linear));
  ServedDisk server{
      .disk = disk, .backing = std::string(kDisk), .sectors = kSectors};
  ASSERT_THAT(MountBelow(disk.path(), "b"), IsOk());
  ASSERT_THAT(Export(",crossmnt"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string root = absl::StrCat(nfs, "/b");
  std::string served = absl::StrCat(ServerDir(), "/b/f");
  std::string file = absl::StrCat(root, "/f");
  auto open_root = [&] {
    return BackingOpenat(DirFd::Cwd(), root, O_RDONLY | O_DIRECTORY);
  };
  // Until a new open hears nothing, so that the inode had gone: the client may
  // hold it a little longer, for the CLOSE that follows the COMMIT.
  for (bool evicted = false; !evicted;) {
    ASSERT_THAT(WriteFile(served, std::string(kPage, 'o')), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor on_server,
                         BackingOpenat(DirFd::Cwd(), served, O_RDONLY));
    ASSERT_THAT(BackingFsync(on_server), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor from_before, open_root());
    ASSERT_OK_AND_ASSIGN(FileDescriptor during, open_root());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), file, O_RDWR));
    ASSERT_OK_AND_ASSIGN(OpCounts before, MountOps(root));
    ASSERT_OK_AND_ASSIGN(int synced,
                         FailTheCommitUnder(server, served, fd, fd, [&during] {
                           return BackingSyncfs(during);
                         }));
    ASSERT_OK_AND_ASSIGN(OpCounts after, MountOps(root));
    Fact("late_commit.calls", Describe(Delta(before, after)));
    EXPECT_GE(CallsOf(Delta(before, after), "COMMIT"), 1u);
    Pin("late_commit.syncfs_that_began_before_it_failed",
        Describe(ErrnoToStatus(synced, "syncfs")), "EIO");
    // The program that wrote is told, if it closes after that.
    Pin("late_commit.close", Describe(fd.Close()), "EIO");
    // The server took the WRITE.
    char byte = '?';
    ASSERT_THAT(BackingPread(on_server, &byte, 1, 0),
                absl_testing::IsOkAndHolds(1));
    EXPECT_EQ(byte, 'x');
    ASSERT_THAT(on_server.Close(), IsOk());

    ASSERT_THAT(disk.Switch("linear", linear), IsOk());
    // Passes: as in file_data_error_test.
    for (int pass = 0; pass < kEvictingPasses; ++pass) {
      ASSERT_THAT(DropKernelCaches(), IsOk());
    }
    Pin("late_commit.syncfs_by_the_old_descriptor",
        Describe(BackingSyncfs(from_before)), "EIO");
    Pin("late_commit.the_same_again", Describe(BackingSyncfs(from_before)),
        "OK");
    ASSERT_OK_AND_ASSIGN(FileDescriptor again,
                         BackingOpenat(DirFd::Cwd(), file, O_RDWR));
    std::string new_open = Describe(BackingFsync(again));
    Fact("late_commit.fsync_of_a_new_open", new_open);
    evicted = new_open == "OK";
    ASSERT_THAT(BackingPread(again, &byte, 1, 0),
                absl_testing::IsOkAndHolds(1));
    EXPECT_EQ(byte, 'o') << "what the server has";
  }
}

// How many write delegations nfsd's table of client state lists.
absl::StatusOr<int> WriteDelegations() {
  int count = 0;
  ASSIGN_OR_RETURN(std::vector<std::string> clients,
                   ListDirectory(Outside("/proc/fs/nfsd/clients")));
  for (const std::string &client : clients) {
    ASSIGN_OR_RETURN(std::string states, ReadFileToString(absl::StrCat(
                                             Outside("/proc/fs/nfsd/clients/"),
                                             client, "/states")));
    for (std::string_view line : absl::StrSplit(states, '\n')) {
      if (absl::StrContains(line, "type: deleg") &&
          absl::StrContains(line, "access: w")) {
        ++count;
      }
    }
  }
  return count;
}

// What each way of closing gave, per setup: the server's FLUSH of dup and
// close is the native close's, and one that answers 0 is not.
void PinTheFullServerOutcomes(
    const absl::btree_map<std::string, std::string> &outcomes) {
  for (std::string_view setup : {"delegated", "undelegated"}) {
    std::string native = outcomes.at(absl::StrCat(setup, "_native"));
    std::string dup_close = outcomes.at(absl::StrCat(setup, "_dup_close"));
    std::string flush_0 = outcomes.at(absl::StrCat(setup, "_flush_0"));
    if (KernelAtLeast(kLinux618)) {
      // The delegation of this server does not make the close skip the flush
      // (nfs4_delegation_flush_on_close): ENOSPC either way, and the same
      // through the server that dups and closes, as dcfs does (FlushFd). One
      // that answers FLUSH 0 loses the error at the close, and an fsync of the
      // backing descriptor tells it.
      Pin(absl::StrCat("m4.", setup, "_native"), native,
          "write=OK close_of_dup=ENOSPC fsync_after=ENOSPC "
          "close_of_original=OK");
      EXPECT_EQ(dup_close, native) << setup;
      Pin(absl::StrCat("m4.", setup, "_flush_0"), flush_0,
          "write=OK close_of_dup=OK fsync_after=ENOSPC close_of_original=OK");
    } else {
      // Linux 6.12: whether the write itself or the close gets the error
      // depends on whether the page was written back before the write
      // returned (a race with the client's writeback). The backing's reports
      // it at one of the two, and so does the server that dups and closes;
      // one answering FLUSH 0 loses it at the close, and the fsync after
      // tells it.
      for (const std::string *outcome : {&native, &dup_close}) {
        EXPECT_TRUE(absl::StrContains(*outcome, "write=ENOSPC") ||
                    absl::StrContains(*outcome, "close_of_dup=ENOSPC"))
            << setup << ": " << *outcome;
      }
      EXPECT_TRUE(absl::StrContains(flush_0, "close_of_dup=OK") &&
                  absl::StrContains(flush_0, "fsync_after=ENOSPC"))
          << setup << ": " << flush_0;
    }
  }
}

// M4 through passthrough: the same write and close on a full server, done
// natively and through the FUSE server whose FLUSH dups and closes its
// descriptor of the backing file, once where the client holds a write
// delegation and once where it holds none (the server's leases off). dcfs
// behaves like the backing when the two are equal, as they are in both
// setups: on 6.18 the close gets ENOSPC with a delegation too (the server's
// delegation does not make the close skip the flush,
// nfs4_delegation_flush_on_close). The fsync after the lost error is a real
// fsync of the backing descriptor. A server that answers FLUSH 0
// is a third column.
TEST_F(NfsDelegationFactsTest, AFullServerThroughPassthroughIsTheBackings) {
  struct Run {
    std::string_view setup;
    std::string_view how;
  };
  std::vector<Run> runs = {{.setup = "delegated", .how = "native"},
                           {.setup = "delegated", .how = "dup_close"},
                           {.setup = "delegated", .how = "flush_0"},
                           {.setup = "undelegated", .how = "native"},
                           {.setup = "undelegated", .how = "dup_close"},
                           {.setup = "undelegated", .how = "flush_0"}};
  // The files are made on the server itself: nfsd then has none of them open,
  // and grants a write delegation at the client's first open.
  ASSERT_THAT(Mkdir(absl::StrCat(ServerDir(), "/d")), IsOk());
  for (const Run &run : runs) {
    std::string name = absl::StrCat(run.setup, "_", run.how);
    ASSERT_THAT(WriteFile(absl::StrCat(ServerDir(), "/d/", name), "x"), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(FuseDir(), "_", name)), IsOk());
  }
  std::string filler = absl::StrCat(ServerDir(), "/filler");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor filler_fd,
      BackingOpenat(DirFd::Cwd(), filler, O_WRONLY | O_CREAT, 0644));
  absl::Cleanup remove_filler = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), filler, 0), IsOk());
  };
  std::string pages = absl::StrCat(ServerDir(), "/pages");
  absl::Cleanup remove_pages = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), pages, 0), IsOk());
  };
  ASSERT_THAT(FillTheServer(filler_fd, ServerDir(), pages), IsOk());
  // Mounted only now: the client may take a delegation of the export's root,
  // which a file made there at the server would have recalled.
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  // The server's leases off for the undelegated runs, on again after.
  absl::Cleanup leases_on = [] {
    EXPECT_THAT(WriteFile("/proc/sys/fs/leases-enable", "1"), IsOk());
  };
  absl::btree_map<std::string, std::string> outcomes;
  for (const Run &run : runs) {
    std::string name = absl::StrCat(run.setup, "_", run.how);
    ASSERT_THAT(WriteFile("/proc/sys/fs/leases-enable",
                          run.setup == "delegated" ? "1" : "0"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(int delegations_before, WriteDelegations());
    FileDescriptor fd;
    std::unique_ptr<PassthroughServer> server;
    if (run.how == "native") {
      ASSERT_OK_AND_ASSIGN(
          fd, BackingOpenat(DirFd::Cwd(), absl::StrCat(nfs, "/d/", name),
                            O_WRONLY));
    } else {
      ASSERT_OK_AND_ASSIGN(
          server, PassthroughServer::Mount(
                      absl::StrCat(FuseDir(), "_", name),
                      absl::StrCat(nfs, "/d/", name),
                      {.keep_backing_open = true,
                       .flush = run.how == "dup_close"
                                    ? PassthroughOptions::Flush::kDupClose
                                    : PassthroughOptions::Flush::kNothing}));
      ASSERT_OK_AND_ASSIGN(
          fd,
          BackingOpenat(DirFd::Cwd(), absl::StrCat(FuseDir(), "_", name, "/f"),
                        O_WRONLY));
      ASSERT_THAT(server->CloseBackingIds(), IsOk());
    }
    // The open got a write delegation, or the server's leases being off,
    // none: whatever the client held before is not counted.
    ASSERT_OK_AND_ASSIGN(int delegations_after, WriteDelegations());
    // (Linux 6.12's server grants none to this open: a FACT there.)
    std::string got_delegation =
        delegations_after > delegations_before ? "yes" : "no";
    Fact(absl::StrCat("m4.", name, ".open_got_a_write_delegation"),
         got_delegation);
    if (KernelAtLeast(kLinux618)) {
      EXPECT_EQ(got_delegation, run.setup == "delegated" ? "yes" : "no")
          << name;
    }
    ASSERT_OK_AND_ASSIGN(WriteOutcome outcome,
                         WriteToAFullServer(std::move(fd)));
    outcomes[name] = outcome.ToString();
    Fact(absl::StrCat("m4.", name), outcome.ToString());
    // The server refused the data: its file did not grow to hold the page.
    ASSERT_OK_AND_ASSIGN(
        struct statx on_server,
        BackingStatx(DirFd::Cwd(), absl::StrCat(ServerDir(), "/d/", name), 0,
                     STATX_SIZE));
    Pin(absl::StrCat("m4.", name, ".server_holds_the_data"),
        on_server.stx_size > 2 * kPage ? "yes" : "no", "no");
    if (server != nullptr) ASSERT_THAT(server->Unmount(), IsOk());
  }
  PinTheFullServerOutcomes(outcomes);
  ASSERT_THAT(UnmountAll(), IsOk());
}

// An open by handle of a file that is now a .nfs file: it works (the handle
// names the inode, and d_obtain_alias finds the renamed dentry), and it is
// the same object as the descriptor that held the name.
TEST_F(NfsFactsTest, OpenByHandleOfADotNfsFile) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/d");
  ASSERT_THAT(MakeFiles(dir, {"keep", "f"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::Cwd(), nfs, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(Handle before, Handle::Of(absl::StrCat(dir, "/f")));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), absl::StrCat(dir, "/f"), O_PATH));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(dir, "/f"), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Handle after, Handle::OfDescriptor(held));
  ASSERT_OK_AND_ASSIGN(struct statx held_stat, Fresh(held));
  for (const auto &[name, handle] :
       {std::pair<std::string_view, const Handle &>{"taken_before", before},
        {"taken_after", after}}) {
    absl::StatusOr<FileDescriptor> opened = handle.Open(mount_fd, O_RDWR);
    ASSERT_THAT(opened, IsOk()) << name;
    ASSERT_OK_AND_ASSIGN(struct statx same, Fresh(*opened));
    Pin(absl::StrCat("m3c.", name, ".same_inode"),
        same.stx_ino == held_stat.stx_ino ? "yes" : "no", "yes");
    Pin(absl::StrCat("m3c.", name, ".nlink"), absl::StrCat(same.stx_nlink),
        "1");
    Pin(absl::StrCat("m3c.", name, ".read"), Describe(ReadOneByte(*opened)),
        "OK");
    ASSERT_OK_AND_ASSIGN(std::string where, WhereIs(*opened));
    Fact(absl::StrCat("m3c.", name, ".readlink"), where);
  }
}

// The names in `dir` with the inode number that the listing gives each.
absl::StatusOr<std::vector<std::pair<std::string, uint64_t>>> InodesListed(
    std::string_view dir) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  std::vector<char> buf(size_t{kPage});
  std::vector<std::pair<std::string, uint64_t>> listed;
  while (true) {
    ASSIGN_OR_RETURN(ssize_t size,
                     BackingGetdents64(fd, buf.data(), buf.size()));
    if (size == 0) return listed;
    RETURN_IF_ERROR(ForEachDirent(
        std::span<const char>(buf).first(static_cast<size_t>(size)),
        [&](uint64_t ino, std::string_view name) {
          listed.emplace_back(name, ino);
        }));
  }
}

// Whether this kernel's client asks for delegations of directories, which the
// parameter turns off.
constexpr std::string_view kDirectoryDelegations =
    "/sys/module/nfsv4/parameters/directory_delegations";

// What the parameter says; "" for a kernel without it.
absl::StatusOr<std::string> DirectoryDelegations() {
  absl::StatusOr<std::string> says = ReadFileToString(kDirectoryDelegations);
  if (absl::IsNotFound(says.status())) return "";
  return says;
}

// Puts it back as it `was`.
void RestoreDirectoryDelegations(const std::string &was) {
  if (was.empty()) return;
  EXPECT_THAT(WriteStringToFile(kDirectoryDelegations, was), IsOk());
}

// After a statx of a directory that asks the server the client's names in it
// are the server's, though the client had others from before and is within the
// time for which it trusts them (a directory that changed has another
// verifier: fs/nfs/dir.c:nfs_check_verifier): a listing has them, with the
// files' numbers as a statx gives them (nfs_do_filldir and
// fs/nfs/inode.c:nfs_fhget both take the server's fileid), and a lookup finds
// the file that was put in another's place, also where the other one lives on.
// (Of a directory with a file system mounted on it at the server a listing
// gives the number of what is below.) So it is without delegations of
// directories, which dcfs asks for: NamesUnderADelegationOfTheDirectory.
TEST_F(NfsFactsTest, NamesAfterAStatxOfTheDirectoryAreTheServers) {
  ASSERT_OK_AND_ASSIGN(std::string was, DirectoryDelegations());
  absl::Cleanup restore = [&was] { RestoreDirectoryDelegations(was); };
  bool delegates = !was.empty();
  if (delegates) {
    ASSERT_THAT(WriteStringToFile(kDirectoryDelegations, "N"), IsOk());
  }
  for (const auto &[version, protocol] :
       {std::pair<std::string_view, NfsClientVersion>("v4_1",
                                                      NfsClientVersion::kV41),
        std::pair<std::string_view, NfsClientVersion>(
            "v4_2", NfsClientVersion::kV42)}) {
    SCOPED_TRACE(version);
    ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(protocol));
    std::string name = absl::StrCat("listed_", version);
    std::string at_server = absl::StrCat(ServerDir(), "/", name);
    std::string dir = absl::StrCat(nfs, "/", name);
    ASSERT_THAT(MakeFiles(at_server, {"a", "b", "c"}), IsOk());
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), absl::StrCat(at_server, "/a"), DirFd::Cwd(),
                      absl::StrCat(at_server, "/kept"), 0),
        IsOk());
    ASSERT_THAT(InodesListed(dir), IsOk());
    ASSERT_OK_AND_ASSIGN(Handle a, Handle::Of(absl::StrCat(dir, "/a")));
    ASSERT_OK_AND_ASSIGN(Handle b, Handle::Of(absl::StrCat(dir, "/b")));

    ASSERT_THAT(
        BackingRenameat2(DirFd::Cwd(), absl::StrCat(at_server, "/b"),
                         DirFd::Cwd(), absl::StrCat(at_server, "/a"), 0),
        IsOk());
    ASSERT_THAT(BackingOpenat(DirFd::Cwd(), absl::StrCat(at_server, "/d"),
                              O_WRONLY | O_CREAT, 0600),
                IsOk());

    ASSERT_THAT(Fresh(dir), IsOk());
    // Before the listing, which would mend the client's names by itself
    // (fs/nfs/dir.c:nfs_prime_dcache).
    ASSERT_OK_AND_ASSIGN(Handle now, Handle::Of(absl::StrCat(dir, "/a")));
    EXPECT_FALSE(now.SameBytes(a));
    EXPECT_TRUE(now.SameBytes(b));
    ASSERT_OK_AND_ASSIGN(auto listed, InodesListed(dir));
    std::vector<std::string> names;
    for (const auto &[file, ino] : listed) {
      names.push_back(file);
      ASSERT_OK_AND_ASSIGN(struct statx seen,
                           Fresh(absl::StrCat(dir, "/", file)));
      EXPECT_EQ(seen.stx_ino, ino) << file;
      ASSERT_OK_AND_ASSIGN(struct statx there,
                           Fresh(absl::StrCat(at_server, "/", file)));
      EXPECT_EQ(there.stx_ino, ino) << file;
    }
    EXPECT_THAT(names, testing::UnorderedElementsAre("a", "c", "d", "kept"));
  }
}

// An empty file `name` in `dir`, new.
absl::Status MakeFile(std::string_view dir, std::string_view name) {
  return BackingOpenat(DirFd::Cwd(), absl::StrCat(dir, "/", name),
                       O_WRONLY | O_CREAT | O_EXCL, kFileMode)
      .status();
}

absl::Status MoveFile(std::string_view from, std::string_view to) {
  return BackingRenameat2(DirFd::Cwd(), from, DirFd::Cwd(), to, 0);
}

// Gives the name `name` in `dir` to a new file. The one that had it lives on as
// `kept`, so that the new one's number is another.
absl::Status ReplaceFile(std::string_view dir, std::string_view name,
                         std::string_view kept) {
  RETURN_IF_ERROR(
      MoveFile(absl::StrCat(dir, "/", name), absl::StrCat(dir, "/", kept)));
  return MakeFile(dir, name);
}

// The number of the file `name` in `dir` as a lookup has it, "ENOENT" for none.
std::string FileOf(std::string_view dir, std::string_view name) {
  absl::StatusOr<struct statx> seen =
      BackingStatx(DirFd::Cwd(), absl::StrCat(dir, "/", name),
                   AT_STATX_DONT_SYNC, STATX_INO);
  return seen.ok() ? absl::StrCat(seen->stx_ino) : Describe(seen);
}

enum class NameStep {
  kList,           // the client lists the directory and looks the names up
  kStatDirectory,  // a statx of it asks the server
  kChange,         // the server gives "a" to another file, removes "gone" and
                   // makes "new"
  kChangeAgain,    // the server gives "a" to a third file
  kCreate,         // the client makes a file in the directory
};

absl::Status TakeStep(NameStep step, std::string_view at_server,
                      std::string_view dir) {
  switch (step) {
    case NameStep::kList:
      RETURN_IF_ERROR(InodesListed(dir).status());
      for (std::string_view name : {"a", "gone", "new"}) FileOf(dir, name);
      return absl::OkStatus();
    case NameStep::kStatDirectory:
      return Fresh(dir).status();
    case NameStep::kChange:
      RETURN_IF_ERROR(ReplaceFile(at_server, "a", "first"));
      RETURN_IF_ERROR(
          BackingUnlinkat(DirFd::Cwd(), absl::StrCat(at_server, "/gone"), 0));
      return MakeFile(at_server, "new");
    case NameStep::kChangeAgain:
      return ReplaceFile(at_server, "a", "second");
    case NameStep::kCreate:
      return MakeFile(dir, "mine");
  }
  return InternalErrorBuilder() << "no such step";
}

// What the client's names in `dir` are, next to the server's.
std::string NamesHad(std::string_view at_server, std::string_view dir) {
  return absl::StrCat(
      "a ", FileOf(dir, "a") == FileOf(at_server, "a") ? "new" : "old",
      ", gone ", FileOf(dir, "gone") == "ENOENT" ? "none" : "there", ", new ",
      FileOf(dir, "new") == "ENOENT" ? "none" : "there");
}

struct NamesCase {
  std::string_view tag;
  std::string_view options = "nosharecache";
  std::string_view delegations = "Y";  // the parameter, where there is one
  std::vector<NameStep> steps;
  // What a client that takes delegations of directories has; each other one
  // has the server's names.
  std::string_view want;
};

std::vector<NamesCase> NamesCases() {
  using enum NameStep;
  constexpr std::string_view kServers = "a new, gone none, new there";
  bool fixed = AttributesAreTakenBeforeTheDelegation();
  std::string_view old = fixed ? kServers : "a old, gone there, new none";
  return {
      {.tag = "statx", .steps = {kList, kChange, kStatDirectory}, .want = old},
      {.tag = "statx_twice",
       .steps = {kList, kChange, kStatDirectory, kStatDirectory},
       .want = old},
      {.tag = "own_create",
       .steps = {kList, kChange, kStatDirectory, kCreate},
       .want = old},
      // "gone" is not in the listing, so nothing mends it.
      {.tag = "listed",
       .steps = {kList, kChange, kStatDirectory, kList},
       .want = fixed ? kServers : "a new, gone there, new there"},
      {.tag = "another_change",
       .steps = {kList, kChange, kStatDirectory, kChangeAgain, kStatDirectory},
       .want = kServers},
      {.tag = "delegated_before",
       .steps = {kList, kStatDirectory, kChange, kStatDirectory},
       .want = kServers},
      {.tag = "without_delegations",
       .delegations = "N",
       .steps = {kList, kChange, kStatDirectory},
       .want = kServers},
      {.tag = "no_lookup_cache",
       .options = "nosharecache,lookupcache=none",
       .steps = {kList, kChange, kStatDirectory},
       .want = kServers},
  };
}

struct LongListing {
  int old = 0;  // how many of the names are of another file than was listed
  std::string requests;
};

// Lists `dir` of the mount `nfs`, whole, and opens each name, as a population
// of dcfs's does.
absl::StatusOr<LongListing> ListAndOpen(std::string_view nfs,
                                        std::string_view dir) {
  ASSIGN_OR_RETURN(OpCounts before, MountOps(nfs));
  ASSIGN_OR_RETURN(auto listed, InodesListed(dir));
  LongListing result;
  for (const auto &[name, ino] : listed) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::Cwd(), absl::StrCat(dir, "/", name),
                                   O_PATH | O_NOFOLLOW));
    ASSIGN_OR_RETURN(struct statx seen,
                     BackingStatx(fd, "", AT_EMPTY_PATH, kMask));
    if (seen.stx_ino != ino) ++result.old;
  }
  ASSIGN_OR_RETURN(OpCounts after, MountOps(nfs));
  result.requests = Describe(Delta(before, after));
  return result;
}

struct LongListingCase {
  std::string_view tag;
  std::string_view options = "nosharecache";
  std::string_view want = "none";
};

std::vector<LongListingCase> LongListingCases(bool delegates) {
  bool keeps_old = delegates && !AttributesAreTakenBeforeTheDelegation();
  std::vector<LongListingCase> cases = {
      {.tag = "default", .want = keeps_old ? "some" : "none"},
      {.tag = "no_lookup_cache", .options = "nosharecache,lookupcache=none"}};
  // Each READDIR brings the handles then; Linux v6.12's client has no such
  // option.
  if (delegates) {
    cases.push_back(
        {.tag = "handles", .options = "nosharecache,rdirplus=force"});
  }
  return cases;
}

// A listing is the server's in spite of such a delegation, as the client's
// pages of it have the directory's change attribute
// (fs/nfs/dir.c:nfs_readdir_folio_validate), but it mends only the names whose
// handles come with it (nfs_prime_dcache). Those are the first READDIR's
// (nfs_use_readdirplus): in a long directory the other names are of the files
// that had them before. The requests are the price of each option, of a client
// that has nothing cached and of one whose names are all old.
TEST_F(NfsDelegationFactsTest, ALongListingLeavesTheOldNames) {
  constexpr int kFiles = 600;
  ASSERT_OK_AND_ASSIGN(std::string was, DirectoryDelegations());
  bool delegates = !was.empty();
  std::vector<LongListingCase> cases = LongListingCases(delegates);
  // Before the first mount, whose delegation of the export's root a directory
  // made there would have recalled.
  for (const LongListingCase &c : cases) {
    std::string at_server = absl::StrCat(ServerDir(), "/", c.tag);
    ASSERT_THAT(Mkdir(absl::StrCat(at_server, ".kept")), IsOk());
    for (std::string_view suffix : {"", ".new"}) {
      std::string dir = absl::StrCat(at_server, suffix);
      ASSERT_THAT(Mkdir(dir), IsOk());
      for (int i = 0; i < kFiles; ++i) {
        ASSERT_THAT(MakeFile(dir, absl::StrCat("f", i)), IsOk());
      }
    }
  }
  for (const auto &[tag, options, want] : cases) {
    SCOPED_TRACE(tag);
    std::string at_server = absl::StrCat(ServerDir(), "/", tag);
    std::string other = absl::StrCat(at_server, ".new");
    std::string kept = absl::StrCat(at_server, ".kept");
    ASSERT_OK_AND_ASSIGN(std::string nfs,
                         MountExport(NfsClientVersion::kV42, options));
    std::string dir = absl::StrCat(nfs, "/", tag);
    ASSERT_OK_AND_ASSIGN(LongListing cold, ListAndOpen(nfs, dir));
    EXPECT_EQ(cold.old, 0);
    Fact(absl::StrCat("names.long.", tag, ".cold"), cold.requests);

    // The files that had the names live on, elsewhere.
    for (int i = 0; i < kFiles; ++i) {
      std::string name = absl::StrCat("/f", i);
      ASSERT_THAT(MoveFile(at_server + name, kept + name), IsOk());
      ASSERT_THAT(MoveFile(other + name, at_server + name), IsOk());
    }
    ASSERT_THAT(Fresh(dir), IsOk());
    ASSERT_OK_AND_ASSIGN(LongListing changed, ListAndOpen(nfs, dir));
    Fact(absl::StrCat("names.long.", tag, ".changed"),
         absl::StrCat(changed.requests, ", old ", changed.old));
    Pin(absl::StrCat("names.long.", tag), changed.old == 0 ? "none" : "some",
        want);
  }
}

// The server gives the number of a removed file to a new one (ext4 at once),
// and the new file's handle is another: it has the generation of the inode
// (fs/ext4/ialloc.c:__ext4_new_inode, a random number). The client's handle has
// the server's in it (fs/nfs/export.c:nfs_encode_fh), so that a mount of its
// own (nosharecache) gives the same one.
TEST_F(NfsFactsTest, AReusedNumberHasAnotherHandle) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  ASSERT_OK_AND_ASSIGN(std::string other,
                       MountExport(NfsClientVersion::kV41, "nosharecache"));
  ASSERT_THAT(MakeFiles(absl::StrCat(ServerDir(), "/d"), {"f"}), IsOk());
  std::string at_server = absl::StrCat(ServerDir(), "/d/f");
  std::string path = absl::StrCat(nfs, "/d/f");
  ASSERT_OK_AND_ASSIGN(struct statx before, Fresh(path));
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(path));
  ASSERT_OK_AND_ASSIGN(Handle by_other,
                       Handle::Of(absl::StrCat(other, "/d/f")));
  Pin("reused.handle_by_another_mount",
      by_other.SameBytes(handle) ? "same" : "another", "same");

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), at_server, 0), IsOk());
  ASSERT_THAT(BackingOpenat(DirFd::Cwd(), at_server, O_WRONLY | O_CREAT, 0600),
              IsOk());
  ASSERT_THAT(Fresh(absl::StrCat(nfs, "/d")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx after, Fresh(path));
  Pin("reused.number", after.stx_ino == before.stx_ino ? "same" : "another",
      "same");
  ASSERT_OK_AND_ASSIGN(Handle reused, Handle::Of(path));
  Pin("reused.handle", reused.SameBytes(handle) ? "same" : "another",
      "another");
}

// An open with O_CREAT and O_NONBLOCK waits for nobody at a FIFO that somebody
// else has put at the name. Where the client took the name for absent, the
// server's answer for what is no regular file is an EIO.
TEST_F(NfsFactsTest, ACreateFindsWhatIsThereWithoutWaiting) {
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  struct Case {
    std::string_view name;
    mode_t type = 0;
    // Where the client took the name for absent, and where it knows what is
    // there: of an open to read and of one to write.
    int absent = 0;
    int to_read = 0;
    int to_write = 0;
  };
  constexpr Case kCases[] = {
      {.name = "fifo", .type = S_IFIFO, .absent = EIO, .to_write = ENXIO},
      {.name = "socket",
       .type = S_IFSOCK,
       .absent = EIO,
       .to_read = ENXIO,
       .to_write = ENXIO},
      {.name = "null", .type = S_IFCHR, .absent = EIO},
      {.name = "directory",
       .type = S_IFDIR,
       .absent = EISDIR,
       .to_read = EISDIR,
       .to_write = EISDIR},
  };
  auto make = [](const std::string &path, mode_t type) {
    constexpr mode_t kMode = 0755;
    // Documentation/admin-guide/devices.txt: /dev/null.
    constexpr unsigned kMemory = 1;
    constexpr unsigned kNull = 3;
    if (type == S_IFDIR) return Mkdir(path);
    return BackingMknodat(DirFd::Cwd(), path, type | kMode,
                          makedev(kMemory, kNull));
  };
  auto create = [](const std::string &path, int access) {
    return StatusToErrno(
        BackingOpenat(DirFd::Cwd(), path,
                      access | O_CREAT | O_NOFOLLOW | O_NONBLOCK, kFileMode)
            .status());
  };
  for (const Case &c : kCases) {
    SCOPED_TRACE(c.name);
    for (int access : {O_RDONLY, O_WRONLY}) {
      std::string absent = absl::StrCat("/absent_", c.name, access);
      EXPECT_EQ(StatusToErrno(Fresh(absl::StrCat(nfs, absent)).status()),
                ENOENT);
      ASSERT_THAT(make(absl::StrCat(ServerDir(), absent), c.type), IsOk());
      EXPECT_EQ(create(absl::StrCat(nfs, absent), access), c.absent) << access;
    }
    std::string known = absl::StrCat(nfs, "/known_", c.name);
    ASSERT_THAT(make(known, c.type), IsOk());
    EXPECT_EQ(create(known, O_RDONLY), c.to_read);
    EXPECT_EQ(create(known, O_WRONLY), c.to_write);
  }
}

// The time of the last change of a file that is made, closed, opened again and
// written, before and after its delegation is returned. An exclusive create
// moves it on Linux 7.3's knfsd: it keeps the client's verifier, its jiffies,
// as the original time of the write delegation that the same OPEN grants, which
// lies in the future until the jiffies have wrapped, five minutes after the
// boot, so it ignores the client's times at the return and stamps its own
// (fs/nfsd/nfs4state.c:nfsd4_vet_deleg_time, nfsd4_finalize_deleg_timestamps).
// With O_DIRECT the client asks for no delegation
// (fs/nfs/nfs4proc.c:nfs4_map_atomic_open_share), and the next open gets it.
TEST_F(NfsDelegationFactsTest, WhatCreateMovesTheTimesOfTheFile) {
  struct Way {
    std::string_view name;
    int flags = 0;
    bool moves = false;
  };
  for (Way way : {Way{.name = "plain"},
                  Way{.name = "exclusive",
                      .flags = O_EXCL,
                      .moves = KernelAtLeast(kLinux73)},
                  Way{.name = "direct", .flags = O_EXCL | O_DIRECT}}) {
    ASSERT_OK_AND_ASSIGN(std::string nfs, Remount(NfsClientVersion::kV42));
    constexpr int kFiles = 8;
    std::vector<std::string> names;
    std::vector<std::string> before;
    for (int i = 0; i < kFiles; ++i) {
      std::string name = absl::StrCat("/", way.name, i);
      std::string path = absl::StrCat(nfs, name);
      ASSERT_THAT(BackingOpenat(DirFd::Cwd(), path,
                                O_WRONLY | O_CREAT | way.flags, kFileMode),
                  IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                           BackingOpenat(DirFd::Cwd(), path, O_RDWR));
      ASSERT_THAT(BackingWrite(fd, path.data(), path.size()).status(), IsOk());
      ASSERT_OK_AND_ASSIGN(struct statx stx, Fresh(path));
      names.push_back(name);
      before.push_back(
          absl::StrCat(stx.stx_mtime.tv_sec, ".", stx.stx_mtime.tv_nsec));
    }
    ASSERT_THAT(UnmountAll(), IsOk());
    std::vector<std::string> after;
    for (const std::string &name : names) {
      ASSERT_OK_AND_ASSIGN(struct statx stx,
                           Fresh(absl::StrCat(ServerDir(), name)));
      after.push_back(
          absl::StrCat(stx.stx_mtime.tv_sec, ".", stx.stx_mtime.tv_nsec));
    }
    // (Each of them moves, and by its own write.)
    EXPECT_EQ(after != before, way.moves) << way.name;
  }
}

// What nfsd counts of one operation: the number of the operation in its
// "proc4ops" line of /proc/net/rpc/nfsd (fs/nfsd/stats.c:nfsd_show, one count
// for each opnum from 0, which nfsd4_proc_compound raises for every operation
// it executes: fs/nfsd/nfs4proc.c, Linux v6.12.122, v6.18.68 and v7.3.9).
// The client's mountstats name a compound by its main operation, so they
// do not show the SETATTR that a DELEGRETURN carries.
constexpr size_t kOpDelegreturn = 8;
constexpr size_t kOpSetattr = 34;

absl::StatusOr<uint64_t> NfsdOpCount(size_t opnum) {
  ASSIGN_OR_RETURN(std::string stats, ReadFileToString("/proc/net/rpc/nfsd"));
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.empty() || words[0] != "proc4ops") continue;
    // Words 0 and 1 are the name and the number of counts.
    uint64_t calls = 0;
    if (words.size() <= opnum + 2 ||
        !absl::SimpleAtoi(words[opnum + 2], &calls)) {
      return InternalErrorBuilder()
             << "no count of operation " << opnum << " in: " << line;
    }
    return calls;
  }
  return InternalErrorBuilder() << "no proc4ops line in /proc/net/rpc/nfsd";
}

// The return of a write delegation carries a SETATTR of the times when the
// server grants delegated timestamps (Linux 7.3's always,
// fs/nfsd/nfs4state.c:nfs4_open_delegation, v7.3.9; 6.18's only with
// CONFIG_NFSD_V4_DELEG_TIMESTAMPS, which is unset here; 6.12 has none), and
// knfsd commits it on a sync export (fs/nfsd/vfs.c:nfsd_setattr). The
// spin-up ratchet's windows rest on it: test/qemu/README.md has the rest.
TEST_F(NfsDelegationFactsTest, TheReturnOfAWriteDelegationCarriesTheTimes) {
  constexpr int kFiles = 8;
  ASSERT_OK_AND_ASSIGN(std::string first, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(first, "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/f", i), "hello"), IsOk());
  }
  // A new mount has nothing cached, and the server grants a write
  // delegation on the open of an existing file for reading and writing (an
  // open for writing alone gets none from Linux 6.12's, which leases a
  // file it has open for both: fs/nfsd/nfs4state.c:nfs4_set_delegation,
  // find_rw_file, v6.12.122; v6.18 adds the read access:
  // nfsd4_add_rdaccess_to_wrdeleg). No cache is dropped: a drop would run
  // nfsd's shrinker, which recalls delegations on its own schedule.
  ASSERT_OK_AND_ASSIGN(std::string nfs, Remount(NfsClientVersion::kV42));
  dir = absl::StrCat(nfs, "/d");
  std::vector<FileDescriptor> opened;
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(dir, "/f", i), O_RDWR));
    ASSERT_THAT(BackingWrite(fd, "hello", 5).status(), IsOk());
    opened.push_back(std::move(fd));
  }
  // The sync goes through a file's descriptor: with an open of the mount's
  // directory for it, Linux 7.3 counted nine DELEGRETURNs, not eight.
  ASSERT_THAT(BackingSyncfs(opened.back()), IsOk());
  opened.clear();
  ASSERT_OK_AND_ASSIGN(uint64_t setattrs_before, NfsdOpCount(kOpSetattr));
  ASSERT_OK_AND_ASSIGN(uint64_t returns_before, NfsdOpCount(kOpDelegreturn));
  // The unmount evicts every inode of the mount, and the eviction of an
  // inode returns its delegation and waits for the answer
  // (fs/nfs/nfs4super.c:nfs4_evict_inode, fs/nfs/delegation.c:
  // nfs_inode_evict_delegation, issync 1; nfs_kill_super evicts before
  // nfs_free_server returns what is left). The SETATTR of the times rides in
  // the return of a delegation granted with timestamps whichever way it is
  // returned (fs/nfs/nfs4proc.c:_nfs4_proc_delegreturn, Linux v7.3.9).
  ASSERT_THAT(UnmountAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t setattrs_after, NfsdOpCount(kOpSetattr));
  ASSERT_OK_AND_ASSIGN(uint64_t returns_after, NfsdOpCount(kOpDelegreturn));
  uint64_t setattrs = setattrs_after - setattrs_before;
  uint64_t returns = returns_after - returns_before;
  Fact("m13.delegreturns_of_eight_written_files", absl::StrCat(returns));
  Fact("m13.setattrs_of_eight_written_files", absl::StrCat(setattrs));
  EXPECT_EQ(returns, static_cast<uint64_t>(kFiles));
  EXPECT_EQ(setattrs, KernelAtLeast(kLinux73) ? kFiles : 0u);
}

// Mounts of one export with the same options share a superblock
// (fs/nfs/super.c:nfs_compare_super), and with it the client's names and
// delegations. So a mount made anew has the old names of
// NamesUnderADelegationOfTheDirectory for as long as another mount lives,
// though the client has been told to take no more delegations of directories,
// and the server's once none did. The other may be a mount of a directory in
// the export. (Linux v6.12 and v6.18 take no such delegations, and have the
// server's names each time: there this does not show the sharing.)
TEST_F(NfsDelegationFactsTest, AMountBesideAnotherHasItsOldNames) {
  using enum NameStep;
  ASSERT_OK_AND_ASSIGN(std::string was, DirectoryDelegations());
  absl::Cleanup restore = [&was] { RestoreDirectoryDelegations(was); };
  constexpr std::string_view kServers = "a new, gone none, new there";
  // Both before the first mount: a name made at the server later would recall
  // the client's delegation of the export's root.
  for (std::string_view name : {"/shared", "/shared_below"}) {
    ASSERT_THAT(MakeFiles(absl::StrCat(ServerDir(), name), {"a", "gone"}),
                IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(ServerDir(), name, "/below")), IsOk());
  }
  for (std::string_view below : {"", "/below"}) {
    SCOPED_TRACE(absl::StrCat("the other mount is of the export's ", below));
    std::string name = absl::StrCat("/shared", below.empty() ? "" : "_below");
    std::string at_server = absl::StrCat(ServerDir(), name);
    if (!was.empty()) {
      ASSERT_THAT(WriteStringToFile(kDirectoryDelegations, "Y"), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(std::string first,
                         MountExport(NfsClientVersion::kV42));
    for (NameStep step : {kList, kChange, kStatDirectory}) {
      ASSERT_THAT(TakeStep(step, at_server, absl::StrCat(first, name)), IsOk());
    }
    // After the change: a mount of a directory may take a delegation on the way
    // to it.
    ASSERT_THAT(MountExport(NfsClientVersion::kV42, /*options=*/"",
                            below.empty() ? "" : absl::StrCat(name, below)),
                IsOk());
    if (!was.empty()) {
      ASSERT_THAT(WriteStringToFile(kDirectoryDelegations, "N"), IsOk());
    }
    ASSERT_THAT(InDebian({"/bin/umount", first.substr(kDebian.size())}),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        std::string anew,
        MountExportAgain(first, NfsClientVersion::kV42, /*options=*/""));
    Pin(absl::StrCat("names.anew_beside_another", below),
        NamesHad(at_server, absl::StrCat(anew, name)),
        was.empty() || AttributesAreTakenBeforeTheDelegation()
            ? kServers
            : "a old, gone there, new none");
    ASSERT_OK_AND_ASSIGN(std::string alone, Remount(NfsClientVersion::kV42));
    Pin(absl::StrCat("names.anew_alone", below),
        NamesHad(at_server, absl::StrCat(alone, name)), kServers);
  }
}

struct NamesRun {
  NamesCase what;
  std::string name;  // of its directory, and in the facts
  NfsClientVersion version = NfsClientVersion::kV42;
  std::string at_server = {};
  std::string dir = {};
  size_t taken = 0;  // how many of the steps
};

std::vector<NamesRun> NamesRuns() {
  std::vector<NamesRun> runs;
  for (const NamesCase &c : NamesCases()) {
    runs.push_back({.what = c,
                    .name = absl::StrCat("v4_1.", c.tag),
                    .version = NfsClientVersion::kV41});
    runs.push_back({.what = c,
                    .name = absl::StrCat("v4_2.", c.tag),
                    .version = NfsClientVersion::kV42});
  }
  // NFSv3 has no delegations, whatever the parameter says.
  NamesCase statx = NamesCases().front();
  statx.want = "a new, gone none, new there";
  runs.push_back({.what = std::move(statx),
                  .name = "v3.statx",
                  .version = NfsClientVersion::kV3});
  return runs;
}

// Takes the next steps of `run` up to a statx of the directory, or all.
absl::Status TakeSteps(NamesRun &run, bool all) {
  while (run.taken < run.what.steps.size()) {
    NameStep step = run.what.steps[run.taken++];
    RETURN_IF_ERROR(TakeStep(step, run.at_server, run.dir));
    if (!all && step == NameStep::kStatDirectory) break;
  }
  return absl::OkStatus();
}

// What a client that holds a delegation of a directory asks the server while
// nothing changes: nothing. A statx that asks the server, a listing and the
// lookups of names that are there and of one that is not are all answered from
// its cache (fs/nfs/inode.c:__nfs_revalidate_inode, fs/nfs/dir.c, Linux
// v7.3.9). Where a kernel has no delegation of a directory, each statx is a
// GETATTR, and that is all the fact says there.
TEST_F(NfsDelegationFactsTest, ADelegatedDirectoryAsksNothingAgain) {
  ASSERT_OK_AND_ASSIGN(std::string was, DirectoryDelegations());
  std::string at_server = absl::StrCat(ServerDir(), "/held");
  ASSERT_THAT(MakeFiles(at_server, {"a", "b"}), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string nfs, MountExport(NfsClientVersion::kV42));
  std::string dir = absl::StrCat(nfs, "/held");
  // The listing asks for the permission, which makes the client ask for a
  // delegation with its next GETATTR, which the statx forces.
  ASSERT_THAT(InodesListed(dir), IsOk());
  for (std::string_view name : {"a", "b", "absent"}) FileOf(dir, name);
  ASSERT_THAT(Fresh(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(OpCounts asked, Measure(nfs, [&]() -> absl::Status {
                         for (int i = 0; i < 5; ++i) {
                           RETURN_IF_ERROR(Fresh(dir).status());
                           RETURN_IF_ERROR(InodesListed(dir).status());
                           for (std::string_view name : {"a", "b", "absent"}) {
                             FileOf(dir, name);
                           }
                         }
                         return absl::OkStatus();
                       }));
  if (was.empty()) {
    Fact("held.repeat", Describe(asked));
  } else {
    Pin("held.repeat", Describe(asked), "");
  }
}

// The client's names in a directory after a statx that asked the server, where
// the directory changed there. The new verifier makes it ask for each name
// again (fs/nfs/dir.c:nfs_check_verifier). But Linux v7.3.9 may take a
// delegation of the directory with that GETATTR (nfs4proc.c:
// _nfs4_proc_getattr), and leaves the verifier then (inode.c:nfs_update_inode):
// it has the old names until it sees another change, unless it has the patch
// (AttributesAreTakenBeforeTheDelegation). A delegation from before is recalled
// before the change, and does no harm. With lookupcache=none it asks for each
// name, but for one it was told under the delegation.
TEST_F(NfsDelegationFactsTest, NamesUnderADelegationOfTheDirectory) {
  // Each run takes its delegation before the first of them changes a directory
  // that is delegated. The last case of the suite, as delegations are recalled
  // from there on.
  ASSERT_OK_AND_ASSIGN(std::string was, DirectoryDelegations());
  absl::Cleanup restore = [&was] { RestoreDirectoryDelegations(was); };
  auto set_parameter = [&was](const NamesCase &c) {
    return was.empty()
               ? absl::OkStatus()
               : WriteStringToFile(kDirectoryDelegations, c.delegations);
  };
  std::vector<NamesRun> runs = NamesRuns();
  for (NamesRun &run : runs) {
    run.at_server = absl::StrCat(ServerDir(), "/", run.name);
    ASSERT_THAT(MakeFiles(run.at_server, {"a", "gone"}), IsOk());
  }
  for (NamesRun &run : runs) {
    SCOPED_TRACE(run.name);
    ASSERT_THAT(set_parameter(run.what), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string nfs,
                         MountExport(run.version, run.what.options));
    run.dir = absl::StrCat(nfs, "/", run.name);
    ASSERT_THAT(TakeSteps(run, /*all=*/false), IsOk());
  }
  ASSERT_THAT(NoRecallYet(), IsOk());
  for (NamesRun &run : runs) {
    SCOPED_TRACE(run.name);
    ASSERT_THAT(set_parameter(run.what), IsOk());
    ASSERT_THAT(TakeSteps(run, /*all=*/true), IsOk());
    Pin(absl::StrCat("names.", run.name), NamesHad(run.at_server, run.dir),
        was.empty() ? "a new, gone none, new there" : run.what.want);
  }
}

}  // namespace
}  // namespace dcfs
