// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/in_process_mount.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_* macros)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/fusectl.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "dcfs/backing.h"
#include "dcfs/cache_mark.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/held_mounts.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "fusewire/fuse_mount.h"
#include "fusewire/interrupts.h"
#include "fusewire/kernel_cache.h"
#include "fusewire/proc_dir.h"
#include "fusewire/session_loop.h"

namespace dcfs {
namespace {

// Tells `progress` what the serving thread does.
class ProgressObserver final : public ProtocolEvents {
 public:
  ProgressObserver(ServedProgress &progress, BetweenJobs &jobs)
      : progress_(progress), jobs_(jobs) {}

  void CheckRequestBegin(Context &ctx, const Bookkeeping &fs,
                         const ProtocolRequest & /*request*/) override {
    progress_.Begun();
    jobs_.RunIfPosted(ctx, fs);
  }
  void CheckRequestEnd(Context & /*ctx*/, const Bookkeeping &fs,
                       const ProtocolRequest & /*request*/) override {
    progress_.Ended(fs.LookupEntries());
  }
  void FileOpened(Context & /*ctx*/, Ino /*id*/, int /*flags*/, bool /*shared*/,
                  const absl::Status &status,
                  const SharedFd & /*after*/) override {
    if (status.ok()) progress_.Opened();
  }
  void FileReleased(Context & /*ctx*/, Ino /*id*/, bool /*writable*/,
                    const SharedFd & /*after*/) override {
    progress_.Released();
  }
  void DaemonWorked(Context & /*ctx*/, bool work_left) override {
    progress_.Worked(work_left);
  }

 private:
  ServedProgress &progress_;
  BetweenJobs &jobs_;
};

absl::StatusOr<bool> IsMissing(const std::string &path) {
  absl::Status found = BackingFstatat(DirFd::kCwd, path).status();
  if (StatusToErrno(found) == ENOENT) return true;
  RETURN_IF_ERROR(found);
  return false;
}

// Every run of a test has the same hidden names.
absl::StatusOr<HiddenNameKey> NewKey() { return HiddenNameKey(); }

// Has the new notes `path` say that a run on an earlier boot was there. Else
// dcfs cannot tell that no run on this boot left names that the cache knows
// nothing of, and asks the server about each file with several names every time
// (HiddenNameNotes::Before::cache_missed_removals).
absl::Status NoteAnEarlierBoot(const std::string &path) {
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = path}.Open());
  ASSIGN_OR_RETURN(HiddenNameNotes notes,
                   HiddenNameNotes::Open(std::move(db), NewKey));
  RETURN_IF_ERROR(notes.BeginRun("an earlier boot", std::nullopt).status());
  return notes.Close();
}

// Serves the mount until its device is gone; calls `mounted` once it is there,
// and tells `progress` what it serves.
absl::Status Serve(SourceClones clones, FileDescriptor mount_stats,
                   const std::string &mountpoint, const std::string &cache_db,
                   absl::FunctionRef<void()> mounted, ServedProgress &progress,
                   BetweenJobs &jobs, TerminationFlag &dies) {
  FileDescriptor root = std::move(clones.serving);
  sqlite3::ConnectionFactory database = {.path = cache_db, .only_user = true};
  ASSIGN_OR_RETURN(sqlite3::Connection db, database.Open());
  MountFds mounts;
  mounts.SetNoAtime(std::move(clones.no_atime), std::move(clones.id_map));
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  ASSIGN_OR_RETURN(ProcDir proc, ProcDir::Open());
  ASSIGN_OR_RETURN(ctx.overflow_ids, proc.ReadOverflowIds());
  ASSIGN_OR_RETURN(RootIdentity identity, ProbeRoot(ctx, root));
  // As main.cc has it: without it the next start would believe no file's row.
  std::string_view name = cache_db;
  name.remove_prefix(name.rfind('/') + 1);
  std::string_view directory = cache_db;
  directory.remove_suffix(name.size());
  ASSIGN_OR_RETURN(FileDescriptor cache_dir,
                   BackingOpenat(DirFd::kCwd, directory,
                                 O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  CacheMark mark(std::move(cache_dir), name);
  ctx.mark = &mark;
  RETURN_IF_ERROR(Migrate(db, identity, StartFacts{.mark = &mark}));
  constexpr std::string_view kBootId = "boot";
  // For NFS alone, whose server forgets a file with its last name.
  if (identity.source.kind == SourceIdentity::Kind::kNfs) {
    // Beside the cache's, as the daemon's.
    std::string path = absl::StrCat(directory, HiddenNameNotesFor(name));
    ASSIGN_OR_RETURN(bool is_new, IsMissing(path));
    if (is_new) RETURN_IF_ERROR(NoteAnEarlierBoot(path));
    ASSIGN_OR_RETURN(sqlite3::Connection notes,
                     sqlite3::ConnectionFactory{.path = path}.Open());
    ASSIGN_OR_RETURN(ctx.hidden_files,
                     HiddenFiles::Open(std::move(notes), kBootId,
                                       std::move(mount_stats), NewKey));
  }
  ASSIGN_OR_RETURN(FileDescriptor fusectl, MountFusectl());
  ASSIGN_OR_RETURN(std::vector<DeadConnection> dead_connections,
                   LiveDeadConnections(db, fusectl));
  RETURN_IF_ERROR(Startup(ctx, std::move(root), kBootId,
                          /*mount_id=*/1,
                          /*dead_connection_lives=*/!dead_connections.empty()));
  std::vector<std::string> options = {std::string(kDefaultPermissions),
                                      std::string(kAllowOther)};
  // As a daemon has, whose limit of descriptors main.cc raises: by default a
  // process with a small one holds none.
  constexpr size_t kMaxHeldFds = 1024;
  FileDescriptor device;
  ProgressObserver observer(progress, jobs);
  Observe(ctx, &observer);
  DirCacheFS fs(ctx,
                {.max_held_fds = kMaxHeldFds,
                 .mount_options = options,
                 .backing_stack_depth = {},
                 .proc_dir = proc},
                ctx.dirty.moved_at);
  fs.KeepForDeadConnections(std::move(dead_connections), fusectl);
  ASSIGN_OR_RETURN(device,
                   BackingOpenat(DirFd::kCwd, kFuseDevice, O_RDWR | O_CLOEXEC));
  std::string data = FuseMountData(options, syscalls::FuseDeviceOption(device),
                                   syscalls::getuid(), syscalls::getgid());
  std::string type(kFuseMountType);
  RETURN_IF_ERROR(
      BackingMount("in-process", mountpoint, type.c_str(), 0, data.c_str()));
  // Without a request, which nobody serves yet.
  ASSIGN_OR_RETURN(
      struct statx mounted_at,
      BackingStatx(DirFd::kCwd, mountpoint, AT_STATX_DONT_SYNC, STATX_TYPE));
  uint32_t connection = mounted_at.stx_dev_minor;
  RETURN_IF_ERROR(db.Transaction([&] { return AddHeldMount(db, connection); },
                                 sqlite3::Durability::kSync));
  fs.NoteOwnConnection(connection);
  mounted();
  fs.set_device(device);
  DeviceMessageSource messages(device);
  DeviceReplySink replies(device);
  FuseDispatch dispatch(fs);
  SessionLoop loop(messages, ctx.request_unique, replies, dispatch, dies, proc);
  loop.AddOnReadable(fs.DeadConnectionEvents(),
                     [&fs] { fs.OnDeadConnectionEvents(); });
  loop.SetEndCheck([&fs] {
    fs.CheckDeadConnections();
    return fs.CacheFailure();
  });
  ctx.interrupts = &loop;
  ctx.kernel_cache = &loop;
  absl::Status served = loop.Run();
  ctx.interrupts = &NoInterrupts();
  ctx.kernel_cache = &NoKernelCache();
  if (dies.IsSet()) {
    Observe(ctx, &NoProtocolEvents());
    return served;
  }
  // As the daemon stops (main.cc). The device ends only with its superblock:
  // no test aborts the connection.
  if (loop.DeviceGone()) fs.NoteMountGone();
  loop.Finish();
  Observe(ctx, &NoProtocolEvents());
  RETURN_IF_ERROR(served);
  // Not an error of the test's: a RELEASE that the unmount dropped leaves its
  // file held where the answer whether a program has it may wait for a server
  // (DirCacheFS::EndOpensNoProgramHas).
  LogIfFailed(FinishRun(ctx, connection),
              "the next start will recover the dirty set");
  return db.Close();
}

}  // namespace

absl::StatusOr<std::unique_ptr<InProcessMount>> InProcessMount::Start(
    const std::string &source, std::string mountpoint, std::string cache_db) {
  // On this thread, as the daemon does on its main one: it opens files below
  // /proc/thread-self. The last thread of a process to end drops its own such
  // names after it has woken the process's parent (kernel/exit.c:release_task;
  // Read, not pinned: a UML guest may hang at a test's end), which before
  // Linux 7.1 waits for them without a sleep, for ever where time stands still
  // meanwhile (F3191).
  ASSIGN_OR_RETURN(
      FileDescriptor opened,
      BackingOpenat(DirFd::kCwd, source, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  ASSIGN_OR_RETURN(SourceClones clones, CloneSourceToServe(opened));
  // Whatever SOURCE is: to ask that here would be one more request to a server.
  ASSIGN_OR_RETURN(FileDescriptor mount_stats, OpenMountStats(opened));
  std::unique_ptr<InProcessMount> mount(
      new InProcessMount(std::move(mountpoint)));
  mount->thread_ = std::thread([raw = mount.get(), from = std::move(clones),
                                stats = std::move(mount_stats),
                                cache = std::move(cache_db)]() mutable {
    raw->served_ = Serve(
        std::move(from), std::move(stats), raw->mountpoint_, cache,
        [raw] {
          raw->mounted_ = true;
          raw->up_.Notify();
        },
        raw->progress_, raw->jobs_, raw->dies_);
    if (!raw->mounted_) raw->up_.Notify();
  });
  mount->up_.WaitForNotification();
  if (mount->mounted_) return mount;
  mount->thread_.join();
  return mount->served_;
}

absl::Status InProcessMount::Between(BetweenJob job) {
  jobs_.Post(std::move(job));
  // The answer does not matter: the request's begin runs the job.
  absl::Status asked = syscalls::statfs(mountpoint_).status();
  if (!asked.ok() && jobs_.Withdraw()) return asked;
  return jobs_.AwaitDone();
}

absl::Status InProcessMount::AdvanceClock(absl::Duration ahead) {
  return Between([ahead](Context &ctx, const Bookkeeping &) {
    ctx.now = [ahead] {
      auto at = FileClockNow();
      if (at.ok()) at = *at + ahead;
      return at;
    };
    return absl::OkStatus();
  });
}

absl::Status InProcessMount::RestoreClock() {
  return Between([](Context &ctx, const Bookkeeping &) {
    ctx.now = FileClockNow;
    return absl::OkStatus();
  });
}

absl::Status InProcessMount::Die() {
  RETURN_IF_ERROR(Between([this](Context &, const Bookkeeping &) {
    dies_.Set();
    return absl::OkStatus();
  }));
  thread_.join();
  return served_;
}

absl::Status InProcessMount::Stop() {
  absl::Status result = BackingUmount2(mountpoint_, 0);
  // Busy: what holds it is an error of the test's, and the thread ends all the
  // same once that lets go.
  if (!result.ok()) result.Update(BackingUmount2(mountpoint_, MNT_DETACH));
  if (thread_.joinable()) {
    thread_.join();
    result.Update(served_);
  }
  return result;
}

InProcessMount::~InProcessMount() {
  if (!thread_.joinable()) return;
  // A test that ended early may have left something open there.
  BackingUmount2(mountpoint_, MNT_DETACH).IgnoreError();
  thread_.join();
}

}  // namespace dcfs
