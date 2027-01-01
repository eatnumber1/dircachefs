// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The fixture of the facts of the NFS client (kernel_facts_nfs_test.cc, on
// UML, and kernel_facts_nfs_qemu_test.cc): an export of a directory of the
// test's first disk for each case, client mounts of it, and the server's
// restarts. A binary that links it starts the servers once, for all its
// suites.
#ifndef TEST_QEMU_GUEST_NFS_FACTS_FIXTURE_H_
#define TEST_QEMU_GUEST_NFS_FACTS_FIXTURE_H_

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"
#include "test/qemu/guest/posix_acl.h"

namespace dcfs {

// The counts of the mount whose mount point (as this process sees it) is
// `mount_point`: the lines below "per-op statistics" of its device block
// (Documentation/filesystems/nfs/nfs-rpc-stats?: nfs-utils's mountstats(8)
// reads the same lines), each "<NAME>: <calls> ...".
absl::StatusOr<OpCounts> MountOps(std::string_view mount_point);

uint64_t CallsOf(const OpCounts &counts, std::string_view op);

// The operations that were called between `before` and `after`, "OP+n" each,
// without SEQUENCE (the session's own bookkeeping of NFSv4.1 and later).
OpCounts Delta(const OpCounts &before, const OpCounts &after);

std::string Describe(const OpCounts &counts);

// The name of the errno of `status` for the facts, "OK" for none.
std::string Describe(const absl::Status &status);

template <typename T>
std::string Describe(const absl::StatusOr<T> &result) {
  return Describe(result.status());
}

void Fact(std::string_view name, std::string_view value);

// A fact that is pinned: logged, and a failure if it is not `want`.
void Pin(std::string_view name, std::string_view got, std::string_view want);

// statx of `path` or of an open descriptor, forced to ask the server.
inline constexpr unsigned kMask = STATX_BASIC_STATS | STATX_BTIME;
inline constexpr int kForce = AT_STATX_FORCE_SYNC;

absl::StatusOr<struct statx> Fresh(std::string_view path);

absl::StatusOr<struct statx> Fresh(const FileDescriptor &fd);

// "<mtime> <ctime>" of a statx, to see whether a directory changed.
std::string Times(const struct statx &sx);

// What a read of one byte through the descriptor `fd` gives.
absl::Status ReadOneByte(const FileDescriptor &fd);

// What opening the object `fd` names, for reading, through /proc/self/fd, and
// reading a byte of it, gives.
absl::Status ReopenAndRead(const FileDescriptor &fd);

// chosen: the first fsid exported.
inline constexpr int kFirstFsid = 100;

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

// The names of `dir` that the client made (.nfs...), and the others.
struct Names {
  std::vector<std::string> silly;
  std::vector<std::string> other;
};

// The two handles taken before a move, opened on a cold client or a cold
// server.
struct OldHandleCase {
  bool subtree;
  bool cold_server;
  std::string_view tag;
};

class NfsFactsTest : public testing::Test {
 public:
  NfsFactsTest() = default;
  ~NfsFactsTest() override;
  NfsFactsTest(const NfsFactsTest &) = delete;
  NfsFactsTest &operator=(const NfsFactsTest &) = delete;
  NfsFactsTest(NfsFactsTest &&) = delete;
  NfsFactsTest &operator=(NfsFactsTest &&) = delete;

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
  static constexpr std::string_view kSearchedDevice = "/dev/vdb";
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

  // Mounts the disk `device` (/dev/vdb) on `name` below the export,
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
absl::StatusOr<std::string> WhereIs(const FileDescriptor &fd);

absl::StatusOr<Names> SplitNames(std::string_view dir);

// A file of the server's own, which an NFS lookup of `dir` finds as `name`:
// the directory `dir` of a mount with the files `names` in it.
absl::Status MakeFiles(std::string_view dir,
                       std::initializer_list<std::string_view> names);

// The calls `action` makes on the mount `nfs`.
absl::StatusOr<OpCounts> Measure(const std::string &nfs,
                                 absl::FunctionRef<absl::Status()> action);

// Waits for the REMOVEs under way in `dir`, which holds more than the file
// that is going: rmdir takes the rmdir_sem that they hold for read
// (fs/nfs/unlink.c:nfs_call_unlink; fs/nfs/dir.c:nfs_rmdir), and then fails.
absl::Status Settle(std::string_view dir);

// The names in `dir`, the client's .nfs ones as ".nfs*".
absl::StatusOr<std::string> Listing(std::string_view dir);

absl::StatusOr<std::string> Contents(std::string_view path);

absl::Status UnlinkBesideNamelessDentry(const std::string &nfs,
                                        std::string_view version, Held &held);

// What a held descriptor gives after the unlink. The server's open state
// keeps the file for an open descriptor until the server forgets it (a
// restart); nothing else does.
void PinHeldAfterUnlink(const Held &held, std::string_view version,
                        std::string_view when, bool alive);

// Why dcfs gives a removed file a hidden name of its own (russ, 2026-12-25:
// "If the kernel's NFS ever gets proper support for the O_PATH stuff, we
// should get alerted"). The two are the traces of the cases that pin the need.
inline constexpr std::string_view kNeedForHiddenNames =
    "If NFS keeps a removed file without a name now, dcfs's hidden names of "
    "removed files may no longer be needed: see row F3158. They can go only "
    "when every kernel and every server that dcfs supports does so.";
inline constexpr std::string_view kNeedForAnOpenFile =
    "This is a file that is open. If only this changed, the server keeps open "
    "files now (OPEN4_RESULT_PRESERVE_UNLINKED), a first sign and no reason "
    "to drop dcfs's hidden names: a holder of an O_PATH descriptor has no "
    "open at the server.";

// The need that a held descriptor of `flags` pins, for a trace.
std::string NeedFor(int flags);

// The servers, for a test's source to register.
class NfsStackEnvironment : public ::testing::Environment {
 public:
  void SetUp() override;
  void TearDown() override;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NFS_FACTS_FIXTURE_H_
