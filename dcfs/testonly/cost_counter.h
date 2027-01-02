// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_COST_COUNTER_H_
#define DCFS_TESTONLY_COST_COUNTER_H_

// The cost counters of the testonly observer (dcfs/protocol_events.h; step
// 26.4b): SQLite statement steps and transactions (from the cache
// database's Connection), FUSE requests by opcode (the invariant checks'
// request frames) and backing calls (their hooks). They replace the
// counting of sqlite.cc's VLOG(2) lines: no formatting, no log, no
// verbosity to raise.
//
// The forged-request harness reads them directly (counts()); the testonly
// checking daemon writes them, at each request's reply and at its end (the
// work after the reply, and ended.<OP>), to $DCFS_COUNTERS_FILE when that
// is set, or to a file of its own in $DCFS_COUNTERS_DIR
// (dcfs/testonly/checking_observers.cc), for the guest scripts:
// guest/syscall_traces_test.cc's statement budgets and
// guest/request_counts_test.cc's requests. A request is in the file by its
// reply, not by its end: a request ends after its reply, and a daemon killed
// right after replying (a test's SIGKILL) would lose the whole request.
//
// Two kinds of line let a guest wait on the daemon instead of guessing it
// idle: "ended.<OP> <n>", the requests of an opcode whose CheckRequestEnd
// has run (request.<OP> counts them at their begin), and "lookup_nodes <n>",
// the inodes the daemon holds a kernel lookup for (Bookkeeping::
// LookupEntries: an entry leaves lookups_ with its last lookup); and
// "root_lookups <n>", the mount root's (nodeid 1) own count there, 0 when it
// has none: the kernel never forgets the root while mounted, so a LOOKUP of
// ".." that reached it leaves one that no FORGET ends before the unmount.
// "ok.<OP> <n>" counts the replies of an opcode that carried no error: the
// kernel sends one RELEASE per OK OPEN or CREATE, so a wait can compare.
// The counts are the bookkeeping's at the moment of the write: read live within
// a request (its reply is written after the handler made its lookups) and as
// the last end left it between requests. An end always writes: it changed
// ended.<OP>.
//
// The invariant checker's own statements (InvariantChecker::kSqlMarker) are
// left out: what is counted is what the daemon itself costs.
//
// Not thread-safe, as dcfs serves one request at a time, but for what a
// connection tells it: several connections of a database may do so at once.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

// The start time, in clock ticks since boot, of the process whose
// /proc/<pid>/stat is `stat` (its field 22: an attribute of the process, which
// a pid that comes round again does not share); nullopt if `stat` is not one.
std::optional<int64_t> ProcessStartTicks(std::string_view stat);

// The file a daemon with this pid, started at `start_ticks`
// (ProcessStartTicks), writes its counts to in `directory`: a pid that comes
// round again in a long guest is another daemon and must not wipe the counts
// of the earlier one.
std::string CountersFileIn(std::string_view directory, int pid,
                           int64_t start_ticks);

// The directory `directory` names, in the root of this process, or, when it
// is not there but `init_root` + `directory` is, that: an xfstests guest
// (test/qemu/guest/dcfs_xfstests_main.cc) runs in a chroot and mounts a tmpfs
// on the /tmp that guest/init bound the counters directory into, which hides
// it, and init's root (/proc/1/root, as CheckingObservers passes) still shows
// it. The text of guest/init and the variable stay as they were: the exact I/O
// of the other guests moves with init's layout.
std::string CountersDirectory(std::string_view directory,
                              std::string_view init_root);

class CostCounter final : public ProtocolEvents {
 public:
  struct Counts {
    int64_t steps = 0;                 // SQLite statement steps
    int64_t transactions = 0;          // outermost transactions begun
    int64_t durable_transactions = 0;  // ... of them committed with a WAL fsync
    // ProtocolEvents::BackingCall hooks, but a pinned subvolume root's
    // calls (kPinnedRootCall), which read no disk.
    int64_t backing_calls = 0;
    int64_t cache_durable_points = 0;  // ProtocolEvents::CacheMadeDurable hooks
    // ProtocolEvents::DeadConnectionsGone hooks
    int64_t dead_connections_gone = 0;
    absl::btree_map<std::string, int64_t> requests;  // FUSE requests, by opcode
    // ... of them, the ones whose CheckRequestEnd has run, by opcode: a
    // request is counted in `requests` at its begin and here after its work.
    absl::btree_map<std::string, int64_t> ended;
    // ... of them, the ones whose reply carried no error, by opcode (a request
    // that never replies, FORGET, is never one).
    absl::btree_map<std::string, int64_t> ok;
  };

  // When it writes. kEveryRequest (a file a test named, read by guest
  // scripts while the daemon runs): at each request's reply and its end, and
  // at the begin of one that finds no work left.
  // kDurablePoints (the daemon's own file in $DCFS_COUNTERS_DIR, which only
  // cost_report reads at the end of the guest): never per request, a report; a
  // killed daemon leaves the counts of its last durable point. Both write at
  // startup, CacheMadeDurable, CheckDestroyed.
  enum class Publishing { kEveryRequest, kDurablePoints };

  // `dir` (not owned; none to write nowhere) and `name`: the counts are
  // lines "<name> <value>" in `name` in `dir`. Each write is a whole new file
  // ("<name>.tmp") renamed over `name`: a read(2) is not atomic against a
  // concurrent pwrite, so a reader sees one complete Text() (or none yet), and
  // one that keeps `name` open keeps the file it opened.
  explicit CostCounter(
      absl::optional_ref<const FileDescriptor> dir = std::nullopt,
      std::string_view name = "",
      Publishing publishing = Publishing::kEveryRequest)
      : dir_(dir),
        name_(name),
        temp_name_(absl::StrCat(name, ".tmp")),
        publishing_(publishing) {}

  // Owning overload: closes `dir` when the CostCounter is destroyed.
  CostCounter(FileDescriptor &&dir, std::string_view name,
              Publishing publishing = Publishing::kEveryRequest)
      : owned_dir_(std::move(dir)),
        name_(name),
        temp_name_(absl::StrCat(name, ".tmp")),
        publishing_(publishing) {}

  // Writes the counts now: a new file in the directory, renamed over `name`.
  // Not OK if the file cannot be published (nothing is then left behind); OK
  // when there is no directory. The daemon calls it once at startup, so that
  // a bad $DCFS_COUNTERS_FILE stops it there and an earlier run's file is
  // replaced; Write() calls it after that, ignoring the status.
  absl::Status Publish() const;

  void SqliteStep(std::string_view sql) override;
  void SqliteTransaction(bool durable) override;
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation site) override;
  // Written then too: the periodic sync point's durable point comes after
  // its request's end (DirCacheFS::RunDueSyncPoint), and the next request's
  // reply would otherwise go out before its count is written.
  void CacheMadeDurable(Context &ctx) override;
  // Written then too: the dead connections' going is seen between
  // requests, at the session loop's end check after a reply
  // (DirCacheFS::CheckDeadConnections), which a guest waits for by this
  // count ("dead_connections_gone <n>").
  void DeadConnectionsGone(Context &ctx) override;
  // "work_left <0 or 1>": 1 from a request's begin until the work that follows
  // it is done, a whole sync point too, which goes on between requests
  // (testutil barrier waits for the 0, and waithandles, which must not take
  // the counts of before an OPEN that the program has its reply to).
  void DaemonWorked(Context &ctx, bool work_left) override;
  // DESTROY is no request: its backing calls (the reconciliation of the
  // written files) are written when it ends, for guest/destroy_test.cc. That is
  // here, not at Destroyed, which comes before DirCacheFS::Destroy returns:
  // its lookups are emptied by now, and lookup_nodes must say so.
  void CheckDestroyed(Context &ctx, const Bookkeeping &fs) override;
  // The reply was sent: the request's counts are written now, not at its end,
  // which comes after the reply (a test that kills the daemon right after it
  // replied would lose the request).
  void Replied(Context &ctx, int errnum) override;
  void CheckRequestBegin(Context &ctx, const Bookkeeping &fs,
                         const ProtocolRequest &request) override;
  void CheckRequestEnd(Context &ctx, const Bookkeeping &fs,
                       const ProtocolRequest &request) override;
  // Startup's end: the counts are written then too, so that the first
  // request's are not mixed with the start's.
  void CheckRunStarted(Context &ctx) override;

  Counts counts() const;
  void Reset();
  // The counts as the lines written to the file.
  std::string Text() const;

 private:
  absl::optional_ref<const FileDescriptor> Dir() const {
    if (owned_dir_.has_value()) return *owned_dir_;
    return dir_;
  }
  void Write() const;
  // The inodes with a kernel lookup now (see the top of this file).
  int64_t LookupNodes() const;
  // The root's (nodeid 1) lookup count now, 0 when it has no entry.
  int64_t RootLookups() const;

  std::optional<FileDescriptor> owned_dir_;
  absl::optional_ref<const FileDescriptor> dir_;
  std::string name_;
  std::string temp_name_;
  Publishing publishing_;
  // But for the counts of the statements, which are the three below.
  Counts counts_;
  std::atomic<int64_t> steps_ = 0;
  std::atomic<int64_t> transactions_ = 0;
  std::atomic<int64_t> durable_transactions_ = 0;
  // The bookkeeping of the request in progress (between CheckRequestBegin
  // and CheckRequestEnd; null otherwise), and the count its last end saw.
  const Bookkeeping *in_request_ = nullptr;
  // Its opcode, for the reply (Replied has only the errno).
  std::string op_in_request_;
  int64_t lookup_nodes_ = 0;
  int64_t root_lookups_ = 0;
  bool work_left_ = false;
};

// The cost counter for the counters file `path` (empty: none, a counter that
// writes nowhere). The file is replaced whole in its directory, which the
// returned counter owns and closes when destroyed. One a test named
// ($DCFS_COUNTERS_FILE, `named`) it needs, so a failure to open its directory
// or to make the file aborts; one picked from the guest's directory is the
// cost report's, which a daemon in another root (nfs_test's chroot has no
// /tmp/cost-counters) has no way to reach, and a full guest /tmp cannot take:
// that daemon runs with a counter that writes nowhere, and holds nothing open.
std::unique_ptr<CostCounter> MakeCostCounter(const std::string &path,
                                             bool named);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_COST_COUNTER_H_
