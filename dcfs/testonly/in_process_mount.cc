// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/in_process_mount.h"

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_* macros)

#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "dcfs/backing.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_dispatch.h"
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

// Serves the mount until its device is gone; calls `mounted` once it is there,
// and tells `progress` what it serves.
absl::Status Serve(SourceClones clones, const std::string &mountpoint,
                   const std::string &cache_db,
                   absl::FunctionRef<void()> mounted, ServedProgress &progress,
                   BetweenJobs &jobs) {
  FileDescriptor root = std::move(clones.serving);
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = cache_db}.Open());
  MountFds mounts;
  mounts.SetNoAtime(std::move(clones.no_atime), std::move(clones.id_map));
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  ASSIGN_OR_RETURN(ProcDir proc, ProcDir::Open());
  ASSIGN_OR_RETURN(ctx.overflow_ids, proc.ReadOverflowIds());
  ASSIGN_OR_RETURN(RootIdentity identity, ProbeRoot(ctx, root));
  RETURN_IF_ERROR(Migrate(db, identity));
  RETURN_IF_ERROR(Startup(ctx, std::move(root), "boot", /*mount_id=*/1));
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
  ASSIGN_OR_RETURN(device,
                   BackingOpenat(DirFd::kCwd, kFuseDevice, O_RDWR | O_CLOEXEC));
  std::string data = FuseMountData(options, syscalls::FuseDeviceOption(device),
                                   syscalls::getuid(), syscalls::getgid());
  std::string type(kFuseMountType);
  RETURN_IF_ERROR(
      BackingMount("in-process", mountpoint, type.c_str(), 0, data.c_str()));
  mounted();
  TerminationFlag termination;  // no handler sets it
  fs.set_device(device);
  DeviceMessageSource messages(device);
  DeviceReplySink replies(device);
  FuseDispatch dispatch(fs);
  SessionLoop loop(messages, ctx.request_unique, replies, dispatch,
                   termination);
  ctx.interrupts = &loop;
  ctx.kernel_cache = &loop;
  absl::Status served = loop.Run();
  ctx.interrupts = &NoInterrupts();
  ctx.kernel_cache = &NoKernelCache();
  Observe(ctx, &NoProtocolEvents());
  return served;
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
  std::unique_ptr<InProcessMount> mount(
      new InProcessMount(std::move(mountpoint)));
  mount->thread_ = std::thread([raw = mount.get(), from = std::move(clones),
                                cache = std::move(cache_db)]() mutable {
    raw->served_ = Serve(
        std::move(from), raw->mountpoint_, cache,
        [raw] {
          raw->mounted_ = true;
          raw->up_.Notify();
        },
        raw->progress_, raw->jobs_);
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
