// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DirCacheFSTest, the fixture of the tests of DirCacheFS, and what more than
// one file of them uses.
//
// DirCacheFS is driven through forged FUSE requests, for interleavings that
// only coroutines can produce in the daemon itself.
//
// The requests, hand-built messages (no kernel and no mount), go through
// the daemon's own SessionLoop and FuseDispatch, so each op runs exactly
// as it does in the daemon, against a real backing directory.
//
// Interleaving: today dcfs serves one request at a time, but under the
// planned coroutines every backing syscall is a suspension point at which
// other requests run (docs/design.md, "Concurrency, today and with
// coroutines"). The tests link with -Wl,--wrap=open_by_handle_at
// (dcfs/BUILD.bazel, DIR_CACHE_FS_TEST_WRAPS; what the wrappers do is in
// dcfs/testonly/fs_faults.h), the syscall behind every OpenNode: a test arms a
// hook, and the next open_by_handle_at call runs it first, before the real
// syscall. It wraps syncfs the same way, so that a test can run requests
// while a sync point (SyncBacking) waits on its syncfs, and
// name_to_handle_at, which a probe (ProbeObject) calls after it has opened
// the name it probes: a hook there runs after a resolve read its answer
// and before it is recorded (or acted on). A hook
// can process a whole second request, or begin a mutation and leave it in
// flight, while the request under test is "suspended" there. The rule that
// transactions never span a syscall is what makes this safe: the hook never
// runs inside one. No production code knows about any of this.
//
// Trace validation (formal/README.md): a test that calls StartTrace() has
// its protocol events recorded (dcfs/testonly/trace_recorder.h) to stdout,
// which is the guest's serial log; //dcfs:dir_cache_fs_trace_test runs
// those tests and checks every trace against the models
// (formal/Trace.tla, and RevalTrace.tla and LifetimeTrace.tla for files and
// nodeids). The interleavings the hooks make are the reason to: they are the
// ones the model checks and today's single thread never produces.

#ifndef DCFS_TESTONLY_DIR_CACHE_FS_TEST_FIXTURE_H_
#define DCFS_TESTONLY_DIR_CACHE_FS_TEST_FIXTURE_H_

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/btrfs_tree.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/globals.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/notification.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_status.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_request.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/silly_renames.h"
#include "dcfs/subvolume.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/capabilities.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/mount_stats_text.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/trace_recorder.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {

// The unique mount id the tests' starts pass as SOURCE's (SourceMountId),
// one instance of the backing filesystem, unless a test says otherwise.
inline constexpr uint64_t kMountId = 1;

// The modes of what the harness makes, unless a test says otherwise.
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0644;
inline constexpr mode_t kTmpfileMode = 0640;

// Read and write for all, no execute.
inline constexpr mode_t kRw = 0666;

// The last schema whose caches this build does not keep.
inline constexpr int kTooOld = OldestKept(kSchemaVersion, kSchemaSteps) - 1;

// Matches a LookupResult of `kind`.
inline auto IsLookup(LookupResult::Kind kind) {
  return ::testing::Field("kind", &LookupResult::kind, kind);
}

int ErrnoOf(const absl::Status &status);

template <typename T>
void AppendBytes(std::string &out, const T &value) {
  out.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

// Reads `value` from `bytes`, which hold it from `at` on.
template <typename T>
void ReadBytes(std::string_view bytes, T &value, size_t at = 0) {
  value = Load<T>(std::span(bytes).subspan(at));
}

void WriteFile(const std::string &path, std::string_view contents = "");

std::string ReadWholeFile(const std::string &path);

// A write the kernel would make through a passthrough fd, which dcfs never
// sees.
void AppendToFile(const std::string &path, std::string_view data);

uint64_t InoOf(const std::string &path);

// A reply as the kernel would receive it.
struct Reply {
  int error = 0;  // fuse_out_header.error: 0 or a negative errno.
  std::string payload = {};
};

// A period no test lasts (DirCacheFSTest).
inline constexpr int64_t kNoPeriodHours = 24;

inline constexpr absl::Duration kNoPeriodInATest = absl::Hours(kNoPeriodHours);

// Runs `run` at the end of the next lookup (ProtocolEvents::LookupEnd), in
// its request, before the request's end, once.
class AtLookupEnd final : public ProtocolEvents {
 public:
  explicit AtLookupEnd(absl::AnyInvocable<void()> run) : run_(std::move(run)) {}
  void LookupEnd(Context & /*ctx*/, const absl::Status & /*status*/) override;

 private:
  absl::AnyInvocable<void()> run_;
};

// The rest of `point`, beside the earlier one `unproved`, if one waits for its
// proof. One that tries what fails again and again never ends.
absl::Status EndPoint(Context &ctx, SyncPoint &point,
                      const SyncPoint *absl_nullable unproved = nullptr);

// A whole sync point of every row there is, whatever its age; one that waits
// for a change to prove it goes on as if one had.
absl::Status SyncDirty(Context &ctx);

// Everything dirty synced and its rows gone: a program's sync, which leaves
// the rows of written files, then a whole sync point.
absl::Status SyncWhole(Context &ctx);

// Runs `hook` once, as a sync point is about to fsync `id`: what other
// requests may do during it under coroutines. (Only of a SyncPoint of the
// test's own if it sends a request: one's end steps the daemon's own point,
// which the loop never does inside a step.)
class DuringSyncOf : public ProtocolEvents {
 public:
  DuringSyncOf(InodeId id, absl::AnyInvocable<void()> hook)
      : id_(id), hook_(std::move(hook)) {}
  void ObjectSyncing(Context & /*ctx*/, Ino id) override;

 private:
  InodeId id_;
  absl::AnyInvocable<void()> hook_;
};

// While alive, the `at`-th run (from 1) of a statement that reads or changes
// rows fails at its first step, as one that cannot read its file does. (One
// that ends a transaction fails by ending it otherwise: FailedRestoreTest.) If
// `only` is given, of those statements alone.
class FailsAStatement {
 public:
  FailsAStatement(sqlite3::Connection &db, int64_t at,
                  std::vector<std::string_view> only = {})
      : db_(db), left_(at), only_(std::move(only)) {
    sqlite3_progress_handler(
        db_.Get(), 1,
        [](void *absl_nonnull self) {
          return static_cast<FailsAStatement *>(self)->FailsNow() ? 1 : 0;
        },
        this);
  }
  ~FailsAStatement() {
    sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
  }
  FailsAStatement(const FailsAStatement &) = delete;
  FailsAStatement &operator=(const FailsAStatement &) = delete;
  FailsAStatement(FailsAStatement &&) = delete;
  FailsAStatement &operator=(FailsAStatement &&) = delete;

  bool failed() const { return left_ <= 0; }

 private:
  bool FailsNow() {
    bool begins = false;
    for (sqlite3_stmt *stmt = sqlite3_next_stmt(db_.Get(), nullptr);
         stmt != nullptr; stmt = sqlite3_next_stmt(db_.Get(), stmt)) {
      if (sqlite3_stmt_busy(stmt) == 0) continue;
      std::string_view sql = absl::NullSafeStringView(sqlite3_sql(stmt));
      if (absl::c_any_of(
              std::to_array<std::string_view>(
                  {"BEGIN", "COMMIT", "ROLLBACK", "SAVEPOINT", "RELEASE"}),
              [&](std::string_view word) { return sql.starts_with(word); })) {
        return false;
      }
      if (!only_.empty() && !absl::c_linear_search(only_, sql)) continue;
      int run = sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_RUN, 0);
      begins = seen_.emplace(stmt, run).second || begins;
    }
    return begins && --left_ == 0;
  }

  sqlite3::Connection &db_;
  int64_t left_;
  std::vector<std::string_view> only_;
  // The runs so far, by the statement and how many it had.
  absl::flat_hash_set<std::pair<sqlite3_stmt *absl_nonnull, int>> seen_;
};

// Puts a link to `file` in the place of `name` when a create has made it.
class ReplaceByLink : public ProtocolEvents {
 public:
  ReplaceByLink(std::string file, std::string name,
                absl::FunctionRef<void()> then)
      : file_(std::move(file)), name_(std::move(name)), then_(then) {}
  void MutationSyscall(Context &, const absl::Status &status) override;

 private:
  std::string file_;
  std::string name_;
  absl::FunctionRef<void()> then_;
};

// Expects that a trace of a test of `suite` in the file `path` is validated:
// the targets that do it run DirCacheFSTest and DIR_CACHE_FS_TRACED_SUITES, in
// dir_cache_fs_test.cc and the files of DIR_CACHE_FS_TRACED_SUBJECTS alone.
void ExpectTraceIsRead(std::string_view suite, std::string_view path);

// DirCacheFS over a directory of its own and a new cache, served by requests
// that the test makes: no kernel and no mount.
class DirCacheFSTest : public ::testing::Test {
  // A thread whose /proc status is that of a caller of `uid` with no
  // capability. It waits until this is destroyed.
  class CallerThread {
   public:
    explicit CallerThread(uid_t uid)
        : thread_([this, uid] {
            tid_ = syscalls::gettid();
            CHECK_OK(syscalls::setfsuid(uid));
            absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
            CHECK_OK(sets);
            sets->effective = CapabilitySet();
            CHECK_OK(syscalls::capset(*sets));
            ready_.Notify();
            done_.WaitForNotification();
          }) {
      ready_.WaitForNotification();
    }
    CallerThread(const CallerThread &) = delete;
    CallerThread &operator=(const CallerThread &) = delete;
    CallerThread(CallerThread &&) = delete;
    CallerThread &operator=(CallerThread &&) = delete;
    ~CallerThread() {
      done_.Notify();
      thread_.join();
    }

    pid_t tid() const { return tid_; }

   private:
    absl::Notification ready_;
    absl::Notification done_;
    pid_t tid_ = 0;
    // Last: it starts in the constructor and uses the members above.
    std::thread thread_;
  };

 protected:
  // A session of the harness: SessionLoop over a stand-in for /dev/fuse,
  // as the daemon's (AddSession).
  struct TestSession;

  void SetUp() override;

  // Stops dcfs's clock an hour past the files' own, which moves in ticks: a
  // listing may or may not come in the tick of the change before it, and by
  // relatime an access time equal to the change's is due again. From here on
  // the first read after a change stamps for certain, and the next does not.
  void StopTheClockLater() {
    // Less than kNoPeriodInATest, so that no sync point comes due.
    constexpr absl::Duration kLater = absl::Hours(1);
    ASSERT_OK_AND_ASSIGN(absl::Time now, ctx_.now().ToStatusOr());
    ctx_.now = [later = now + kLater] { return ClockReading(later); };
  }

  // Whether the test opens the cache database a second time while db_ has it,
  // which the daemon's way to open it refuses. Set before Start.
  bool opens_cache_again_ = false;

  // Opens the cache database at DbPath() as db_, with the invariant checks
  // on: through its observers, and through NoTransactionAt's backstop.
  void OpenCache() {
    sqlite3::ConnectionFactory shared = {.path = DbPath()};
    ASSERT_OK_AND_ASSIGN(
        db_, opens_cache_again_ ? shared.Open() : OpenCacheDatabase(DbPath()));
    // Every request (and backing syscall) checks the invariants
    // (dcfs/testonly/invariant_checker.h); a violation aborts the test.
    checker_ = std::make_unique<InvariantChecker>();
    observers_ = std::make_unique<Observers>(
        std::vector<ProtocolEvents *>{checker_.get(), &counter_});
    Observe(ctx_, observers_.get());
    HarnessDb() = db_.Get();
  }

  // Ends what OpenCache began, but for the connection. Before `db_` is closed,
  // as the checker takes its hook from it when it goes.
  void StopChecking();

  // Starts the filesystem over the source tree built so far: a fresh
  // cache (a database file beside the source tree, in WAL mode as main.cc
  // has it), a DirCacheFS, and a session (NewSession) that has seen
  // FUSE_INIT.
  // How the source is to be synced, if not as its filesystem is
  // (BackingFilesystem::sync_scheme).
  std::optional<SyncScheme> scheme_ = std::nullopt;
  // Whether the nodeids count up, as on a filesystem whose handles dcfs cannot
  // read (BackingFilesystem::handle_format).
  bool counted_nodeids_ = false;

  // With `after_startup`, the cache is open and started already (a start
  // after a stop: Startup ran), and only the DirCacheFS and its session are
  // made.
  void Start(bool after_startup = false) {
    if (!after_startup) {
      ASSERT_NO_FATAL_FAILURE(OpenCache());
      ASSERT_THAT(SetNoAtime(mounts_), ::absl_testing::IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor owned, OpenSource());
      ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, request_, owned));
      ASSERT_THAT(Migrate(db_, root), ::absl_testing::IsOk());
      ASSERT_THAT(InitRoot(ctx_, request_, std::move(owned)),
                  ::absl_testing::IsOk());
      // As StartRun does: no name of mountpoints= was set before.
      ASSERT_THAT(SetClosedMountpoints(db_, "/"), ::absl_testing::IsOk());
      ASSERT_THAT(SetSourceIdMap(db_, id_map_), ::absl_testing::IsOk());
    }
    // As the disk is served, unless a test means another way.
    if (scheme_.has_value()) {
      ctx_.filesystem.sync_scheme = *scheme_;
      ctx_.filesystem.name_brings_object =
          *scheme_ == SyncScheme::kEachObjectAndAsk;  // As xfs.
    }
    if (counted_nodeids_) ctx_.filesystem.handle_format = std::nullopt;
    // The path's mount, as StartRun is told of it: a clone's is in no
    // namespace, and its flags cannot be read.
    ASSERT_OK_AND_ASSIGN(
        struct statx mount,
        BackingStatx(DirFd::Cwd(), source_, 0, STATX_MNT_ID_UNIQUE));
    ctx_.source_mount_id = mount.stx_mnt_id;
    LookForHeldTimes(ctx_);
    if (!after_startup) {
      ASSERT_THAT(RecountDirty(ctx_),
                  ::absl_testing::IsOk());  // As StartRun does.
    }

    ASSERT_OK_AND_ASSIGN(absl::Time started, ctx_.now().ToStatusOr());
    fs_ = std::make_unique<DirCacheFS>(ctx_, options_, started);
    current_ = this;
    // Requests come in through Send(), and SessionLoop reads what a test
    // queued itself (QueueSource).
    se_ = NewSession(fs_.get());
    ASSERT_NE(se_, nullptr);

    struct fuse_init_in init_in = {};
    init_in.major = FUSE_KERNEL_VERSION;
    init_in.minor = FUSE_KERNEL_MINOR_VERSION;
    // What DirCacheFS::Init requires (it refuses the INIT without POSIX
    // ACLs, DONT_MASK and HANDLE_KILLPRIV_V2) and what it uses.
    init_in.flags = FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2 |
                    FUSE_DO_READDIRPLUS | FUSE_EXPORT_SUPPORT |
                    FUSE_HAS_IOCTL_DIR;
    init_body_.clear();
    AppendBytes(init_body_, init_in);
    Reply reply = Send(FUSE_INIT, 0, init_body_);
    ASSERT_EQ(reply.error, 0);
  }

  // The body of the FUSE_INIT Start sent, for a test's INIT after it.
  std::string init_body_;

  void TearDown() override;

  // The daemon starting again after its process died, as main.cc starts
  // it: a new Context over the same database, with no mount fd yet
  // (InitRoot registers the source's), through Startup. The
  // test's own ctx_ (the dead process's memory) is left as it was; the
  // recorder, if one is on, records the new one too.
  // `then`, if given, runs in the new process after its Startup, with its
  // Context (its first requests' cache calls).
  // With `dead_connection_lives`, the start finds a FUSE connection of an
  // earlier run alive (main.cc's LiveDeadConnections). SOURCE's mount is
  // `mount_id_`'s (kMountId unless the test remounted it).
  absl::Status Restart(
      std::string_view boot_id,
      absl::FunctionRef<void(Context &)> then = [](Context &) {},
      bool dead_connection_lives = false) {
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    OwnRequest request;
    // The new process is checked too, and recorded.
    ctx.events = ctx_.events;
    ctx.mountpoints.names = ctx_.mountpoints.names;  // The same options.
    ctx.overflow_ids = ctx_.overflow_ids;
    RETURN_IF_ERROR(SetNoAtime(mounts));
    ASSIGN_OR_RETURN(FileDescriptor source, OpenSource());
    absl::Status started = Startup(ctx, request, std::move(source), boot_id,
                                   mount_id_, dead_connection_lives);
    if (started.ok()) then(ctx);
    // From here on ctx_ is the dead process's memory, which no longer
    // describes the database the new process recovered (its durable set,
    // its opens): it is not checked any more (the new process was, through
    // Startup). Its DESTROY at TearDown is the harness's cleanup, not a
    // daemon's. The recorder, if one is on, goes on recording it.
    if (observers_ != nullptr) {
      observers_->Remove(checker_.get());
      observers_->Remove(&counter_);
    }
    return started;
  }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  // The source as main.cc reads it: the root of the clone of its mount
  // (CloneSource), which shows no mount below it.
  absl::StatusOr<FileDescriptor> OpenSource() const {
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    return CloneSource(opened);
  }

  // Gives `mounts` the source's clone that moves no access time, as main.cc
  // does.
  absl::Status SetNoAtime(MountFds &mounts) const {
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(FileDescriptor clone, CloneSourceNoAtime(opened));
    mounts.SetNoAtime(std::move(clone), id_map_);
    return absl::OkStatus();
  }

  // Which models' traces StartTrace has written.
  enum class Traced {
    kAll,
    // For a scenario of formal/ident.tla whose invalidation of a row behind the
    // other models' backs (a step that dcfs.tla, lifetime.tla and reval.tla
    // lack) would end theirs.
    kIdentities,
  };

  // Records this test's protocol events from here on (see the top of this
  // file), as the trace "<suite>.<test>". Call it once the test's setup is
  // done: its writes to the cache are the state each directory's trace
  // begins in.
  void StartTrace(Traced traced = Traced::kAll) {
    bool all = traced == Traced::kAll;
    const ::testing::TestInfo *info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    ExpectTraceIsRead(info->test_suite_name(), info->file());
    std::fflush(stdout);
    recorder_ = std::make_unique<TraceRecorder>(
        stdout_fd_.get(),
        absl::StrCat(info->test_suite_name(), ".", info->name()),
        /*files=*/all, /*lifetimes=*/all,
        /*identities=*/all || traced == Traced::kIdentities,
        /*directories=*/all);
    observers_->Add(recorder_.get());
    recorder_->BeginAll(ctx_);
  }

  // Tells the trace, if one is recording, that this test changed the
  // backing file of `id` behind dcfs's back (formal/reval.tla's
  // out-of-band change).
  void OutOfBand(InodeId id) {
    if (recorder_ != nullptr) recorder_->NoteOutOfBand(id);
  }

  // Runs `fn(i)` (i counting down from `times`) inside each of the next
  // `times` fills that open a node and then probe a name (a resolve or a
  // population: OpenNode, the fill snapshot, then each probe): at the first
  // probe after each open, so after the fill's snapshot. Not inside `fn`
  // itself, and not again until the next open.
  void MutateDuringFills(int times, absl::AnyInvocable<void(int)> fn) {
    struct State {
      int remaining;
      bool opened = false;
      bool busy = false;
      absl::AnyInvocable<void(int)> fn;
    };
    auto state =
        std::make_shared<State>(State{.remaining = times, .fn = std::move(fn)});
    auto arm_open = std::make_shared<absl::AnyInvocable<void()>>();
    auto arm_probe = std::make_shared<absl::AnyInvocable<void()>>();
    *arm_open = [state, arm_open] {
      if (state->remaining == 0) return;
      OpenByHandleHook() = [state, arm_open] {
        if (!state->busy) state->opened = true;
        (*arm_open)();
      };
    };
    *arm_probe = [state, arm_probe] {
      if (state->remaining == 0) return;
      NameToHandleHook() = [state, arm_probe] {
        if (state->opened && !state->busy) {
          state->opened = false;
          state->busy = true;
          state->fn(state->remaining--);
          state->busy = false;
        }
        (*arm_probe)();
      };
    };
    (*arm_open)();
    (*arm_probe)();
  }

  // The thread whose /proc shows a caller of `uid`, the same one each time.
  // Were it this thread, which is root's, dcfs could not know the caller's
  // groups and would leave what they allow to the kernel's check, which no test
  // here has.
  pid_t PidOf(uid_t uid) {
    if (uid == 0) return syscalls::getpid();
    std::unique_ptr<CallerThread> &caller = callers_[uid];
    if (caller == nullptr) {
      caller = std::make_unique<CallerThread>(uid);
    }
    return caller->tid();
  }

  // A request message as the kernel would send it, from `uid` and `gid`.
  std::string RequestMessage(uint64_t unique, uint32_t opcode, uint64_t nodeid,
                             std::string_view body, uid_t uid, gid_t gid) {
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = opcode;
    hdr.unique = unique;
    hdr.nodeid = nodeid;
    hdr.uid = uid;
    hdr.gid = gid;
    // From this process, another user's from a thread of it that is that user
    // (or request_pid_): the pid whose
    // /proc/<pid>/task/<pid>/status FuseRequest::Caller reads the
    // supplementary groups and capabilities from. pid 0 (what the kernel
    // sends for a caller outside the daemon's pid namespace) has none to
    // read, and Caller logs a WARNING for it, rate limited to one per 60 s
    // for the whole process, so whichever test first mutated after the
    // window lapsed saw an unrelated WARNING.
    hdr.pid = static_cast<uint32_t>(request_pid_.has_value() ? *request_pid_
                                                             : PidOf(uid));
    AppendBytes(msg, hdr);
    msg.append(body);
    return msg;
  }

  // Processes one request and returns its reply (requests processed by a
  // hook meanwhile get their own).
  Reply Send(uint32_t opcode, uint64_t nodeid, std::string_view body,
             uid_t uid = 0, gid_t gid = 0) {
    return SendOn(se_, opcode, nodeid, body, uid, gid);
  }
  // Send, to another session (NewSession's).
  Reply SendOn(TestSession *absl_nonnull se, uint32_t opcode, uint64_t nodeid,
               std::string_view body, uid_t uid = 0, gid_t gid = 0) {
    const uint64_t unique = next_unique_++;
    std::string buf = RequestMessage(unique, opcode, nodeid, body, uid, gid);
    ProcessInMemory(se, buf);
    auto it = replies_.find(unique);
    EXPECT_NE(it, replies_.end()) << "no reply to request " << unique;
    if (it == replies_.end()) return Reply{.error = -EIO};
    Reply reply = std::move(it->second);
    replies_.erase(it);
    if (reply.error != 0) {
      failed_requests_.emplace_back(opcode, -reply.error);
    }
    return reply;
  }

  Reply Rename(InodeId parent, std::string_view name, InodeId newparent,
               std::string_view newname) {
    struct fuse_rename_in in = {};
    in.newdir = static_cast<uint64_t>(newparent);
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_RENAME, static_cast<uint64_t>(parent), body);
  }

  // Rename with renameat2's `flags` (FUSE_RENAME2), from `uid` and `gid`.
  Reply Rename2(InodeId parent, std::string_view name, InodeId newparent,
                std::string_view newname, unsigned int flags, uid_t uid = 0,
                gid_t gid = 0) {
    struct fuse_rename2_in in = {};
    in.newdir = static_cast<uint64_t>(newparent);
    in.flags = flags;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_RENAME2, static_cast<uint64_t>(parent), body, uid, gid);
  }

  // Opens `id` (the file at `rel`) read-only while its backing file is
  // immutable (set and cleared behind dcfs's back), so that the shared
  // backing descriptor is read-only. Returns the handle (0 on failure).
  uint64_t OpenReadOnlySharedFd(const std::string &rel, InodeId id) {
    absl::StatusOr<FileDescriptor> raw_fd =
        BackingOpenat(DirFd::Cwd(), Path(rel), O_RDONLY);
    if (!raw_fd.ok()) return 0;
    const FileDescriptor &raw = *raw_fd;
    int flags = 0;
    uint64_t fh = 0;
    if (BackingIoctl<FS_IOC_GETFLAGS>(raw, &flags).ok()) {
      const int immutable = flags | FS_IMMUTABLE_FL;
      if (BackingIoctl<FS_IOC_SETFLAGS>(raw, &immutable).ok()) {
        OutOfBand(id);
        fh = Open(id, O_RDONLY).second;
        if (!BackingIoctl<FS_IOC_SETFLAGS>(raw, &flags).ok()) fh = 0;
        OutOfBand(id);
      }
    }
    return fh;
  }

  // An open of `id` with `flags`, and the file handle it returned (0 on
  // error).
  std::pair<Reply, uint64_t> Open(InodeId id, int flags) {
    struct fuse_open_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_OPEN, static_cast<uint64_t>(id), body);
    struct fuse_open_out out{};
    if (reply.error != 0 || reply.payload.size() < sizeof(out)) {
      return {reply, 0};
    }
    ReadBytes(reply.payload, out);
    return {reply, out.fh};
  }

  // A create of `name` in `parent` with `flags` and `mode`, and the new
  // inode, file handle and passthrough backing id it returned (0 on error).
  struct Created {
    Reply reply;
    InodeId id = 0;
    uint64_t fh = 0;
    int32_t backing_id = 0;
  };
  Created Create(InodeId parent, std::string_view name, int flags,
                 mode_t mode = kFileMode, mode_t umask = 0) {
    struct fuse_create_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    in.mode = S_IFREG | mode;
    in.umask = umask;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    Created created{.reply =
                        Send(FUSE_CREATE, static_cast<uint64_t>(parent), body)};
    struct fuse_entry_out entry{};
    struct fuse_open_out open{};
    if (created.reply.error != 0 ||
        created.reply.payload.size() < sizeof(entry) + sizeof(open)) {
      return created;
    }
    ReadBytes(created.reply.payload, entry);
    ReadBytes(created.reply.payload, open, sizeof(entry));
    created.id = static_cast<InodeId>(entry.nodeid);
    created.fh = open.fh;
    created.backing_id = open.backing_id;
    return created;
  }

  // A Create of `name` in the root, which something behind dcfs replaces,
  // once it is made and before dcfs looks at it, by a link to the file
  // `linked`; then `then`.
  Created CreateReplacedByLink(
      std::string_view name, std::string_view linked, int flags,
      absl::FunctionRef<void()> then = [] {}) {
    ReplaceByLink replace(Path(linked), Path(name), then);
    observers_->Add(&replace);
    Created created = Create(kRootInode, name, flags);
    observers_->Remove(&replace);
    return created;
  }

  // A mkdir of `name` in `parent`, and the new inode (0 on error).
  // A request body's name: its bytes and a NUL.
  static std::string NameBody(std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return body;
  }

  // A FUSE_MKNOD body for a fifo `name`.
  static std::string MknodBody(std::string_view name) {
    struct fuse_mknod_in in = {};
    in.mode = S_IFIFO | kFileMode;
    std::string body;
    AppendBytes(body, in);
    return body + NameBody(name);
  }

  std::pair<Reply, InodeId> Mkdir(InodeId parent, std::string_view name) {
    struct fuse_mkdir_in in = {};
    in.mode = kDirMode;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    Reply reply = Send(FUSE_MKDIR, static_cast<uint64_t>(parent), body);
    struct fuse_entry_out entry{};
    if (reply.error != 0 || reply.payload.size() < sizeof(entry)) {
      return {reply, 0};
    }
    ReadBytes(reply.payload, entry);
    return {reply, static_cast<InodeId>(entry.nodeid)};
  }

  Reply Release(InodeId id, uint64_t fh) {
    struct fuse_release_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASE, static_cast<uint64_t>(id), body);
  }

  // A FLUSH of the open `fh` of `id` (a close(2) of one of its descriptors).
  Reply Flush(InodeId id, uint64_t fh) {
    struct fuse_flush_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FLUSH, static_cast<uint64_t>(id), body);
  }

  // A SETATTR of `id`'s access time to `atime` (as utimensat(2) sends it).
  Reply SetAtime(InodeId id, absl::Time atime) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_ATIME;
    const struct timespec ts = absl::ToTimespec(atime);
    in.atime = static_cast<uint64_t>(ts.tv_sec);
    in.atimensec = static_cast<uint32_t>(ts.tv_nsec);
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  // A LOOKUP of `name` in `parent`, and the entry it returned (zeroed on
  // error).
  std::pair<Reply, struct fuse_entry_out> Lookup(InodeId parent,
                                                 std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    Reply reply = Send(FUSE_LOOKUP, static_cast<uint64_t>(parent), body);
    struct fuse_entry_out entry{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(entry)) {
      ReadBytes(reply.payload, entry);
    }
    return {reply, entry};
  }

  // A GETATTR of `id`, and the attributes it returned (zeroed on error).
  std::pair<Reply, struct fuse_attr> Getattr(InodeId id) {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
    struct fuse_attr_out out{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
      ReadBytes(reply.payload, out);
    }
    return {reply, out.attr};
  }

  // A FORGET of `n` of the kernel's lookups of `id` (no reply).
  void Forget(InodeId id, uint64_t n) { ForgetOn(se_, id, n); }
  // A FORGET of every lookup dcfs counts of `id`. The test fails if it counts
  // none: Forget(id, 0) would then change nothing and the test would go on
  // as if the kernel had let go.
  void ForgetHeld(InodeId id) {
    uint64_t held = LookupsHeld(fs_->bookkeeping(), id);
    ASSERT_GT(held, 0u) << "nodeid " << static_cast<uint64_t>(id);
    Forget(id, held);
  }
  void ForgetOn(TestSession *absl_nonnull se, InodeId id, uint64_t n) {
    struct fuse_forget_in in = {};
    in.nlookup = n;
    std::string body;
    AppendBytes(body, in);
    const uint64_t unique = next_unique_++;
    std::string buf;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = FUSE_FORGET;
    hdr.unique = unique;
    hdr.nodeid = static_cast<uint64_t>(id);
    AppendBytes(buf, hdr);
    buf.append(body);
    ProcessInMemory(se, buf);
  }

  // Hands `buf` to `se`'s loop as one message read from the device, as the
  // daemon's loop serves each (SessionLoop::ServeMessage).
  static void ProcessInMemory(TestSession *absl_nonnull se, std::string &buf) {
    LoopFor(se).ServeMessage(std::span<const char>(buf.data(), buf.size()));
  }

  // The end of `se`, as the daemon's (main.cc): its loop's Finish (the
  // handler's Destroy, if an INIT was answered and no DESTROY ran it).
  static void EndSession(TestSession *absl_nonnull se) { LoopFor(se).Finish(); }

  // The rest of the sync point the last request found due, if any, as the
  // loop does it while no request waits (SessionLoop::Run).
  void EndSyncPoint() {
    while (fs_->RunDueSyncPoint(request_)) {
    }
  }

  // The loop serving `se` (Start's, NewSession's).
  static SessionLoop &LoopFor(TestSession *absl_nonnull se) {
    return *se->loop;
  }

  // The handler of `fs`'s requests, as main.cc's (FuseDispatch).
  RequestHandler &Dispatch(DirCacheFS *absl_nonnull fs) {
    dispatches_.push_back(std::make_unique<FuseDispatch>(*fs));
    return *dispatches_.back();
  }

  // A BATCH_FORGET of (id, n) pairs (no reply).
  void BatchForget(const std::vector<std::pair<InodeId, uint64_t>> &forgets) {
    BatchForgetOn(se_, forgets);
  }
  void BatchForgetOn(TestSession *absl_nonnull se,
                     const std::vector<std::pair<InodeId, uint64_t>> &forgets) {
    struct fuse_batch_forget_in in = {};
    in.count = static_cast<uint32_t>(forgets.size());
    std::string body;
    AppendBytes(body, in);
    for (auto [id, n] : forgets) {
      struct fuse_forget_one one = {};
      one.nodeid = static_cast<uint64_t>(id);
      one.nlookup = n;
      AppendBytes(body, one);
    }
    const uint64_t unique = next_unique_++;
    std::string buf;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = FUSE_BATCH_FORGET;
    hdr.unique = unique;
    AppendBytes(buf, hdr);
    buf.append(body);
    ProcessInMemory(se, buf);
  }

  // A TMPFILE in `parent` with `flags` and `mode`: the new inode, file
  // handle and passthrough backing id (0 on error).
  Created Tmpfile(InodeId parent, int flags, mode_t mode = kTmpfileMode,
                  mode_t umask = 0, uid_t uid = 0) {
    struct fuse_create_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    in.mode = S_IFREG | mode;
    in.umask = umask;
    std::string body;
    AppendBytes(body, in);
    body.append("/");
    body.push_back('\0');
    Created created{
        .reply = Send(FUSE_TMPFILE, static_cast<uint64_t>(parent), body, uid)};
    struct fuse_entry_out entry{};
    struct fuse_open_out open{};
    if (created.reply.error != 0 ||
        created.reply.payload.size() < sizeof(entry) + sizeof(open)) {
      return created;
    }
    ReadBytes(created.reply.payload, entry);
    ReadBytes(created.reply.payload, open, sizeof(entry));
    created.id = static_cast<InodeId>(entry.nodeid);
    created.fh = open.fh;
    created.backing_id = open.backing_id;
    return created;
  }

  // A COPY_FILE_RANGE of `len` bytes from the start of open file (in,
  // fh_in) to the start of (out, fh_out); the reply's count, or its errno
  // negated.
  int64_t CopyFileRange(InodeId in, uint64_t fh_in, InodeId out,
                        uint64_t fh_out, uint64_t len, uid_t uid = 0,
                        gid_t gid = 0, uint64_t off_in = 0,
                        uint64_t off_out = 0, uint64_t flags = 0) {
    struct fuse_copy_file_range_in arg = {};
    arg.fh_in = fh_in;
    arg.off_in = off_in;
    arg.nodeid_out = static_cast<uint64_t>(out);
    arg.fh_out = fh_out;
    arg.off_out = off_out;
    arg.len = len;
    arg.flags = flags;
    std::string body;
    AppendBytes(body, arg);
    Reply reply =
        Send(FUSE_COPY_FILE_RANGE, static_cast<uint64_t>(in), body, uid, gid);
    return reply.error != 0 ? reply.error : WrittenCount(reply);
  }

  // The count a WRITE's reply holds; -EIO for a reply without one.
  static int64_t WrittenCount(const Reply &reply) {
    struct fuse_write_out written{};
    if (reply.payload.size() < sizeof(written)) return -EIO;
    ReadBytes(reply.payload, written);
    return written.size;
  }

  // An LSEEK of the open `fh` of `id` to `offset` with `whence`: the offset
  // the reply holds, or its errno negated.
  int64_t Lseek(InodeId id, uint64_t fh, off_t offset, int whence) {
    struct fuse_lseek_in in = {};
    in.fh = fh;
    in.offset = static_cast<uint64_t>(offset);
    in.whence = static_cast<uint32_t>(whence);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_LSEEK, static_cast<uint64_t>(id), body);
    if (reply.error != 0) return reply.error;
    struct fuse_lseek_out out{};
    if (reply.payload.size() < sizeof(out)) return -EIO;
    ReadBytes(reply.payload, out);
    return static_cast<int64_t>(out.offset);
  }

  Reply Fallocate(InodeId id, uint64_t fh, int mode, off_t offset, off_t length,
                  uid_t uid = 0, gid_t gid = 0) {
    struct fuse_fallocate_in in = {};
    in.fh = fh;
    in.offset = static_cast<uint64_t>(offset);
    in.length = static_cast<uint64_t>(length);
    in.mode = static_cast<uint32_t>(mode);
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FALLOCATE, static_cast<uint64_t>(id), body, uid, gid);
  }

  Reply Write(InodeId id, uint64_t fh, std::string_view data, uint64_t off,
              uid_t uid = 0, gid_t gid = 0, uint32_t write_flags = 0,
              int open_flags = 0) {
    struct fuse_write_in in = {};
    in.fh = fh;
    in.offset = off;
    in.size = static_cast<uint32_t>(data.size());
    in.write_flags = write_flags;
    in.flags = static_cast<uint32_t>(open_flags);
    std::string body;
    AppendBytes(body, in);
    body.append(data);
    return Send(FUSE_WRITE, static_cast<uint64_t>(id), body, uid, gid);
  }

  // An IOCTL of `id` with `cmd`, input `in` and `out_size` bytes of output,
  // by `uid`:`gid`: the reply (its payload a fuse_ioctl_out and the output).
  Reply Ioctl(InodeId id, unsigned int cmd, std::string_view in,
              uint32_t out_size, uint32_t flags = 0, uid_t uid = 0,
              gid_t gid = 0) {
    return Send(FUSE_IOCTL, static_cast<uint64_t>(id),
                IoctlBody(cmd, in, out_size, flags), uid, gid);
  }

  // A FUSE_IOCTL body for `cmd`.
  static std::string IoctlBody(unsigned int cmd, std::string_view in,
                               uint32_t out_size, uint32_t flags = 0) {
    struct fuse_ioctl_in arg = {};
    arg.cmd = cmd;
    arg.flags = flags;
    arg.in_size = static_cast<uint32_t>(in.size());
    arg.out_size = out_size;
    std::string body;
    AppendBytes(body, arg);
    body.append(in);
    return body;
  }

  // F1442: an IOCTL of FS_IOC_SHUTDOWN on `id` as the kernel frames it for
  // a caller whose argument is at `arg` (in this process, the request's
  // caller: RequestMessage's pid): no input and four bytes of output, the
  // pointer alone (fs/fuse/ioctl.c:fuse_do_ioctl sizes a restricted ioctl
  // by its _IOR number; kernel_facts_test.cc:FuseShutdownFactsTest).
  Reply ShutdownIoctl(InodeId id, const void *absl_nonnull arg,
                      uint32_t flags = 0, uid_t uid = 0) {
    return ShutdownIoctlAt(id, reinterpret_cast<uint64_t>(arg), flags, uid);
  }
  // ShutdownIoctl with the argument's address as a number.
  Reply ShutdownIoctlAt(InodeId id, uint64_t address, uint32_t flags = 0,
                        uid_t uid = 0) {
    struct fuse_ioctl_in in = {};
    in.cmd = static_cast<uint32_t>(kFsIocShutdown);
    in.flags = flags;
    in.arg = address;
    in.in_size = 0;
    in.out_size = sizeof(uint32_t);
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_IOCTL, static_cast<uint64_t>(id), body, uid, uid);
  }

  // The kernel's O_LARGEFILE, which it adds to each open of a 64-bit program
  // (glibc's own is 0 there).
  static constexpr uint32_t kProgramOpen = 0100000;
  Reply Opendir(InodeId id, uint32_t flags = kProgramOpen) {
    struct fuse_open_in in = {};
    in.flags = flags;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_OPENDIR, static_cast<uint64_t>(id), body);
  }

  // A LINK, and the entry it returned (zeroed on error).
  std::pair<Reply, struct fuse_entry_out> LinkEntry(InodeId id,
                                                    InodeId newparent,
                                                    std::string_view newname) {
    Reply reply = Link(id, newparent, newname);
    struct fuse_entry_out entry{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(entry)) {
      ReadBytes(reply.payload, entry);
    }
    return {reply, entry};
  }

  Reply Link(InodeId id, InodeId newparent, std::string_view newname) {
    struct fuse_link_in in = {};
    in.oldnodeid = static_cast<uint64_t>(id);
    std::string body;
    AppendBytes(body, in);
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_LINK, static_cast<uint64_t>(newparent), body);
  }

  Reply Setxattr(InodeId id, std::string_view name, std::string_view value,
                 uid_t uid = 0, gid_t gid = 0) {
    struct fuse_setxattr_in in = {};
    in.size = static_cast<uint32_t>(value.size());
    // The INIT did not ask for FUSE_SETXATTR_EXT: the old, short header.
    std::string body(reinterpret_cast<const char *>(&in),
                     FUSE_COMPAT_SETXATTR_IN_SIZE);
    body.append(name);
    body.push_back('\0');
    body.append(value);
    return Send(FUSE_SETXATTR, static_cast<uint64_t>(id), body, uid, gid);
  }

  // A GETXATTR of `name` offering a buffer of `size` bytes (0: asking for
  // the value's size).
  Reply Getxattr(InodeId id, std::string_view name, uint32_t size = 0) {
    struct fuse_getxattr_in in = {};
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    return Send(FUSE_GETXATTR, static_cast<uint64_t>(id), body);
  }

  // A LISTXATTR offering a buffer of `size` bytes (0: asking for the list's
  // size), from `uid` (its group the same number).
  Reply Listxattr(InodeId id, uint32_t size = 0, uid_t uid = 0) {
    struct fuse_getxattr_in in = {};
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_LISTXATTR, static_cast<uint64_t>(id), body, uid, uid);
  }

  // The size a GETXATTR or LISTXATTR of size 0 answered.
  static size_t XattrSizeIn(const Reply &reply) {
    struct fuse_getxattr_out out{};
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(reply.payload.size(), sizeof(out));
    if (reply.payload.size() == sizeof(out)) {
      ReadBytes(reply.payload, out);
    }
    return out.size;
  }

  // A SETATTR of `id`'s mode (as chmod(2) sends it), from `uid`:`uid`.
  Reply Chmod(InodeId id, mode_t mode, uid_t uid = 0) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_MODE;
    in.mode = mode;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body, uid, uid);
  }

  // A SETATTR that sets nothing, from `uid`:`gid`: what chown(path, -1, -1)
  // sends, and what the kernel sends to remove privileges before a write
  // (fs/fuse/dir.c:fuse_setattr drops ATTR_KILL_SUID and ATTR_KILL_SGID under
  // FUSE_CAP_HANDLE_KILLPRIV_V2, Linux v7.3-rc7).
  Reply SetNothing(InodeId id, uid_t uid, gid_t gid) {
    struct fuse_setattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body, uid, gid);
  }

  // A REMOVEXATTR of `name`, from `uid`:`gid`.
  Reply Removexattr(InodeId id, std::string_view name, uid_t uid = 0,
                    gid_t gid = 0) {
    std::string body(name);
    body.push_back('\0');
    return Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(id), body, uid, gid);
  }

  // Makes the directory `rel` of the source a boundary below it, as a btrfs
  // subvolume root is one (FakeSubvolumes), with mode 0751 and the next tree
  // id from 300. Undone at TearDown. The identity dcfs derives for it.
  SubvolumeIdentity FakeSubvolume(std::string_view rel) {
    std::string path = Path(rel);
    EXPECT_THAT(BackingFchmodat(DirFd::Cwd(), path, 0751, 0),
                ::absl_testing::IsOk());
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    EXPECT_THAT(st, ::absl_testing::IsOk());
    // chosen: a tree id of the range btrfs hands subvolumes, from 256.
    constexpr uint64_t kFirstTree = 300;
    uint64_t tree = kFirstTree + FakeSubvolumes().size();
    if (st.ok()) FakeSubvolumes()[{st->st_dev, st->st_ino}] = tree;
    return {.nodeid = kSubvolumeNodeidBase + tree,
            .generation = SubvolumeGeneration(FakeUuid(tree))};
  }

  // Makes the directory `rel` a snapshot's placeholder to dcfs's probe: a
  // boundary (FakeSubvolume's device), inode 2, on a source that has such
  // placeholders (btrfs).
  void FakePlaceholder(std::string_view rel) {
    FakeSubvolume(rel);
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(rel));
    ASSERT_THAT(st, ::absl_testing::IsOk());
    FakeInodeNumbers()[st->st_ino] = BTRFS_EMPTY_SUBVOL_DIR_OBJECTID;
    // The handles stay those of the disk that the test is on.
    std::optional<HandleFormat> handles = ctx_.filesystem.handle_format;
    ctx_.filesystem = BackingFilesystemFor(BTRFS_SUPER_MAGIC, "");
    ctx_.filesystem.handle_format = handles;
  }

  Reply Unlink(InodeId parent, std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return Send(FUSE_UNLINK, static_cast<uint64_t>(parent), body);
  }
  Reply Rmdir(InodeId parent, std::string_view name) {
    return Send(FUSE_RMDIR, static_cast<uint64_t>(parent),
                absl::StrCat(name, std::string(1, '\0')));
  }

  // An fsync of directory `id`: the fsync itself, then the cache's durable
  // point.
  Reply Fsyncdir(InodeId id, uint32_t fsync_flags = 0, uint64_t fh = 0) {
    struct fuse_fsync_in in = {};
    in.fh = fh;
    in.fsync_flags = fsync_flags;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FSYNCDIR, static_cast<uint64_t>(id), body);
  }

  Reply Releasedir(InodeId id, uint64_t fh = 0) {
    struct fuse_release_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(id), body);
  }

  // An fsync of open file `fh` of `id` (`fsync_flags` 1: an fdatasync).
  Reply Fsync(InodeId id, uint64_t fh, uint32_t fsync_flags = 0) {
    struct fuse_fsync_in in = {};
    in.fh = fh;
    in.fsync_flags = fsync_flags;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FSYNC, static_cast<uint64_t>(id), body);
  }

  // The cache database Start() opens.
  std::string DbPath() const { return absl::StrCat(source_, ".sqlite"); }

  // The inode of the cache database's WAL.
  ino_t WalInode() const {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), absl::StrCat(DbPath(), "-wal"));
    EXPECT_THAT(st, ::absl_testing::IsOk());
    return st.ok() ? st->st_ino : 0;
  }

  // The inode of the cache database's main file.
  ino_t DbInode() const {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), DbPath());
    EXPECT_THAT(st, ::absl_testing::IsOk());
    return st.ok() ? st->st_ino : 0;
  }

  std::vector<InodeId> Dirty() {
    absl::StatusOr<std::vector<InodeId>> dirty = ListDirty(ctx_);
    EXPECT_THAT(dirty, ::absl_testing::IsOk());
    return dirty.ok() ? *std::move(dirty) : std::vector<InodeId>{};
  }

  // What `id`'s held_inodes row says, read with SQL of the test's own: no
  // row (nullopt), or whether it keeps a copy of the attributes and the
  // copy's access time, in seconds (formal/dcfs_atime.tla's fHeldMark and
  // fKnown).
  struct HeldRowSeen {
    bool copied = false;
    std::optional<int64_t> atime_s;
  };
  // Gives `id`'s row an access time's nanoseconds out of range, which no
  // read of the row can decode, at the end of the next lookup, before its
  // request's settle (SettleReinstated) reads the row. Returns the observer
  // to remove.
  std::unique_ptr<AtLookupEnd> CorruptRowAtLookupEnd(InodeId id) {
    auto corrupt = std::make_unique<AtLookupEnd>([this, id] {
      EXPECT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = "
                                        "2000000000 WHERE id = ",
                                        id)),
                  ::absl_testing::IsOk());
    });
    observers_->Add(corrupt.get());
    return corrupt;
  }

  // Undoes the corruption of rows (CorruptRowAtLookupEnd's, a trigger's):
  // an access time's nanoseconds out of range.
  void RepairRows() {
    ASSERT_THAT(db_.Exec("UPDATE inodes SET atime_ns = 0 WHERE atime_ns >= "
                         "1000000000"),
                ::absl_testing::IsOk());
  }

  absl::StatusOr<std::optional<HeldRowSeen>> HeldRow(InodeId id) {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT copied, atime_s FROM held_inodes WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, id); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return std::nullopt;
    absl::StatusOr<bool> copied = (*stmt)->ColumnInRange<bool>(0);
    if (!copied.ok()) return copied.status();
    return HeldRowSeen{.copied = *copied,
                       .atime_s = (*stmt)->Column<std::optional<int64_t>>(1)};
  }
  // Whether `id`'s held_inodes row is a written hold (row F3014: from the
  // writable open's phase 1 to the kernel's last FORGET), or no row.
  absl::StatusOr<std::optional<bool>> HeldWritten(InodeId id) {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT written FROM held_inodes WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, id); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return std::nullopt;
    return (*stmt)->Column<int64_t>(0) == 1;
  }

  // The reason of `id`'s dirty row (schema.sql's dirty.reason), or no row.
  absl::StatusOr<std::optional<std::string>> DirtyReason(InodeId id) {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT reason FROM dirty WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, id); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return std::nullopt;
    return (*stmt)->Column<std::string>(0);
  }

  // Matches HeldRow's result: a held_inodes row whose copy is there
  // (`copied`) or not.
  static auto IsHeldRow(bool copied) {
    return ::absl_testing::IsOkAndHolds(
        ::testing::Optional(::testing::Field(&HeldRowSeen::copied, copied)));
  }

  // Runs `run`, with `before` ahead of it and `after` behind, once for each run
  // of a statement in it, which fails (FailsAStatement), and once more with no
  // failure. (The invariant checker reads the cache too: a check of its that
  // fails so says nothing.)
  void FailEachStatement(
      absl::FunctionRef<void()> run, absl::FunctionRef<void()> before = [] {},
      absl::FunctionRef<void()> after = [] {}) {
    bool failed = true;
    int64_t at = 0;
    while (failed) {
      SCOPED_TRACE(absl::StrCat("failed at ", ++at));
      before();
      checker_->RecordViolations(true);
      {
        FailsAStatement failure(db_, at);
        run();
        failed = failure.failed();
      }
      EXPECT_THAT(checker_->violations(),
                  testing::Each(::testing::HasSubstr("a check could not run")));
      checker_->RecordViolations(false);
      after();
      if (HasFailure()) return;
    }
    EXPECT_GT(at, 1) << "nothing was asked of the cache";
  }

  // The handle of a new open of `dir`.
  uint64_t OpenDirectoryOf(InodeId dir) {
    Reply reply = Opendir(dir);
    EXPECT_EQ(reply.error, 0);
    struct fuse_open_out out = {};
    ReadBytes(reply.payload, out);
    return out.fh;
  }

  // One reply of a READDIRPLUS (plus = true) or READDIR of `dir` from `offset`:
  // its names, in order, and the offset to go on from; an error reply as its
  // errno.
  struct ListingPart {
    std::vector<std::string> names;
    std::vector<uint64_t> inos = {};  // Each name's inode number.
    off_t next = 0;
  };
  static constexpr uint32_t kRoomyListingBuffer = 64 * 1024;
  absl::StatusOr<ListingPart> ListPart(InodeId dir, bool plus, off_t offset,
                                       uint32_t size = kRoomyListingBuffer,
                                       uint64_t fh = 0, uint32_t flags = 0) {
    struct fuse_read_in in = {};
    in.fh = fh;
    in.flags = flags;
    in.size = size;
    in.offset = static_cast<uint64_t>(offset);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(plus ? FUSE_READDIRPLUS : FUSE_READDIR,
                       static_cast<uint64_t>(dir), body);
    if (reply.error != 0) {
      return ErrnoToStatus(-reply.error, "readdir reply");
    }
    ListingPart part = {.names = {}, .next = offset};
    const std::string &p = reply.payload;
    size_t pos = 0;
    while (pos < p.size()) {
      size_t dirent_at =
          plus ? pos + offsetof(struct fuse_direntplus, dirent) : pos;
      struct fuse_dirent d{};
      if (dirent_at + FUSE_NAME_OFFSET > p.size()) break;
      ReadBytes(p, d, dirent_at);
      part.names.emplace_back(
          p.substr(dirent_at + FUSE_NAME_OFFSET, d.namelen));
      part.inos.push_back(d.ino);
      part.next = static_cast<off_t>(d.off);
      pos += plus ? FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.namelen)
                  : FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.namelen);
    }
    return part;
  }

  // As on NFS, whose server forgets a file with its last name: dcfs keeps a
  // removed one by a hidden name.
  void HideRemovedFiles(std::string_view boot_id = "boot") {
    HideRemovedFilesIn(ctx_, boot_id);
    hidden_ = ctx_.hidden_files.has_value() ? &*ctx_.hidden_files : nullptr;
    ASSERT_NE(hidden_, nullptr);
  }
  void HideRemovedFilesIn(Context &ctx, std::string_view boot_id) {
    ctx.filesystem.removal_renames_held_files = true;
    AssertMayWaitForDisk();
    ASSERT_OK_AND_ASSIGN(
        HiddenNameNotes notes,
        HiddenNameNotes::Open(ctx.cache, []() -> absl::StatusOr<HiddenNameKey> {
          return HiddenNameKey();
        }));
    ClientMade(0);
    ASSERT_OK_AND_ASSIGN(FileDescriptor stats,
                         syscalls::open(MountStatsPath(), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(SillyRenames renames,
                         SillyRenames::Make(std::move(stats)));
    ctx.hidden_files.emplace(notes, boot_id, std::move(renames));
  }
  // The end of the run of `ctx_` (FinishRun).
  absl::Status EndRun() {
    AssertMayWaitForDisk();
    return FinishRun(ctx_);
  }
  // A new daemon on `boot_id`, as main.cc starts it, after a stop that was not
  // clean, over a source whose removed files are hidden.
  absl::Status StopAndStart(std::string_view boot_id) {
    if (se_ != nullptr) EndSession(se_);
    se_ = nullptr;
    fs_.reset();
    ctx_.mounts = MountFds();
    RETURN_IF_ERROR(SetNoAtime(ctx_.mounts));
    Sweep().at.clear();  // The test's calls, up to the start's own.
    HideRemovedFiles(boot_id);
    ASSIGN_OR_RETURN(FileDescriptor source, OpenSource());
    Sweep().at = "Startup";
    absl::Status started =
        Startup(ctx_, request_, std::move(source), boot_id, kMountId);
    Sweep().at.clear();
    return started;
  }

  // The NFS client has made `count` names of its own for removed files.
  void ClientMade(uint64_t count) {
    std::string at = std::exchange(Sweep().at, "");  // No call of dcfs's.
    WriteFile(MountStatsPath(), MountStatsText(count));
    Sweep().at = std::move(at);
  }
  // The backing inode of the file `rel`.
  ino_t BackingIno(std::string_view rel) const {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(rel));
    EXPECT_THAT(st, ::absl_testing::IsOk());
    return st.ok() ? st->st_ino : 0;
  }
  std::string MountStatsPath() const {
    return absl::StrCat(DbPath(), ".mountstats");
  }
  HiddenFiles *absl_nullable hidden_ = nullptr;  // HideRemovedFiles's

  // The names ListPart returns.
  absl::StatusOr<std::vector<std::string>> List(InodeId dir, bool plus,
                                                off_t offset = 0) {
    ASSIGN_OR_RETURN(ListingPart part, ListPart(dir, plus, offset));
    return std::move(part.names);
  }

  // A READDIRPLUS of `dir`: each name with its fuse_entry_out.
  absl::StatusOr<absl::btree_map<std::string, struct fuse_entry_out>>
  PlusEntries(InodeId dir) {
    // chosen: room for every entry these tests list, as List's.
    constexpr uint32_t kReplyBytes = 64 * 1024;
    struct fuse_read_in in = {};
    in.size = kReplyBytes;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_READDIRPLUS, static_cast<uint64_t>(dir), body);
    if (reply.error != 0) return ErrnoToStatus(-reply.error, "readdirplus");
    absl::btree_map<std::string, struct fuse_entry_out> entries;
    const std::string &p = reply.payload;
    for (size_t pos = 0; pos + FUSE_NAME_OFFSET_DIRENTPLUS <= p.size();) {
      struct fuse_direntplus d{};
      ReadBytes(p, d, pos);
      entries[p.substr(pos + FUSE_NAME_OFFSET_DIRENTPLUS, d.dirent.namelen)] =
          d.entry_out;
      pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.dirent.namelen);
    }
    return entries;
  }

  // What the kernel asks for of a small directory: a page.
  static constexpr uint32_t kPageBytes = 4096;

  // The whole listing of `dir` through replies of `reply_size` bytes (each
  // resuming at the last entry's offset), as the kernel reads it; returns
  // the names without "." and "..".
  std::vector<std::string> ListAll(InodeId dir, bool plus,
                                   uint32_t reply_size = kPageBytes) {
    std::vector<std::string> names;
    uint64_t off = 0;
    while (true) {
      struct fuse_read_in in = {};
      in.offset = off;
      in.size = reply_size;
      std::string body;
      AppendBytes(body, in);
      Reply reply = Send(plus ? FUSE_READDIRPLUS : FUSE_READDIR,
                         static_cast<uint64_t>(dir), body);
      EXPECT_EQ(reply.error, 0);
      if (reply.error != 0 || reply.payload.empty()) break;
      const std::string &p = reply.payload;
      size_t pos = 0;
      while (pos < p.size()) {
        const size_t at =
            plus ? pos + offsetof(struct fuse_direntplus, dirent) : pos;
        struct fuse_dirent d{};
        ReadBytes(p, d, at);
        std::string name = p.substr(at + FUSE_NAME_OFFSET, d.namelen);
        if (name != "." && name != "..") names.push_back(std::move(name));
        off = d.off;
        pos += plus ? FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.namelen)
                    : FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.namelen);
      }
    }
    return names;
  }

  // The cached answer for (dir, name), and the backing inode number of the
  // row it points at (0 if not kFound).
  std::pair<LookupResult::Kind, uint64_t> Cached(InodeId dir,
                                                 std::string_view name) {
    absl::StatusOr<LookupResult> result = CachedLookup(ctx_, dir, name);
    EXPECT_THAT(result, ::absl_testing::IsOk());
    if (!result.ok()) return {LookupResult::Kind::kUnknown, 0};
    if (result->kind != LookupResult::Kind::kFound) return {result->kind, 0};
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, result->id);
    EXPECT_THAT(attr, ::absl_testing::IsOk());
    return {result->kind, attr.ok() ? attr->backing_ino : 0};
  }

  absl::StatusOr<InodeId> Id(std::string_view name, InodeId dir = kRootInode) {
    absl::StatusOr<LookupResult> result =
        LookupOrPopulate(ctx_, request_, dir, name);
    if (!result.ok()) return result.status();
    if (result->kind != LookupResult::Kind::kFound) {
      return absl::NotFoundError(absl::StrCat(name, " not found"));
    }
    return result->id;
  }

  std::string source_;
  // The unique mount id of SOURCE's mount the next Restart passes: a test
  // that changes it stands for an unmount and a mount of the backing.
  uint64_t mount_id_ = kMountId;
  SourceIdMap id_map_;  // As a start finds SOURCE's mount.
  sqlite3::Connection db_;
  MountFds mounts_;
  // Chosen: any will do, but the same in each run.
  static constexpr int kSeed = 410;
  absl::BitGen bitgen_{std::seed_seq{kSeed}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What a test passes to the functions that it calls itself.
  OwnRequest request_;
  // What Start() makes the DirCacheFS with (a test may change it first).
  // Held descriptors (written_) up to a fixed cap, not the default derived
  // from the test process's descriptor limit (0 at the usual 1024).
  // The mount options are main.cc's for a plain command line, which
  // Start() gives libfuse too, and /proc is opened as main.cc opens it.
  static constexpr int kMaxHeldFds = 64;
  const ProcDir proc_dir_ = ProcDir::Open().value();
  DirCacheFS::Options options_{
      .max_held_fds = kMaxHeldFds,
      .mount_options = {std::string(kDefaultPermissions),
                        std::string(kAllowOther)},
      .backing_stack_depth = {},
      .proc_dir = proc_dir_};
  std::unique_ptr<DirCacheFS> fs_;
  // The bookkeeping the checker checks (null before Start).
  const Bookkeeping *absl_nullable Book() const {
    return fs_ == nullptr ? nullptr : &fs_->bookkeeping();
  }
  // The test process's stdout, which the recorder writes the trace to.
  const BorrowedFd stdout_fd_{STDOUT_FILENO};
  std::unique_ptr<TraceRecorder> recorder_;
  std::unique_ptr<InvariantChecker> checker_;
  // The cost counters, and the one observer Context::events
  // is: the checker, the counter and, after StartTrace, the recorder.
  CostCounter counter_;
  std::unique_ptr<Observers> observers_;
  // Null until Start, which each test calls before it sends a request.
  TestSession *absl_nullability_unknown se_ = nullptr;

 private:
  // Where dcfs's replies and notifications go (Capture).
  class CaptureSink final : public ReplySink {
   public:
    absl::Status Write(std::span<const struct iovec> parts) override;
  };
  CaptureSink capture_sink_;
  // A loop's device: its session's descriptor, /dev/null, which the loop
  // polls, read from the messages "the kernel" queued (ReadQueued).
  class QueueSource final : public MessageSource {
   public:
    // `fd` is not owned and must outlive this.
    explicit QueueSource(const FileDescriptor &fd) : fd_(fd) {}
    const FileDescriptor &fd() const override { return fd_; }
    absl::StatusOr<size_t> Read(std::span<char> buffer) override;

   private:
    const FileDescriptor &fd_;
  };

 protected:
  struct TestSession {
    // The stand-in for /dev/fuse: /dev/null, which DirCacheFS's passthrough
    // registrations reach (set_device; the harness fakes them).
    FileDescriptor device;
    std::unique_ptr<QueueSource> source;
    std::unique_ptr<SessionLoop> loop;
  };

  // A session served by `handler`, reading the queued messages
  // (QueueSource) and writing its replies to Capture; null if /dev/null
  // cannot be opened.
  TestSession *absl_nullable AddSession(RequestHandler &handler) {
    absl::StatusOr<FileDescriptor> device =
        BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDWR);
    if (!device.ok()) {
      ADD_FAILURE() << "opening /dev/null: " << device.status();
      return nullptr;
    }
    auto session = std::make_unique<TestSession>();
    session->device = *std::move(device);
    session->source = std::make_unique<QueueSource>(session->device);
    session->loop = std::make_unique<SessionLoop>(
        *session->source, served_unique_, capture_sink_, handler, termination_,
        NoProcDir());
    sessions_.push_back(std::move(session));
    return sessions_.back().get();
  }

 private:
  // The loops' termination flag, which no handler sets here: the harness
  // installs none (bedrock's TerminationSignalsTest has them).
  TerminationFlag termination_;
  // Where the loops write the number of the request that they serve, which dcfs
  // does not read (main.cc).
  uint64_t served_unique_ = 0;
  // The handlers and sessions (Start's, NewSession's).
  std::vector<std::unique_ptr<FuseDispatch>> dispatches_;
  std::vector<std::unique_ptr<TestSession>> sessions_;

  ssize_t Capture(struct iovec *absl_nonnull iov, int count) {
    std::string out;
    for (const struct iovec &part : SpanOf(iov, static_cast<size_t>(count))) {
      out.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    struct fuse_out_header hdr{};
    if (out.size() < sizeof(hdr)) {
      ADD_FAILURE() << "short reply";
      errno = EINVAL;
      return -1;
    }
    ReadBytes(out, hdr);
    // The reply goes out from inside the handler: what is in flight then is
    // what the request left in flight when it replied (a Mutation's
    // destructor would End it only after).
    in_flight_at_reply_ = ctx_.fills.inflight.size();
    replies_[hdr.unique] =
        Reply{.error = hdr.error, .payload = out.substr(sizeof(hdr))};
    if (after_reply_) std::exchange(after_reply_, {})();
    if (int err = std::exchange(fail_next_reply_, 0); err != 0) {
      errno = err;
      return -1;
    }
    return static_cast<ssize_t>(out.size());
  }

  static inline DirCacheFSTest *absl_nullable current_ = nullptr;
  absl::btree_map<uint64_t, Reply> replies_;
  uint64_t next_unique_ = 1;

 protected:
  // The requests Send has had an error for, in order: opcode and errno.
  std::vector<std::pair<uint32_t, int>> failed_requests_;
  // The mutations in flight when the last reply was written (Capture).
  size_t in_flight_at_reply_ = 0;
  // The errno the next reply's write fails with (0: none), as the kernel's
  // for a request it no longer waits for (ENOENT: interrupted or aborted;
  // fs/fuse/dev.c:fuse_dev_do_write, Linux v6.18). Capture still records
  // the reply.
  int fail_next_reply_ = 0;
  // Run once a reply is written, inside the handler (Capture), for a fault
  // that must strike after the request replied.
  absl::AnyInvocable<void()> after_reply_;

 private:
  // Messages "the kernel" queued for the next read of the device
  // (QueueInterrupt), which only SessionLoop's draining does. An empty one
  // is the device's end (QueueDeviceGone).
  std::deque<std::string> kernel_reads_;

  // The device stand-in, /dev/null, always polls readable, where /dev/fuse
  // polls readable only while a message is queued (fs/fuse/dev.c:
  // fuse_dev_poll, Linux v7.3-rc7). So a read of the empty queue is the
  // drain's EAGAIN, and a test whose SessionLoop::Run must end queues the
  // device's end: Run takes an EAGAIN of its own read as a message taken
  // back, and polls again (F1583).
  ssize_t ReadQueued(void *absl_nonnull buf, size_t size) {
    if (kernel_reads_.empty()) {
      errno = EAGAIN;
      return -1;
    }
    std::string msg = std::move(kernel_reads_.front());
    kernel_reads_.pop_front();
    if (msg.empty()) {
      errno = ENODEV;
      return -1;
    }
    const size_t n = std::min(size, msg.size());
    std::copy_n(msg.data(), n, static_cast<char *>(buf));
    return static_cast<ssize_t>(n);
  }

 protected:
  // A drop of the kernel's cached attributes (dcfs/kernel_cache.h) as the
  // test saw it when dcfs made it: of which inode, whether the request being
  // served had been replied to already, and how a GETATTR of the inode sent
  // right then was answered. dcfs serves one request at a time, so that
  // GETATTR stands for one the kernel sends once the drop has moved the
  // inode's attr_version: if the drop came before the change it covers, it
  // is answered with what the change has not changed yet, and the kernel
  // installs that (formal/kcache.tla's getattr_race; formal/README.md,
  // "Where the drop goes").
  struct SeenDrop {
    InodeId id = 0;
    bool after_reply = false;
    Reply getattr;
  };
  // Records each drop as a SeenDrop (WatchDrops).
  class DropWatch final : public KernelCache {
   public:
    explicit DropWatch(absl::AnyInvocable<SeenDrop(InodeId)> see)
        : see_(std::move(see)) {}
    absl::Status DropAttributes(uint64_t ino) override;
    std::vector<SeenDrop> drops;

   private:
    absl::AnyInvocable<SeenDrop(InodeId)> see_;
  };

  // From here to the end of the test, dcfs's drops go to a DropWatch.
  void WatchDrops() {
    drop_watch_ = std::make_unique<DropWatch>([this](InodeId id) {
      // Send takes each reply out as it returns, so a reply here is the
      // one of the request being served.
      bool after_reply = !replies_.empty();
      return SeenDrop{
          .id = id, .after_reply = after_reply, .getattr = Getattr(id).first};
    });
    ctx_.kernel_cache = drop_watch_.get();
  }

  // A GETATTR's answer with the access time left out (a GETATTR may itself
  // be what changes it: the held fills), as text.
  static std::string AnswerButAtime(const Reply &reply) {
    struct fuse_attr_out out{};
    if (reply.error != 0 || reply.payload.size() < sizeof(out)) {
      return absl::StrCat("error ", reply.error);
    }
    ReadBytes(reply.payload, out);
    const struct fuse_attr &a = out.attr;
    return absl::StrCat("timeout ", out.attr_valid, ".", out.attr_valid_nsec,
                        " ino ", a.ino, " size ", a.size, " blocks ", a.blocks,
                        " mtime ", a.mtime, ".", a.mtimensec, " ctime ",
                        a.ctime, ".", a.ctimensec, " mode ", a.mode, " nlink ",
                        a.nlink, " uid ", a.uid, " gid ", a.gid);
  }

  // Expects the drops since the last call to be of `ids`, each once in any
  // order, each made before its request's reply and after the change it
  // covers: a GETATTR at the drop was answered as one is now, after the
  // request (the access time aside).
  void ExpectDrops(const std::vector<InodeId> &ids) {
    std::vector<SeenDrop> drops = std::exchange(drop_watch_->drops, {});
    std::vector<InodeId> dropped;
    for (const SeenDrop &drop : drops) {
      SCOPED_TRACE(absl::StrCat("the drop of inode ", drop.id));
      dropped.push_back(drop.id);
      EXPECT_FALSE(drop.after_reply);
      EXPECT_EQ(AnswerButAtime(drop.getattr),
                AnswerButAtime(Getattr(drop.id).first));
    }
    EXPECT_THAT(dropped, ::testing::UnorderedElementsAreArray(ids));
  }

  // The inodes dropped since the last call, each drop expected before its
  // request's reply, for a request whose reply is an error made after its
  // change: what a GETATTR answers then is the error's cause, not checked.
  std::vector<InodeId> TakeDropsBeforeReply() {
    std::vector<InodeId> dropped;
    for (const SeenDrop &drop : std::exchange(drop_watch_->drops, {})) {
      EXPECT_FALSE(drop.after_reply) << "the drop of inode " << drop.id;
      dropped.push_back(drop.id);
    }
    return dropped;
  }

  // Sets the access and modification times of the source's `rel` to one
  // long past, on the backing, so that a change moves them whatever the
  // clock's granularity: ExpectDrops then tells a GETATTR before the change
  // from one after it by more than the ctime, which a coarse clock may
  // leave in the setup's tick.
  void MakeOld(std::string_view rel) {
    // chosen: a time well before any test runs.
    constexpr struct timespec kOld = {.tv_sec = 1000000, .tv_nsec = 0};
    struct timespec times[2] = {kOld, kOld};
    EXPECT_THAT(
        BackingUtimensat(DirFd::Cwd(), Path(rel), times, AT_SYMLINK_NOFOLLOW),
        ::absl_testing::IsOk());
  }

  // The pid requests come from, when not PidOf their caller (Send).
  std::optional<pid_t> request_pid_;
  // PidOf's.
  absl::flat_hash_map<uid_t, std::unique_ptr<CallerThread>> callers_;
  // WatchDrops's, if called.
  std::unique_ptr<DropWatch> drop_watch_;
  // The unique of the next request Send() sends.
  uint64_t NextUnique() const { return next_unique_; }
  size_t KernelReadsLeft() const { return kernel_reads_.size(); }
  // The reply to request `unique`, served by something other than Send()
  // (SessionLoop::Run); error -EIO if none came.
  Reply TakeReply(uint64_t unique) {
    auto it = replies_.find(unique);
    if (it == replies_.end()) return Reply{.error = -EIO};
    Reply reply = std::move(it->second);
    replies_.erase(it);
    return reply;
  }
  // Queues a request message for "the kernel" to hand out, from `uid` and
  // `gid`; its unique.
  uint64_t QueueRequest(uint32_t opcode, uint64_t nodeid, std::string_view body,
                        uid_t uid = 0, gid_t gid = 0) {
    uint64_t unique = next_unique_++;
    kernel_reads_.push_back(
        RequestMessage(unique, opcode, nodeid, body, uid, gid));
    return unique;
  }
  bool KernelReadsEmpty() const { return kernel_reads_.empty(); }
  // Queues the device's end, as an unmount makes it: the read's ENODEV,
  // on which SessionLoop::Run returns OK.
  void QueueDeviceGone() { kernel_reads_.emplace_back(); }
  // Queues the FUSE_INTERRUPT the kernel sends for request `unique` (its
  // caller got a signal).
  // A session over `fs` (Start's, or a second one), its requests served by
  // `handler` (else by a FuseDispatch of `fs`'s, as the daemon's); null on
  // failure. `fs` registers passthrough files on its device, as main.cc
  // sets it.
  TestSession *absl_nullable NewSession(
      DirCacheFS *absl_nonnull fs,
      RequestHandler *absl_nullable handler = nullptr) {
    TestSession *absl_nullable se =
        AddSession(handler != nullptr ? *handler : Dispatch(fs));
    if (se == nullptr) return nullptr;
    fs->set_device(se->device);
    return se;
  }

  // Queues the FUSE_INIT the kernel sends when it mounts, offering `flags`
  // and `flags2` (read only with FUSE_INIT_EXT in `flags`).
  void QueueInit(uint32_t flags = FUSE_POSIX_ACL | FUSE_DONT_MASK |
                                  FUSE_HANDLE_KILLPRIV_V2,
                 uint32_t flags2 = 0) {
    struct fuse_init_in in = {};
    in.major = FUSE_KERNEL_VERSION;
    in.minor = FUSE_KERNEL_MINOR_VERSION;
    in.flags = flags;
    in.flags2 = flags2;
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
    hdr.opcode = FUSE_INIT;
    hdr.unique = next_unique_++;
    AppendBytes(msg, hdr);
    AppendBytes(msg, in);
    kernel_reads_.push_back(std::move(msg));
  }

  void QueueInterrupt(uint64_t unique) {
    struct fuse_interrupt_in in = {};
    in.unique = unique;
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
    hdr.opcode = FUSE_INTERRUPT;
    hdr.unique = next_unique_++;
    AppendBytes(msg, hdr);
    AppendBytes(msg, in);
    kernel_reads_.push_back(std::move(msg));
  }
};

// Records the `unique` each request began with.
class UniqueRecorder final : public ProtocolEvents {
 public:
  void RequestBegin(Context &, const ProtocolRequest &request) override;
  void CheckRequestBegin(Context &, const Bookkeeping &,
                         const ProtocolRequest &request) override;
  std::vector<uint64_t> begun;
  std::vector<uint64_t> checked;
};

// A getattr of `id` whose cached attributes are unknown: the request that
// reopens it by handle (FreshAttr) and, failing, refreshes nothing.
void ExpectKeptUnknown(Context &ctx, InodeId id, InodeId dir,
                       std::string_view name);

// Collects every log line, VLOG lines included, with its severity while it
// lives (the lines a daemon would write to stderr at --stderrthreshold=0
// --v=N).
class AllLogCapture : public absl::LogSink {
 public:
  AllLogCapture() { absl::AddLogSink(this); }
  AllLogCapture(const AllLogCapture &) = delete;
  AllLogCapture &operator=(const AllLogCapture &) = delete;
  AllLogCapture(AllLogCapture &&) = delete;
  AllLogCapture &operator=(AllLogCapture &&) = delete;
  ~AllLogCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override;
  // How many lines at `min` or above contain `text` (all if empty).
  int Count(absl::LogSeverity min, std::string_view text = "") const {
    return static_cast<int>(absl::c_count_if(lines, [&](const auto &line) {
      return line.first >= min && absl::StrContains(line.second, text);
    }));
  }
  std::string Dump() const {
    std::string out;
    for (const auto &line : lines) {
      absl::StrAppend(&out, absl::LogSeverityName(line.first), " ", line.second,
                      "\n");
    }
    return out;
  }
  std::vector<std::pair<absl::LogSeverity, std::string>> lines;
};

// The number of rows in `inodes`.
absl::StatusOr<int64_t> InodeRows(sqlite3::Connection &db);

// Sets the global verbosity (--v) for the test's scope.
class ScopedVerbosity {
 public:
  explicit ScopedVerbosity(int level)
      : saved_(absl::SetGlobalVLogLevel(level)) {}
  ScopedVerbosity(const ScopedVerbosity &) = delete;
  ScopedVerbosity &operator=(const ScopedVerbosity &) = delete;
  ScopedVerbosity(ScopedVerbosity &&) = delete;
  ScopedVerbosity &operator=(ScopedVerbosity &&) = delete;
  ~ScopedVerbosity() { absl::SetGlobalVLogLevel(saved_); }

 private:
  int saved_;
};

// Collects the log lines at WARNING and above while it lives, and those at
// ERROR and above in `errors` too.
class WarningCapture : public absl::LogSink {
 public:
  WarningCapture() { absl::AddLogSink(this); }
  WarningCapture(const WarningCapture &) = delete;
  WarningCapture &operator=(const WarningCapture &) = delete;
  WarningCapture(WarningCapture &&) = delete;
  WarningCapture &operator=(WarningCapture &&) = delete;
  ~WarningCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override;
  std::vector<std::string> lines;
  std::vector<std::string> errors;
};

// Records the inodes whose kernel attributes dcfs drops
// (dcfs/kernel_cache.h), answering each drop with `result`.
class FakeKernelCache final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override;

  std::vector<uint64_t> dropped;
  absl::Status result = absl::OkStatus();
};

absl::Status SetImmutable(const std::string &path, bool immutable);

// Sets path's atime and mtime (seconds before now), a symlink's own.
void SetTimes(const std::string &path, int64_t atime_ago, int64_t mtime_ago);

// How old MakeOldFileAt makes a file's access and modification times: more
// than a day, so that any read moves the access time under relatime
// (fs/inode.c:relatime_need_update, Linux v7.3-rc7).
inline constexpr int64_t kOldAtimeAgo = int64_t{2} * 24 * 60 * 60;

inline constexpr int64_t kOldMtimeAgo = int64_t{3} * 24 * 60 * 60;

// A file at `path` with contents, its atime two days old and its mtime
// three.
void MakeOldFileAt(const std::string &path);

// The access time of `path` on the backing filesystem (a symlink's own).
absl::Time BackingAtime(const std::string &path);

// Reads a byte of `path` through a descriptor of its own opened with
// `flags`: what a passthrough read does to the backing inode.
void ReadBacking(const std::string &path, int flags = O_RDONLY);

// Matches SharedFileOf's result: a shared backing file that counts `refs`
// opens, `writable_refs` of them writable.
inline auto SharedFileCounting(int refs, int writable_refs) {
  return ::testing::Optional(
      ::testing::AllOf(::testing::Field(&Bookkeeping::SharedFile::refs, refs),
                       ::testing::Field(&Bookkeeping::SharedFile::writable_refs,
                                        writable_refs)));
}

// Counts every backing call announced (ProtocolEvents::BackingCall): each is
// a call that can reach the backing device.
class BackingCalls final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override;
  std::vector<std::string> calls;
};

// Runs `then(n)` when the backing call `what` is announced for the n-th time,
// from 1, before it is made.
class AtBackingCall final : public ProtocolEvents {
 public:
  AtBackingCall(std::string_view what, absl::AnyInvocable<void(int)> then)
      : what_(what), then_(std::move(then)) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override;
  int count() const { return count_; }

 private:
  std::string what_;
  int count_ = 0;
  absl::AnyInvocable<void(int)> then_;
};

Stats StatsIn(const Reply &reply);

// A statx hook (StatxHook) that fails every statx from the first one at
// which `done` holds (a check of the backing that makes no statx of its
// own), after letting `let_through` such statxes pass, so that a
// mutation's phase 2 reaches the backing and what follows it fails.
template <typename Done>
struct FailingStatxes {
  Done done;
  int let_through = 0;
  bool failing = false;
  void operator()() {
    if (!failing && done()) {
      if (let_through > 0) {
        --let_through;
      } else {
        failing = true;
      }
    }
    if (failing) StatxFailure() = EIO;
    StatxHook() = *this;
  }
};

template <typename Done>
FailingStatxes<Done> FailEveryStatxFrom(Done done, int let_through = 0) {
  return {.done = std::move(done), .let_through = let_through};
}

// The descriptors this process has open.
int OpenFdCount();

// The names in the directory at `path`, in the order of its getdents64.
absl::StatusOr<std::vector<std::string>> InDirectoryOrder(
    std::string_view path);

// The names in `dir` on the backing that dcfs gave removed files.
absl::StatusOr<std::vector<std::string>> HiddenIn(const std::string &dir);

// Makes the next COMMIT of the cache's connection fail, from the next statx
// on: a commit hook's nonzero return turns the COMMIT into a ROLLBACK
// (https://sqlite.org/c3ref/commit_hook.html), as a COMMIT that fails
// does. Armed at the next statx, which for an unlink or rename of a name
// the kernel looked up is HoldForRemoval's, after phase 1 committed, so the
// commit that fails is phase 3's. The caller removes the hook.
void FailCommitsFromTheNextStatx();

// Matches a StartRun that recovered the mutation's rows `inodes` matches.
template <typename Inodes>
auto Recovers(Inodes inodes) {
  return ::absl_testing::IsOkAndHolds(
      ::testing::Field(&RowsToRecover::mutated, inodes));
}

// A version 2 file capability (struct vfs_cap_data, little-endian:
// VFS_CAP_REVISION_2, then CAP_NET_RAW permitted), as setcap writes it.
inline constexpr uint8_t kFileCapability[] = {0, 0, 0, 2, 0, 0x20, 0, 0, 0, 0,
                                              0, 0, 0, 0, 0, 0,    0, 0, 0, 0};

// A buffer far bigger than any xattr of these tests, for a client that "asks
// again" after a race, or asks big enough in the first place.
inline constexpr size_t kRoomyXattrBuffer = 64;

// The harness's interruption source: the request being served is
// interrupted from the `at`-th interruption point on (0: never), counting
// from when the test set it.
class FakeInterrupts final : public Interrupts {
 public:
  bool Interrupted() override;
  bool Killed() override;
  int at = 0;
  int checkpoints = 0;
  bool deadly = false;
};

// The mode a traced crash's chmod gives a directory.
inline constexpr mode_t kOwnerOnly = 0700;

// Counts one kind of ProtocolEvents::BackingCall.
class CountBackingCalls final : public ProtocolEvents {
 public:
  explicit CountBackingCalls(std::string_view what) : what_(what) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*site*/) override;
  int count = 0;

 private:
  std::string what_;
};

// Records the lifetime steps with their argument.
class LifetimeSteps : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino, LifetimeStep step, uint64_t arg,
                       LifetimeFn) override;
  std::vector<std::pair<LifetimeStep, uint64_t>> steps;
};

inline constexpr uint32_t kNotATimeNanoseconds = kNanosPerSecond;

std::string FuseBody(const auto &in, std::string_view tail = "") {
  std::string body(reinterpret_cast<const char *>(&in), sizeof(in));
  body.append(tail);
  return body;
}

// A FUSE_MKDIR body for a 0755 directory `name`.
std::string MkdirBody(std::string_view name);

// An NFSv4 ACL as system.nfs4_acl has it: the owner reads and writes, each of
// `refused`, users by number, may not read, the group and all others may.
std::string Nfs4AclRefusing(const std::vector<int> &refused);

// What an ioctl answered the caller: the reply's error if the request
// failed, else its fuse_ioctl_out's result (0, or a backing's -errno that
// came with its buffer: fs/fuse/ioctl.c:fuse_do_ioctl returns it).
int IoctlResult(const Reply &reply);

// Arms FsIoctl() for `cmd` until the returned cleanup runs.
[[nodiscard]] inline auto ProbeIoctl(uint32_t cmd, int err = 0) {
  FsIoctl() = {.enabled = true, .cmd = cmd, .err = err};
  return absl::Cleanup([] { FsIoctl() = {}; });
}

// `request`, by a root that dropped `cap`, served by a daemon that holds it.
// A forged request carries the harness's pid, whose /proc status is this (the
// main) thread's (FuseRequest::CallerWithItsCapabilities), so this thread
// takes `cap` out of its effective set around the request, which a thread
// made before that drop serves with the set it was made with (clone(2)
// copies the creator's credentials): what the backing call carries is then
// the caller's, not the daemon's.
// What `request` returns, the Reply or more, run on that thread.
template <typename Request>
std::invoke_result_t<Request &> AsRootWithout(int cap, Request request) {
  std::invoke_result_t<Request &> reply;
  absl::Notification dropped;
  std::thread daemon(
      [&dropped, &request](std::invoke_result_t<Request &> *absl_nonnull out) {
        dropped.WaitForNotification();
        *out = request();
      },
      &reply);
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  CHECK_OK(sets);
  syscalls::CapabilitySets without = *sets;
  without.effective = Without(without.effective, cap);
  CHECK_OK(syscalls::capset(without));
  dropped.Notify();
  daemon.join();
  EXPECT_THAT(syscalls::capset(*sets), ::absl_testing::IsOk());
  return reply;
}

// Counts what a request does again: the resolves of each name an unlink or
// a rename resolves (one more after each refused phase 1, in the code that
// had one), the populations of a directory, and the requests.
class RetryCounter final : public ProtocolEvents {
 public:
  void RequestBegin(Context &, const ProtocolRequest &) override { ++requests; }
  void NameResolved(Context &ctx, Ino parent, std::string_view name,
                    bool present) override;
  void PopulateStarted(Context &, Ino) override { ++populations; }
  int requests = 0;
  std::vector<std::string> resolved;
  int populations = 0;
};

// A mutation of `dir` that begins and ends once its population has taken
// its snapshot, so that the listing cannot be recorded (the guard moved).
class MutateWhilePopulating : public ProtocolEvents {
 public:
  explicit MutateWhilePopulating(bool every_time = false)
      : every_time_(every_time) {}
  void PopulateStarted(Context &ctx, Ino dir) override;

 private:
  bool every_time_;
  bool done_ = false;
};

// A change of the directory that begins and ends between the probe of a name
// and its record.
class MutateAfterTheProbe : public ProtocolEvents {
 public:
  void ResolveProbed(Context &ctx, Ino parent, std::string_view name,
                     const NameProbe &probe) override;
};

// Counts the Destroys begun (ProtocolEvents::CheckDestroying).
class DestroyCounter final : public ProtocolEvents {
 public:
  void CheckDestroying(Context &ctx, const Bookkeeping &book) override;
  int destroying = 0;
};

// An interruption source that is pending once its test says so.
class SweepInterrupts final : public Interrupts {
 public:
  bool Interrupted() override;
  bool pending = false;
};

// Whether the backing has an entry at `path`, by fstatat, not statx.
bool BackingHas(const std::string &path);

// A name long enough (about 45 bytes) that 1,200 of them take more than
// one getdents64 buffer of 64 KiB.
std::string LongName(int i);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_DIR_CACHE_FS_TEST_FIXTURE_H_
