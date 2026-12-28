// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spin-up ratchet over an NFS mount (russ, 2026-12-25, relayed by Product:
// "we rely on it for spinup avoidance, which should be a ratchet. No?"): the
// scenario of
// guest/spinup_ratchet_test.cc, with the backing a mount by NFSv4.2 of an
// export of an ext4 disk of the guest's own, in the same guest. Its windows
// are cut as that test's are (read its header first: asleep-eligible and awake
// windows, the quiescence that starts and ends a window, the controls), and
// what is counted in an asleep window is two things:
//   * the requests of the EXPORT's disk (reads, writes, flushes, discards, as
//     there), which say whether the server's disk would have been touched; and
//   * the client's calls to the server by operation, from this mount's block
//     of /proc/self/mountstats (the per-op lines), which say what dcfs made the
//     NFS client ask, and so what a server whose disk sleeps would have to
//     answer.
// The table is test/qemu/spinup_ratchet.txt, platform `qemu-nfs`: a disk row
// is of a kind and its count the nominal 1, as on qemu; an operation row is
// `nfs-OP` and its count exact for the operations of OpIsExact, nominal for
// the others (below). An added request fails the test; a removed one must be
// taken out of the table in the same change.
//
// WHY ONE PLATFORM. There is no UML target: a UML guest cannot have the Debian
// image (qemu_cc_test.bzl refuses a rootfs with uml), and the NFS userland
// (rpc.nfsd, exportfs, rpc.mountd, rpcbind, rpc.idmapd) lives only in that
// image; the UML kernel has the NFS client and server (uml_provides.txt), but
// nothing here to start them. So there are no rows exact in virtual time, and
// the disk's rows are of kinds. Only relatime: the atime option of the
// export's mount is the same one as in the other test, and the NFS client
// does not follow it.
//
// WHAT DCFS RUNS IN. dcfs is served by a thread of the test
// (dcfs/testonly/in_process_mount.h), as the daemon refuses NFS as a source
// for now. That is the same code as the daemon's (the protocol, the cache, the
// dirty rows); not the daemon's own start, signals and sync-point timer: a
// sync point is a request made after a step of the real-time clock, as in the
// other test.
//
// WHAT THE CLIENT'S CACHES DO AND DO NOT DO. The mount has actimeo=3600: the
// client trusts its cached attributes for an hour, so that a stat of a file it
// has just asked about costs no call, and what shows in a window is what dcfs
// made the client ask beyond that. (actimeo=0 would make the client ask the
// server at every stat, so that a count would not tell a walk that holds a
// descriptor from one that does not.) That the idle-day window does not age
// the cache: the client's expiry is in jiffies (fs/nfs/inode.c:
// nfs_attribute_cache_expired and nfs_attribute_timeout, Linux v6.12, v6.18
// and v7.3: time_in_range_open(jiffies, read_cache_jiffies, read_cache_jiffies
// + attrtimeo)), and `date -s` moves CLOCK_REALTIME only, as the other test's
// header says. That the run cannot reach the hour: it takes seconds of the
// guest's monotonic clock.
//
// WRITE DELEGATIONS. A write delegation answers a client's stat from the
// client's memory. nfsd grants one on an OPEN for writing of NFSv4.1 and later
// when it has the callback channel, the open owner is confirmed and no grace
// period is on (fs/nfsd/nfs4state.c:nfs4_open_delegation, Linux v6.12, v6.18
// and v7.3; the v4.0 refusal `op_share_access & NFS4_SHARE_ACCESS_WRITE &&
// !clp->cl_minorversion` is the same in all three). So on all three kernels
// this mount (v4.2) can be given one for a file dcfs opens for writing, and
// the windows after a write hold them until the client returns them (on a
// recall, an unlink or rename, or the close of a file whose delegation
// watermark is reached:
// fs/nfs/delegation.c:nfs4_inode_return_delegation_on_close). A delegation
// changes which calls a walk makes, and the table is of what is measured with
// them, not without. v6.18 and v7.3 can also grant the write-attrs-delegation
// (deleg_ts in nfs4_open_delegation); v6.12 cannot.
//
// WHAT NO TIMER DOES. nfsd's lease is set to 3600 s, its largest
// (fs/nfsd/nfsctl.c:write_leasetime accepts 10 to 3600), so that the client's
// renewal (a SEQUENCE every lease/3 of idleness) and the server's laundromat
// (fs/nfsd/nfs4state.c:nfs4_laundromat) come at the earliest an hour into the
// guest's life, which the run does not reach; the grace period stays 10 s: a
// longer one makes the first OPEN wait it
// (@fsgauntlet//test/qemu:guest/nfs_server.h). A call that comes by a timer
// shows as the operation it is (SEQUENCE, RENEW, DELEGRETURN) in a window with
// no row for it, and fails the test by its name; the check is not widened.
//
// A LONE SEQUENCE IS NOT COUNTED. The calls of the mount are what dcfs makes
// the client ask; a SEQUENCE sent by itself (the operation's own line of
// mountstats: the SEQUENCE inside a compound is the compound's) is the client
// keeping its session, not something dcfs asked for, and one comes from this
// test's own drop_caches: the server's slot shrinker (fs/nfsd/nfs4state.c:
// nfsd_slot_scan, in Linux v6.18 and v7.3; v6.12 has none) runs from
// drop_slab (mm/vmscan.c) and lowers the session's target of slots, which the
// client reads in the reply of its next call (fs/nfs/nfs4proc.c:
// nfs41_update_target_slotid); when the client releases its last slot while
// the highest slot it used is above the target, it sends a lone SEQUENCE to
// tell the server (fs/nfs/nfs4proc.c:nfs41_release_slot, which calls
// fs/nfs/nfs4state.c:nfs41_notify_server: "Use CHECK_LEASE to ping the server
// with a SEQUENCE"; the state manager sends it from nfs4_check_lease through
// nfs4_proc_sequence). Whether the client had a call in flight on a slot above
// the new target when its last call ended depends on how its calls overlapped,
// which no step of ours orders: the forget of a burst's files returns eighteen
// delegations, and three runs in thirty-three showed it, always there. The
// lease renewal (fs/nfs/nfs4renewd.c:nfs4_renew_state) is the other sender: at
// a lease of 3600 s it comes 2400 s after the last call, which a run does not
// reach (the test asserts the lease it set). A SEQUENCE is shown in the
// window's line, as `not-counted`.
//
// WHICH COUNTS ARE EXACT, by what could make one vary. A count of calls of
// one operation varies by: a retransmission (a timeout; mountstats' first
// field counts calls, not transmissions, so it does not); the client's
// splitting, merging and readahead of READ and WRITE (by page and request
// size, and by when writeback runs); a COMMIT that follows the writes; an
// attribute refresh that a cache expiry or a delegation recall makes; the
// server's cache (filecache) and the client's page cache, which decide whether
// a data call is made; and two requests in flight at once (nfsd has 8
// threads), which can reorder calls but not change their number. The walk is
// one thread, no data is read, and the cache does not expire: of GETATTR,
// ACCESS and LOOKUP (a name's lookup and the attributes asked in the same
// compound) the sources leave nothing that varies, so those rows are exact
// (OpIsExact). READDIR (the client's readahead of a directory), READ, WRITE,
// COMMIT, OPEN, CLOSE, SETATTR, REMOVE, RENAME, LAYOUT* and the rest are by
// kind.
//
// DELEGRETURN is exact: the client returns one delegation for each inode it
// evicts that holds one (fs/nfs/nfs4super.c:nfs4_evict_inode,
// nfs_inode_evict_delegation), and knfsd grants one on every OPEN of a file
// of this run, whatever its mode (fs/nfsd/nfs4state.c:nfs4_open_delegation:
// the callback channel up, a confirmed owner, no grace, and minor version 1
// or more for a write open; Linux v6.12.122, v6.18.68 and v7.3.9, which read
// alike). What can refuse a grant does not arise: delegation_blocked is true
// only once a delegation was recalled (NoRecallYet, which the test asks at its
// end), and a recall needs a second opener of
// the file (nfsd_break_deleg_cb, fi_had_conflict), while the export is
// touched by this one client only after nfsd starts; and num_delegations stays
// below max_delegations (set_max_delegations: free buffer pages >> 6, about a
// thousand in this guest, against fewer than sixty delegations). The count in
// a window is then the number of delegated inodes the window evicts, which the
// scenario orders (a forget drops every inode of the walked files).
//
// STATFS is exact: nfs_statfs asks the server on every statfs(2) of the mount
// and caches nothing (fs/nfs/super.c:nfs_statfs, Linux v6.18.68), so the count
// is the number of statfs and fstatvfs calls the window makes on the mount:
// dcfs's own, from its code, and the barrier's, which is a control.
//
// WHAT THE RATCHET DOES NOT GUARD (the other test's list, 1 to 8, applies in
// its qemu terms, and:)
//   9. The daemon's own windows: the crash, SIGTERM, the umount with a lost
//      RELEASE, the power cut, and a mapped file. They need the daemon's
//      process (its signals, its sync-point timer, its counters file), and the
//      daemon refuses NFS as a source.
//  10. Whether the server's disk spins up for a request the client makes: only
//      the export's own requests are counted, over its quiescence control;
//      nfsd's own state (its client records) is in memory.
//  11. Two clients, and a conflicting open on the server that recalls a
//      delegation. (nfs_recall_test asks for the recall of nfsd's own
//      pressure.)
//  12. NFSv3, NFSv4.0 and NFSv4.1 clients, and servers other than knfsd of
//      Linux 6.12, 6.18 and 7.3, the three kernels it runs on (7.3 has rows
//      of its own: the platform qemu-nfs-7_3 of the table, whose header says
//      why).
//  13. A server restart.

#include <bits/time.h>
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <sys/resource.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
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
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/nfsd_delegations.h"
#include "test/qemu/guest/spinup_actions.h"
#include "test/qemu/guest/spinup_disk.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {
namespace {

absl::Status DropEverythingButNfsd();

constexpr std::string_view kExport = "/export";  // in the image: the disk

// Every inode of the export by number: its path, and which are directories
// (the export's root too).
struct ExportTree {
  absl::btree_map<uint64_t, std::string> paths;
  absl::btree_set<uint64_t> directories;
};

absl::StatusOr<ExportTree> ExportInodes() {
  ExportTree tree;
  ASSIGN_OR_RETURN(struct stat root,
                   BackingFstatat(DirFd::kCwd, Outside(kExport), 0));
  tree.directories.insert(root.st_ino);
  std::vector<std::string> pending = {Outside(kExport)};
  while (!pending.empty()) {
    std::string dir = std::move(pending.back());
    pending.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(dir, "/", name);
      ASSIGN_OR_RETURN(struct stat st,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
      tree.paths[st.st_ino] = path;
      if (S_ISDIR(st.st_mode)) {
        tree.directories.insert(st.st_ino);
        pending.push_back(std::move(path));
      }
    }
  }
  return tree;
}

// The delegations nfsd lists, of the server in this guest's Debian root.
absl::StatusOr<std::vector<Delegation>> Delegations() {
  return ListDelegations(Outside("/proc/fs/nfsd/clients"));
}

using ::absl_testing::IsOk;

using Action = absl::FunctionRef<absl::Status()>;
using Ops = absl::btree_map<std::string, uint64_t>;

constexpr std::string_view kTable = "/test/data/spinup_ratchet.txt";
constexpr std::string_view kCacheDb = "/cache/dcfs.db";
constexpr std::string_view kLoneSequence = "SEQUENCE";
constexpr std::string_view kExportDevice = "/dev/dcfs-scsi/sdb";
// nfsd's longest lease (fs/nfsd/nfsctl.c:write_leasetime).
constexpr int kLongestLease = 3600;
// The client's attribute timeout, in seconds: an hour.
constexpr std::string_view kLongTimeout = "actimeo=3600";

// The calls of each operation of this mount's block of /proc/self/mountstats:
// the first number of each line of its per-op statistics.
absl::StatusOr<Ops> CallsByOperation() {
  ASSIGN_OR_RETURN(std::vector<std::string> block, MountBlock(Outside(kNfs)));
  Ops ops;
  bool per_op = false;
  for (const std::string &line : block) {
    std::string_view text = absl::StripAsciiWhitespace(line);
    if (absl::StartsWith(text, "per-op statistics")) {
      per_op = true;
      continue;
    }
    if (!per_op) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(text, ' ', absl::SkipEmpty());
    uint64_t calls = 0;
    if (words.size() < 2 || !words[0].ends_with(':') ||
        !absl::SimpleAtoi(words[1], &calls)) {
      continue;
    }
    ops[std::string(words[0].substr(0, words[0].size() - 1))] = calls;
  }
  return ops;
}

// What `after` has over `before`, by operation, those with any. A count that
// went down is an error (another mount took the block's place).
absl::StatusOr<Ops> OpsMinus(const Ops &after, const Ops &before) {
  Ops made;
  for (const auto &[op, calls] : after) {
    auto was = before.find(op);
    uint64_t base = was == before.end() ? 0 : was->second;
    if (calls < base) {
      return InternalErrorBuilder()
             << "the client's count of " << op << " went down";
    }
    if (calls > base) made[op] = calls - base;
  }
  // A call the control made and the window did not is a wrong control, as a
  // disk window below its control is (Observed::excess_ok).
  for (const auto &[op, calls] : before) {
    if (calls != 0 && !after.contains(op)) {
      return InternalErrorBuilder()
             << "the control has calls of " << op << " the window lacks";
    }
  }
  return made;
}

std::string Words(const Ops &ops) {
  std::vector<std::string> words;
  for (const auto &[op, calls] : ops) {
    words.push_back(absl::StrCat(op, "=", calls));
  }
  return absl::StrJoin(words, " ");
}

class Scenario {
 public:
  explicit Scenario(BackingDisk &disk) : disk_(disk) {}

  absl::Status Run();
  const std::vector<Observed> &Results() const { return results_; }
  // The client's mount is up and the mount of dcfs may be stopped before the
  // fixture takes the rest down. The user's pins go first: while they hold the
  // mount's files, the unmount is busy and the stop waits for a device that
  // does not go (a run that ends between the pin and the unpin).
  absl::Status Stop() {
    user_pins_.clear();
    if (mount_ == nullptr) return absl::OkStatus();
    absl::Status stopped = mount_->Stop();
    mount_.reset();
    return stopped;
  }

 private:
  absl::Status Window(std::string_view name, Kind kind, Action action,
                      bool barrier = true);
  static absl::Status SyncClient();
  absl::Status MeasureClientSync();
  absl::Status MeasureBarrier();
  absl::Status CheckColdReads();
  absl::Status StartMount();
  absl::Status Forget();
  static absl::Status ExplainLeft(const absl::Status &left);
  absl::Status CheckDelegations(const absl::btree_set<uint64_t> &held,
                                size_t undelegated);
  static absl::Status DropUntilStable();
  absl::Status PinFiles();
  static absl::StatusOr<std::vector<std::string>> RegularFiles(
      const std::string &root);
  static absl::Status WriteAndClose();
  std::string Name(std::string_view what) {
    return absl::StrFormat("w%02d-%s", ++number_, what);
  }
  static std::string Through(std::string_view name) {
    return absl::StrCat(Outside(kMnt), name);
  }

  BackingDisk &disk_;
  absl_nullable std::unique_ptr<InProcessMount> mount_;
  std::vector<Observed> results_;
  // The files of the mount the user holds open (O_PATH), so that the kernel
  // keeps their dcfs inodes while it reclaims the NFS client's.
  std::vector<FileDescriptor> user_pins_;
  // The process's open descriptors at the end of the last window.
  size_t last_descriptors_ = 0;
  // The process's descriptors with dcfs holding none on a written file.
  size_t descriptors_unwritten_ = 0;
  int number_ = 0;
  // The export's directories by inode number, read before the first window.
  absl::btree_set<uint64_t> directories_;
  // What a sync of the client costs when nothing is dirty, by operation.
  Ops sync_control_;
  // What the barrier (a statfs of the mount) costs the client.
  Ops barrier_control_;
};

// The client's dirty data and attributes sent to the server: the export's
// quiescence only sees what the server has.
absl::Status Scenario::SyncClient() {
  ASSIGN_OR_RETURN(FileDescriptor dir, BackingOpenat(DirFd::kCwd, Outside(kNfs),
                                                     O_RDONLY | O_DIRECTORY));
  return BackingSyncfs(dir);
}

// What a sync of the client of a clean mount asks of the server, twice: the
// two must agree, and every window that ends with a sync is counted over it.
absl::Status Scenario::MeasureClientSync() {
  // Twice, before the control: on Linux v7.3 the client asks for a directory
  // delegation on a GETATTR that revalidates a directory it has requested one
  // of, and the request is made by the call that checks the access to it
  // (fs/nfs/nfs4proc.c:_nfs4_proc_access, nfs_request_directory_delegation;
  // should_request_dir_deleg, _nfs4_proc_getattr, Linux v7.3.9). The sync opens
  // the root of the mount: the first one asks for the access, the second for
  // the delegation, and later ones are answered from it, so the control is of
  // a root that is delegated. v6.12 and v6.18 have no directory delegations.
  RETURN_IF_ERROR(SyncClient());
  RETURN_IF_ERROR(SyncClient());
  Ops measured[2];
  for (Ops &made : measured) {
    ASSIGN_OR_RETURN(Ops before, CallsByOperation());
    RETURN_IF_ERROR(SyncClient());
    ASSIGN_OR_RETURN(Ops after, CallsByOperation());
    ASSIGN_OR_RETURN(made, OpsMinus(after, before));
  }
  if (measured[0] != measured[1]) {
    return InternalErrorBuilder()
           << "a sync of a clean client asked " << Words(measured[0])
           << " and then " << Words(measured[1]);
  }
  sync_control_ = measured[0];
  absl::PrintF("SPINUP-CONTROL client sync of a clean mount: %s\n",
               Words(sync_control_).c_str());
  return absl::OkStatus();
}

// What the barrier of a window, a statfs of the dcfs mount, asks of the
// server, twice over a mount of its own (a cache of its own, stopped after):
// the two must agree, and every window that has a barrier is counted over it.
absl::Status Scenario::MeasureBarrier() {
  ASSIGN_OR_RETURN(mount_, InProcessMount::Start(Outside(kNfs), Outside(kMnt),
                                                 "/cache/barrier.db"));
  // The first request waits for the mount's own start, whose calls are not
  // the barrier's.
  RETURN_IF_ERROR(syscalls::statfs(Through("")).status());
  Ops measured[2];
  for (Ops &made : measured) {
    ASSIGN_OR_RETURN(Ops before, CallsByOperation());
    RETURN_IF_ERROR(syscalls::statfs(Through("")).status());
    ASSIGN_OR_RETURN(Ops after, CallsByOperation());
    ASSIGN_OR_RETURN(made, OpsMinus(after, before));
  }
  RETURN_IF_ERROR(Stop());
  if (measured[0] != measured[1]) {
    return InternalErrorBuilder()
           << "a statfs of the mount asked " << Words(measured[0])
           << " and then " << Words(measured[1]);
  }
  barrier_control_ = measured[0];
  absl::PrintF("SPINUP-CONTROL barrier statfs of the mount: %s\n",
               Words(barrier_control_).c_str());
  return absl::OkStatus();
}

// That this platform's counter sees reads at all: with every cache dropped, a
// stat through the client of an inode nobody has touched must show reads on
// the export's disk. A "0 reads" row means something only if it does.
absl::Status Scenario::CheckColdReads() {
  RETURN_IF_ERROR(disk_.Quiesce());
  RETURN_IF_ERROR(disk_.FlushBuffers());
  RETURN_IF_ERROR(DropEverythingButNfsd());
  ASSIGN_OR_RETURN(Seen before, disk_.Read());
  RETURN_IF_ERROR(BackingFstatat(DirFd::kCwd,
                                 absl::StrCat(Outside(kNfs), "/d1/f5"),
                                 AT_SYMLINK_NOFOLLOW)
                      .status());
  ASSIGN_OR_RETURN(Seen after, disk_.Read());
  uint64_t reads = Minus(after, before).reads;
  absl::PrintF("SPINUP-COLDREAD inode stat through the client reads %llu\n",
               reads);
  if (reads == 0) {
    return InternalErrorBuilder() << "the export's counters did not see a cold "
                                     "read: a window's 0 reads "
                                     "would mean nothing";
  }
  return absl::OkStatus();
}

absl::Status Scenario::Window(std::string_view name, Kind kind, Action action,
                              bool barrier) {
  // The client's dirty state is sent first, so that the start quiescence is
  // of the whole of what was done.
  RETURN_IF_ERROR(SyncClient());
  RETURN_IF_ERROR(disk_.StartQuiesce());
  RETURN_IF_ERROR(disk_.FlushBuffersAtStart());
  // With no dcfs mount the kernel's inodes and dentries go too.
  RETURN_IF_ERROR(mount_ == nullptr ? DropEverythingButNfsd()
                                    : DropCaches(false));
  ASSIGN_OR_RETURN(Seen before, disk_.Read());
  ASSIGN_OR_RETURN(Ops ops_before, CallsByOperation());
  RETURN_IF_ERROR(action());
  // The end of the work the last request left to do after its reply: a STATFS
  // is served after it.
  bool barred = barrier && mount_ != nullptr;
  if (barred) RETURN_IF_ERROR(syscalls::statfs(Through("")).status());
  // And the daemon's own work after the last request (a sync point goes on
  // between requests): the serving thread's event.
  if (mount_ != nullptr) mount_->AwaitIdle();
  RETURN_IF_ERROR(SyncClient());
  RETURN_IF_ERROR(disk_.Quiesce());
  ASSIGN_OR_RETURN(Seen after, disk_.Read());
  RETURN_IF_ERROR(disk_.CheckClean());
  ASSIGN_OR_RETURN(Ops ops_after, CallsByOperation());
  ASSIGN_OR_RETURN(Ops ops, OpsMinus(ops_after, ops_before));
  // Over the control: what a sync of a clean client asks.
  ASSIGN_OR_RETURN(ops, OpsMinus(ops, sync_control_));
  if (barred) {
    ASSIGN_OR_RETURN(ops, OpsMinus(ops, barrier_control_));
  }
  // The lone SEQUENCEs are the client's own (the header says whose): shown,
  // not counted.
  std::string costs;
  if (auto lone = ops.find(kLoneSequence); lone != ops.end()) {
    costs = absl::StrCat(" not-counted:SEQUENCE=", lone->second);
    ops.erase(lone);
  }
  ASSIGN_OR_RETURN(std::vector<std::string> descriptors,
                   ListDirectory("/proc/self/fd"));
  absl::PrintF("SPINUP-FDS %s %zu\n", std::string(name).c_str(),
               descriptors.size());
  {
    ASSIGN_OR_RETURN(struct timespec boot,
                     syscalls::clock_gettime(CLOCK_BOOTTIME));
    absl::PrintF("SPINUP-BOOT %s %d\n", std::string(name).c_str(),
                 static_cast<int64_t>(boot.tv_sec));
  }
  last_descriptors_ = descriptors.size();
  Observed window =
      disk_.Count(Name(name), kind, End::kSync, Minus(after, before), costs);
  window.nfs_ops = std::move(ops);
  results_.push_back(std::move(window));
  return absl::OkStatus();
}

absl::Status Scenario::StartMount() {
  ASSIGN_OR_RETURN(mount_, InProcessMount::Start(Outside(kNfs), Outside(kMnt),
                                                 std::string(kCacheDb)));
  return absl::OkStatus();
}

constexpr std::string_view kNfsd = "nfsd";
constexpr std::string_view kNfsdClientShrinker = "nfsd-client-";

// Every shrinker but nfsd's. nfsd-client's count queues the client-recall work
// (fs/nfsd/nfs4state.c:nfsd4_state_shrinker_count), which returns the
// delegations at a time the test does not choose. The others of nfsd's
// (nfsd-DRC-slot from Linux 6.18, nfsd-filecache and nfsd-reply from 7.3) are
// the server's too: a scan of nfsd-DRC-slot lowers a session's target slots,
// which the client sees in a reply, and measured, it frees one slot for each
// pass, 66 passes in the first drop of a run. Left out, so that no pass of the
// test changes what the client sees.
absl::Status DropEverythingButNfsd() {
  return DropAllBut(kNfsd, kNfsdClientShrinker);
}

// The postcondition of a drop, read from nfsd and not inferred from the end of
// the loop: nfsd lists a delegation of exactly the files in `held` (by the
// export's inode number: dcfs's own descriptors, and the NFS mount's device),
// whatever its access, but for `undelegated` of them, and of no other. The
// mismatch names what the list says.
absl::Status Scenario::CheckDelegations(const absl::btree_set<uint64_t> &held,
                                        size_t undelegated) {
  ASSIGN_OR_RETURN(std::vector<Delegation> delegations, Delegations());
  absl::btree_set<uint64_t> listed;
  std::vector<std::string> extra;
  for (const Delegation &d : delegations) {
    // A directory's delegation is the client's own (Linux 7.3 has them: d0's
    // stayed listed after a drop with a file below it held): not a file dcfs
    // holds, and not judged here.
    if (directories_.contains(d.inode)) continue;
    listed.insert(d.inode);
    if (!held.contains(d.inode)) {
      extra.push_back(absl::StrCat(d.access, " ", d.inode, " ", d.name));
    }
  }
  size_t missing = 0;
  for (uint64_t inode : held) missing += listed.contains(inode) ? 0 : 1;
  if (!extra.empty() || missing != undelegated) {
    return InternalErrorBuilder()
           << "after the drop nfsd lists " << extra.size()
           << " delegations that dcfs does not hold, and does not list "
           << missing << " files it holds, where " << undelegated
           << " are expected: " << absl::StrJoin(extra, ", ");
  }
  return absl::OkStatus();
}

// How the kernel lets go of every dcfs inode (FORGET) and of its own inodes,
// dentries and page cache: drops until a pass frees nothing, the end of dcfs's
// forget by an event of its serving thread (AwaitNoLookups, AwaitIdle), then
// drops until a pass frees nothing again. Why each step is enough, and why the
// plain forget windows cannot show dcfs's hold while the reclaim-pinned pair
// can: test/qemu/README.md, "The spin-up ratchet over NFS: how a forget ends".
// What the forget is for is checked directly, by the process's descriptors, as
// idle_test does.
absl::Status Scenario::Forget() {
  RETURN_IF_ERROR(DropUntilStable());
  mount_->AwaitNoLookups();
  mount_->AwaitIdle();
  RETURN_IF_ERROR(DropUntilStable());
  // The state the forget is for, checked and not inferred from the loop's
  // end: dcfs holds no descriptor on any file (idle_test's check, by the
  // process's descriptors), so no NFS inode of a file it wrote is pinned by
  // it. (/proc/slabinfo is not in the guests' kernels, so the client's own
  // count of inodes cannot be read.)
  ASSIGN_OR_RETURN(std::vector<std::string> descriptors,
                   ListDirectory("/proc/self/fd"));
  if (descriptors.size() != descriptors_unwritten_) {
    return InternalErrorBuilder()
           << "after the forget the process holds " << descriptors.size()
           << " descriptors, " << descriptors_unwritten_
           << " with no file written";
  }
  absl::Status left = CheckDelegations(/*held=*/{}, /*undelegated=*/0);
  return left.ok() ? left : ExplainLeft(left);
}

// A forget left delegations (the test is red either way): why. A client inode
// that is dirty is on no LRU (fs/inode.c:__inode_add_lru), so no drop reaches
// it, and a sync of the client's mount cleans it; one that something holds is
// kept by the hold. So the list is shown, the client synced, everything but
// nfsd's dropped again, and the list read again: gone is "dirty", still there
// is "held". Not done by a run that is green.
absl::Status Scenario::ExplainLeft(const absl::Status &left) {
  ASSIGN_OR_RETURN(std::vector<Delegation> before, Delegations());
  ASSIGN_OR_RETURN(ExportTree tree, ExportInodes());
  for (const Delegation &d : before) {
    auto found = tree.paths.find(d.inode);
    absl::PrintF("SPINUP-LEFT %s %d %s\n", d.access, d.inode,
                 found == tree.paths.end() ? d.name : found->second);
  }
  RETURN_IF_ERROR(SyncClient());
  RETURN_IF_ERROR(DropUntilStable());
  ASSIGN_OR_RETURN(std::vector<Delegation> after, Delegations());
  return InternalErrorBuilder()
         << left << "; after a sync of the client and one more drop "
         << (after.empty() ? "they are gone: the inodes were dirty, which no "
                             "drop reaches"
                           : "they are still listed: something holds them");
}

// Step 3 of Forget, alone: the kernel reclaims every inode and dentry that
// nothing holds. What it cannot reclaim stays, and is the same on every run.
absl::Status Scenario::DropUntilStable() { return DropEverythingButNfsd(); }

absl::StatusOr<std::vector<std::string>> Scenario::RegularFiles(
    const std::string &root) {
  std::vector<std::string> files;
  std::vector<std::string> directories = {root};
  while (!directories.empty()) {
    std::string dir = std::move(directories.back());
    directories.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(dir, "/", name);
      ASSIGN_OR_RETURN(struct stat st,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
      if (S_ISDIR(st.st_mode)) {
        directories.push_back(std::move(path));
      } else if (S_ISREG(st.st_mode)) {
        files.push_back(std::move(path));
      }
    }
  }
  return files;
}

// The user holds every regular file of the mount open (O_PATH: no open of
// the file, so no RELEASE and no request to dcfs), which keeps the kernel's
// inode of each, and so dcfs's lookup of it: a reclaim then frees the NFS
// client's inodes that nothing else holds, and leaves the FUSE ones, so that
// the NFS inode of a file dcfs holds (HoldUntilForget) is the one thing in
// question, with no FORGET to say when dcfs lets go.
absl::Status Scenario::PinFiles() {
  ASSIGN_OR_RETURN(std::vector<std::string> files, RegularFiles(Through("")));
  for (const std::string &path : files) {
    ASSIGN_OR_RETURN(FileDescriptor pin,
                     BackingOpenat(DirFd::kCwd, path, O_PATH | O_CLOEXEC));
    user_pins_.push_back(std::move(pin));
  }
  return absl::OkStatus();
}

// Files written and closed, as rsync and most editors write one: a temporary
// file, renamed after its close.
absl::Status Scenario::WriteAndClose() {
  std::string content(kFileBytes, 'v');
  for (int file = 0; file < kSmallBurstFiles; ++file) {
    std::string name = Through(absl::StrCat("/d1/v", file));
    std::string temporary = absl::StrCat(name, ".tmp");
    RETURN_IF_ERROR(WriteFile(temporary, content));
    RETURN_IF_ERROR(
        BackingRenameat2(DirFd::kCwd, temporary, DirFd::kCwd, name, 0));
  }
  return absl::OkStatus();
}

absl::Status Scenario::Run() {
  RETURN_IF_ERROR(SayClocks("start"));
  // Before any window: a walk of the export reads its directories.
  ASSIGN_OR_RETURN(ExportTree tree, ExportInodes());
  directories_ = std::move(tree.directories);
  RETURN_IF_ERROR(MeasureClientSync());
  RETURN_IF_ERROR(MeasureBarrier());
  RETURN_IF_ERROR(CheckColdReads());

  constexpr Kind kAsleep = Kind::kAsleep;
  constexpr Kind kAwake = Kind::kAwake;
  auto forget = [&](std::string_view what) {
    return Window(what, kAsleep, [this] { return Forget(); }, false);
  };
  auto walk = [&](std::string_view what) {
    return Window(what, kAsleep, [] { return Walk(Through("")); });
  };
  auto burst = [&](std::string_view what, std::string_view prefix, int files) {
    return Window(what, kAwake,
                  [&] { return Burst(Through(""), prefix, files); });
  };
  auto idle_a_day = [&](std::string_view what) {
    return Window(what, kAsleep, [] { return StepClock(); });
  };

  // A fresh cache over a populated tree; the first walk is the one spin-up
  // per directory that is the product's design (an awake window).
  RETURN_IF_ERROR(
      Window("mount-fresh", kAsleep, [this] { return StartMount(); }));
  descriptors_unwritten_ = last_descriptors_;
  RETURN_IF_ERROR(
      Window("first-walk", kAwake, [] { return Walk(Through("")); }));
  RETURN_IF_ERROR(forget("forget"));
  RETURN_IF_ERROR(walk("walk"));
  // The user's writes, and the metadata walks that follow them: dcfs holds
  // what it wrote until the kernel forgets it, which is what costs the client
  // calls that these windows count.
  size_t before_burst = last_descriptors_;
  RETURN_IF_ERROR(burst("burst", "b", kBurstFiles));
  // The written files are held (HoldUntilForget): without descriptors held
  // here the windows below would not measure the hold at all (the guest's
  // descriptor limit decides, see SetUp).
  if (last_descriptors_ <= before_burst) {
    return InternalErrorBuilder()
           << "dcfs holds no descriptor on a written file: " << before_burst
           << " open descriptors before the burst, " << last_descriptors_
           << " after";
  }
  RETURN_IF_ERROR(walk("walk-after-burst"));
  // The kernel reclaims the NFS client's inodes while the user still holds the
  // files of the mount: dcfs's hold of each written file is what keeps its NFS
  // inode, and the walk after shows what its loss costs.
  RETURN_IF_ERROR(Window("pin-files", kAwake, [this] { return PinFiles(); }));
  RETURN_IF_ERROR(Window(
      "reclaim-pinned", kAsleep,
      [this]() -> absl::Status {
        RETURN_IF_ERROR(DropUntilStable());
        ASSIGN_OR_RETURN(absl::btree_set<uint64_t> held,
                         RegularFilesHeld(Outside(kNfs)));
        // dcfs holds each by a descriptor that only writes. Of the files of
        // the burst it also opens one of each group to read, to set its xattr.
        ASSIGN_OR_RETURN(bool delegated, NfsdDelegatesAWriteOnlyOpen());
        constexpr size_t kAlsoRead = kBurstFiles / kGroup;
        return CheckDelegations(held, delegated ? 0 : held.size() - kAlsoRead);
      },
      false));
  RETURN_IF_ERROR(walk("walk-after-reclaim"));
  RETURN_IF_ERROR(Window("unpin", kAsleep, [this]() -> absl::Status {
    user_pins_.clear();
    return absl::OkStatus();
  }));
  RETURN_IF_ERROR(forget("forget-after-burst"));
  RETURN_IF_ERROR(walk("walk-after-forget"));
  // Files written and closed, then dcfs's sync point, then the same.
  RETURN_IF_ERROR(
      Window("write-and-close", kAwake, [] { return WriteAndClose(); }));
  RETURN_IF_ERROR(Window("sync-point", kAwake, []() -> absl::Status {
    RETURN_IF_ERROR(StepClock());
    return BackingFstatat(DirFd::kCwd, Through(""), 0).status();
  }));
  // A walk before the forget: what a walk costs after the sync point is its
  // own, not the forget's.
  RETURN_IF_ERROR(walk("walk-after-sync-point"));
  RETURN_IF_ERROR(forget("forget-after-write"));
  RETURN_IF_ERROR(walk("walk-after-write"));
  // A day with no action, then the first request.
  RETURN_IF_ERROR(idle_a_day("idle-a-day"));
  RETURN_IF_ERROR(forget("forget-after-day"));
  RETURN_IF_ERROR(walk("walk-after-day"));
  // A stop and a start of dcfs over the same cache.
  RETURN_IF_ERROR(Window("stop", kAsleep, [this] { return Stop(); }));
  RETURN_IF_ERROR(Window("start", kAsleep, [this] { return StartMount(); }));
  RETURN_IF_ERROR(walk("walk-after-start"));
  return SayClocks("end");
}

class SpinupRatchetNfsTest : public DcfsCthon04Test {
 protected:
  void SetUp() override {
    // dcfs holds a descriptor on each written file only if the soft
    // descriptor limit is past 16384 (DirCacheFS::DefaultMaxHeldFds); a
    // guest's default is 1024, which holds none, and the windows would then
    // not measure the hold.
    constexpr rlim_t kManyFiles = 65536;
    ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, {.rlim_cur = kManyFiles,
                                                    .rlim_max = kManyFiles}),
                IsOk());
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(Mkdir(Outside(kExport)), IsOk());
    disk_ = std::make_unique<BackingDisk>(
        "ext4", "relatime", std::string(kExportDevice), Outside(kExport));
    ASSERT_THAT(disk_->Open(), IsOk());
    ASSERT_THAT(disk_->Mount(), IsOk());
    ASSERT_THAT(Populate(Outside(kExport)), IsOk());
    // The controls include an unmount of the export, which nfsd, once it
    // serves it, would refuse: measured first.
    ASSERT_THAT(disk_->MeasureControls(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4, kLongestLease), IsOk());
    ASSERT_THAT(NoteRecalls(), IsOk());
    // That the server took the lease: the client renews at a third of it.
    ASSERT_OK_AND_ASSIGN(
        std::string lease,
        ReadFileToString(Outside("/proc/fs/nfsd/nfsv4leasetime")));
    EXPECT_EQ(absl::StripAsciiWhitespace(lease), absl::StrCat(kLongestLease));
    absl::PrintF("SPINUP-LEASE nfsv4leasetime %s", lease.c_str());
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,no_root_squash",
                          absl::StrCat("127.0.0.1:", kExport)}),
                IsOk());
    ASSERT_THAT(
        InDebian(Command("/bin/mount",
                         NfsMountArgs(NfsClientVersion::kV42, "127.0.0.1:/",
                                      kNfs, kLongTimeout))),
        IsOk());
    client_mounted_ = true;
  }

  void TearDown() override {
    if (client_mounted_) {
      EXPECT_THAT(InDebian({"/bin/umount", std::string(kNfs)}), IsOk());
    }
    EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-ua"}), IsOk());
    DcfsCthon04Test::TearDown();
    // nfsd is stopped: the export is the test's alone to unmount.
    if (disk_ != nullptr && disk_->Mounted()) {
      EXPECT_THAT(disk_->Unmount(), IsOk());
    }
  }

  absl_nullable std::unique_ptr<BackingDisk> disk_;
  bool client_mounted_ = false;
};

// The rows of the table this kernel is judged by: Linux 7.3's server grants
// every write delegation with timestamps and its client holds directory
// delegations, so the windows of a forget differ (the table's header). Before
// Linux 6.17 the server delegates none of the files dcfs writes.
absl::StatusOr<std::string> PlatformOfKernel() {
  ASSIGN_OR_RETURN(std::string release,
                   ReadFileToString("/proc/sys/kernel/osrelease"));
  int major = 0;
  if (!absl::SimpleAtoi(release.substr(0, release.find('.')), &major)) {
    return InternalErrorBuilder() << "unreadable kernel release: " << release;
  }
  ASSIGN_OR_RETURN(bool delegated, NfsdDelegatesAWriteOnlyOpen());
  if (!delegated) return "qemu-nfs-6_12";
  constexpr int kTimestampsFrom = 7;
  return major >= kTimestampsFrom ? "qemu-nfs-7_3" : "qemu-nfs";
}

TEST_F(SpinupRatchetNfsTest, EveryAsleepWindowIsAsTheTableSays) {
  Scenario scenario(*disk_);
  absl::Status ran = scenario.Run();
  // Said before the stop, so that no wait of the stop hides why the run ended.
  EXPECT_THAT(ran, IsOk());
  EXPECT_THAT(scenario.Stop(), IsOk());
  ASSERT_THAT(ran, IsOk());
  ASSERT_THAT(NoRecallYet(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(kTable));
  ASSERT_OK_AND_ASSIGN(Table table, ParseTable(text));
  ASSERT_OK_AND_ASSIGN(std::string platform, PlatformOfKernel());
  std::vector<std::string> problems =
      Judge(platform, "ext4", "relatime", scenario.Results(), table);
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
