// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_GUEST_H_
#define TEST_QEMU_GUEST_GUEST_H_

// The helpers of a guest test written in C++: what a scenario that mounts a
// file system, does things to it as some user, crashes it and compares trees
// needs. A test is a `qemu_cc_test` that links this library; what only dcfs's
// tests need is in dcfs_mount.h. Nothing here waits for a time: the
// mount is awaited on the mount table and the daemon's exit, a child on its
// exit. Every call that can fail returns a Status that names what it did.

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"

namespace dcfs {

// Who a function runs as: setresgid, setgroups, then setresuid, in that order.
// It is not bedrock::Credentials, which also carries a umask this helper would
// silently ignore.
struct Identity {
  uid_t uid;
  gid_t gid;
  std::vector<gid_t> groups;
};

// Runs `fn` in a forked child (so a chdir, a changed identity or a held
// descriptor does not outlive it), optionally as `as`, and returns what `fn`
// returned, carried back over a socket with its Status whole (code, message
// and payloads, so StatusToErrno reads the same). The child is waited for
// before this returns. An error if the child could not be made or become
// `as`, or if it died before `fn` returned (the Status says how).
absl::StatusOr<std::string> InChild(
    absl::FunctionRef<absl::StatusOr<std::string>()> fn,
    absl::optional_ref<const Identity> as = std::nullopt);

// Where a dcfs mount is and how it is started: mount options are
// the dcfs mount options of the mount helper (docs/design.md, mount helper).
struct MountSpec {
  std::string source;      // the backing directory
  std::string mountpoint;  // an existing directory
  std::string cache_db;    // the cache database, in a directory that exists
  // e.g. "max_file_size=1G".
  std::vector<std::string> flags = {};
  // mount(8)'s generic flags, as given to the helper (e.g. "nosuid").
  std::vector<std::string> generic_flags = {};
  // Flags of the mount helper itself, before -o (e.g. "-N", "1").
  std::vector<std::string> helper_flags = {};
  // A command the daemon runs under (a tracer: strace ... --), empty for
  // none. Its last word is the program to run in place of kDcfsBinary, a
  // path whose last component is mount.dcfs, which the binary's argv[0]
  // dispatch reads; the mount helper's arguments follow it. The daemon's pid
  // is then the command's, and its exit status the command's.
  std::vector<std::string> run_under = {};
  // A directory the daemon runs chrooted at (with kDcfsBinary below it), or
  // empty for none. `source`, `mountpoint` and `cache_db` are then paths
  // under it, given to the daemon as seen from it.
  std::string root = {};
  // false: no foreground, so the wrapper forks the daemon (which logs to
  // syslog) and exits once it serves. Only under a `run_under` tracer that
  // follows forks (strace -f), whose pid lives as long as the daemon does.
  bool foreground = true;
  // The daemon's stdout and stderr are a socket whose other end the DcfsMount
  // keeps, unread, until CloseLog(): then its later log lines are writes to a
  // socket with no reader (EPIPE, and SIGPIPE), as when `dcfs | tee` loses
  // its tee. Log() then reads nothing.
  bool log_to_socket = false;
};

// Where guest/init puts the dcfs binary of a `qemu_cc_test` with `dcfs = True`
// (its data is under /test/data).
inline constexpr std::string_view kDcfsBinary = "/test/data/dcfs";

// The users credentials_test.cc names: alice is uid and gid 1000 and in group
// 2000; bob is not in group 2000. chosen: 1000 is the lowest uid useradd(8)
// gives a regular user (login.defs(5), UID_MIN); bob's 1001 is the next one.
inline constexpr uid_t kAliceUid = 1000;
inline constexpr gid_t kAliceGid = 1000;
inline constexpr gid_t kSharedGroup = 2000;
inline constexpr uid_t kBobUid = 1001;
inline constexpr gid_t kBobGid = 1001;

// bash(1), EXIT STATUS: a command that cannot run exits 126 when it is found
// but not executable and 127 when it is not found. A child that fails before
// its program runs exits with these, as the helpers' children do.
inline constexpr int kExitSetupFailed = 126;
inline constexpr int kExitExecFailed = 127;

// The 12 bits of st_mode that are the file mode bits, not the file type
// (inode(7)).
inline constexpr mode_t kModeBits = 07777;

// The daemon of a file system, and the mount it makes.
struct DaemonSpec {
  std::string program;            // an absolute path
  std::vector<std::string> argv;  // argv[0] included
  // The mount's type, as the mount table names it ("fuse.<subtype>").
  std::string type;
  std::string mountpoint;  // an existing directory
  // A directory the daemon runs chrooted at, or empty for none. `program` and
  // `argv` are then as seen from it; `mountpoint` is not.
  std::string root = {};
  // The daemon's stdout and stderr are a socket whose other end the
  // DaemonMount keeps, unread, until CloseLog(): then its later log lines are
  // writes to a socket with no reader (EPIPE, and SIGPIPE), as when
  // `daemon | tee` loses its tee. Log() then reads nothing.
  bool log_to_socket = false;
};

// A running file system daemon (in the foreground, a child of the test) and its
// mount. dcfs's is StartDcfsMount()'s (dcfs_mount.h).
class DaemonMount {
 public:
  // Starts the daemon, which must stay in the foreground, and returns once the
  // mount is in the table and the daemon answers a stat of it. If the daemon
  // exits first, the error carries its exit and its stderr.
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Start(
      DaemonSpec spec);

  // The old names of StartDcfsMount() (dcfs_mount.h) and of Start() above, for
  // the tests that say DcfsMount. Once no test does they go, and MountSpec and
  // kDcfsBinary above move to dcfs_mount.h.
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Start(
      MountSpec spec);
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartProgram(
      std::string program, std::vector<std::string> argv, std::string type,
      std::string mountpoint);

  // A mount that was not Unmount()ed or Crash()ed has its daemon killed and
  // reaped, so a failed test leaves no process behind.
  ~DaemonMount();
  DaemonMount(const DaemonMount &) = delete;
  DaemonMount &operator=(const DaemonMount &) = delete;
  DaemonMount(DaemonMount &&) = delete;
  DaemonMount &operator=(DaemonMount &&) = delete;

  // `umount` of the mountpoint, then waits for the daemon to exit; its exit
  // status must be 0. An error if the daemon is already gone.
  absl::Status Unmount();

  // SIGKILLs the daemon and returns at once: it is not waited for, so what
  // notices the death (the umount helper's lock, the next start) can be
  // observed while the daemon is still exiting. Crash() or Reap() finishes the
  // job.
  absl::Status Kill() const;

  // SIGSTOPs the daemon and returns once it has stopped (waitid(2) with
  // WSTOPPED): it serves nothing until Continue().
  absl::Status Stop() const;
  // SIGCONTs a daemon Stop() stopped.
  absl::Status Continue() const;

  // Waits for the daemon to exit (after Kill()) and reaps it, leaving the mount
  // as it is: for a test that unmounts the dead mount itself. Its wait status.
  absl::StatusOr<int> Reap();

  // The daemon's pid, or an error once it has been reaped.
  absl::StatusOr<pid_t> Running() const;

  // OK if the daemon has not exited. Running() only says it was not reaped
  // by this object; a daemon that died is a zombie until then, and this finds
  // it: an error naming how it ended and its stderr. Does not reap it, so
  // Unmount(), Crash() and Reap() still work after it.
  absl::Status Alive() const;

  // SIGKILLs the daemon, waits for it and detaches the dead mount (`umount
  // -l`): the daemon dies at an arbitrary point of whatever it was doing. An
  // error if the daemon is already gone.
  absl::Status Crash();

  // Closes this end of the daemon's log socket (DaemonSpec::log_to_socket).
  absl::Status CloseLog();

  // What the daemon wrote to stdout and stderr so far.
  absl::StatusOr<std::string> Log() const;

 private:
  DaemonMount(DaemonSpec spec, pid_t pid, std::string log_path,
              FileDescriptor log_reader);

  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Spawn(
      DaemonSpec spec);
  // Returns `daemon` once it answers on its mountpoint. `mounts` is the open
  // mount table, opened before the daemon was started.
  static absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> AwaitServing(
      std::unique_ptr<DaemonMount> absl_nonnull daemon,
      const FileDescriptor &mounts);
  // The error for a daemon that ended as `wait_status` says `when`, with its
  // log.
  absl::Status DaemonEnded(int wait_status, std::string_view when) const;

  DaemonSpec spec_;
  std::optional<pid_t> pid_;  // empty once reaped
  std::string log_path_;
  FileDescriptor log_reader_;
};

// The old name, for the tests that still say it.
using DcfsMount = DaemonMount;

// Stats the root of the topmost mount on `mountpoint`, an absolute path, and
// returns once that mount has answered: a FUSE mount answers only after its
// server has answered the kernel's FUSE_INIT, so this is the wait for a
// FUSE mount to be served. "/" is the process's root: its root dentry, not
// a mount stacked on it, unless the path walks into that mount.
absl::Status StatTopmostRoot(std::string_view mountpoint);

// The guest's disk (TEST_TMPDIR), without the trailing slash.
std::string TestTmp();

// Creates the directory `path` (mode 0755).
absl::Status Mkdir(std::string_view path);

// Writes `contents` to `path`, which is created (mode 0644) or truncated.
absl::Status WriteFile(std::string_view path, std::string_view contents = "");

// The kernel's writeback as the quiet kernel has it (guest/init;
// test/qemu/README.md, "A quiet kernel"), for as long as it lives:
// periodic writeback off, an expiry of a day; the values before it are
// written back when it goes. dcfs's sync points follow the two (row F1062),
// so a test that must see no sync point of its own pins them before it
// starts dcfs: in a noisy guest (DCFS_NOISY=1) they are the kernel's
// defaults otherwise. testutil quiet-writeback does the same for a guest
// script (which has a guest of its own, so it puts nothing back).
class QuietWriteback {
 public:
  static absl::StatusOr<QuietWriteback> Pin();
  QuietWriteback(QuietWriteback &&other) noexcept
      : saved_(std::exchange(other.saved_, {})) {}
  QuietWriteback &operator=(QuietWriteback &&) = delete;
  QuietWriteback(const QuietWriteback &) = delete;
  QuietWriteback &operator=(const QuietWriteback &) = delete;
  ~QuietWriteback();

 private:
  QuietWriteback() = default;
  // Each setting's path and its value before the pin.
  std::vector<std::pair<std::string, std::string>> saved_;
};

// What is wrong with vm.dirty_bytes and vm.dirty_background_bytes of the guest
// whose /proc is under `root` ("" for the running kernel's), one line each;
// nothing when they are right. A quiet time-travel=ext guest (its command
// line has " time-travel=ext:" and not " dcfs_noisy=1 ") has them fixed at
// 20971520 and 10485760 by the command line's sysctl.vm.* words, so that
// writeback batches do not follow its memory (test/qemu/README.md, "Disk
// request counts"); every other guest reads 0, the kernel's percentages.
std::vector<std::string> DirtyPinProblems(std::string_view root = "");

// Whether the kernel whose /proc is under `root` ("" for the running one's) is
// older than Linux 6.18, which lacks the floor that __wb_calc_thresh gives a
// bdi from 6.18 (mm/page-writeback.c: wb_thresh = max(wb_thresh, (thresh -
// dirty) / 8)). Goes when 6.12 is no longer a tested kernel.
absl::StatusOr<bool> LacksWritebackFloor(std::string_view root = "");

// On a kernel that lacks the floor, gives every disk of the guest whose
// /sys/class/bdi is under `root` an equal share of 40 percent of the writeback
// threshold, as its min_ratio_fine: on 6.12 a disk with no share has its
// first dirty page written by a flusher. Touches no bdi on a kernel with the
// floor, and none that is not a disk (btrfs's own, loop, dm, FUSE: they keep
// the kernel's share). docs/design.md, "Whose cgroup a write is charged to".
absl::Status ReserveDiskWriteback(std::string_view root = "");

// What is wrong with the disks' shares, one line each; nothing when they are
// right: ReserveDiskWriteback's on a kernel without the floor, 0 on the
// others.
std::vector<std::string> DiskWritebackProblems(std::string_view root = "");

// One line per entry under `dir`, sorted by path, with the path escaped:
// "<path> <type> <size> <mode> <links>" and, for a regular file, the checksum
// of its contents. What two trees must agree on to be the same tree: the
// served one and the backing filesystem's.
absl::StatusOr<std::vector<std::string>> Snapshot(std::string_view dir);

// OK if the trees at `a` and `b` have the same Snapshot; otherwise the lines
// that differ, each marked with the side it is on.
absl::Status CompareTrees(std::string_view a, std::string_view b);

// The read requests ("rios") that the tasks of a cgroup issued to the block
// device major:minor, from the text of the cgroup's io.stat (one line per
// device: "8:16 rbytes=.. wbytes=.. rios=.. wios=.. dbytes=.. dios=.."; the
// same fields guest/cost_lib.sh `cost_cgroup_io` sums); 0
// when the device has no line (nothing of the cgroup has touched it yet).
// Error if a line of the device has no rios field.
absl::StatusOr<uint64_t> CgroupReadRequests(std::string_view io_stat,
                                            unsigned major, unsigned minor);

// The read requests that the processes of the cost cgroup have issued to the
// block device `device` (vdb or /dev/vdb) so far: the test binary and the
// daemon, exited ones included (/sys/fs/cgroup/dcfs, which guest/init starts
// them in). That is what dcfs and the test caused, not what else in the guest
// read the disk (the kernel's own readers, the filesystem's workers), which the
// device's own counter adds. A device the cgroup never touched counts 0, so a
// check that expects 0 must also show that this counter sees a read
// (rename_diff_test.cc, RenameDiffCounterTest).
absl::StatusOr<uint64_t> CostCgroupReadRequests(std::string_view device);

// What guest/lib.sh `drop_caches` does for the filesystem holding
// `backing_dir`: sync it, flush every block device's buffers, then drop the
// kernel's page, dentry and inode caches (DropKernelCaches).
absl::Status DropCaches(std::string_view backing_dir);

// BLKFLSBUF on the mounted, non-device-mapper block devices, only where the
// kernel was built without SMP (flush_devices.h says why), then
// `echo 3 > /proc/sys/vm/drop_caches`, writing nothing back first: what
// /bin/drop_caches runs for guest/lib.sh's drop_caches. Measured in
// drop_caches_reads_device_test.cc.
absl::Status DropKernelCaches();
absl::Status FlushBlockDeviceBuffers();

// What guest/lib.sh `drop_caches_quiesced` does for the filesystem holding
// `backing_dir`: sync, drop the kernel's caches, freeze and thaw the
// filesystem (xfs finishes its deferred inode inactivation then, which would
// read the device inside a measured window), drop the caches again. The
// shell version also waits for the daemon to go quiet; this one does not,
// since nothing here may wait for a time.
absl::Status DropCachesQuiesced(std::string_view backing_dir);

// The shared check of a scenario compared with the backing filesystem's own
// answer: a gtest failure that shows the backing's value and dcfs's.
void ExpectSameAsBacking(std::string_view backing, std::string_view served);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_GUEST_H_
