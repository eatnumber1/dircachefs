// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dead_connections.h"

#include <sys/inotify.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sorted_keys.h"

namespace dcfs {

namespace {

// Row F1630: forgets the held_mounts row of the gone FUSE connection
// `number`. A failure leaves the row for the next start to look at again
// (main.cc's LiveDeadConnections; at worst it keeps that start's files
// unknown for a while), so it is logged only.
void ForgetHeldMount(sqlite3::Connection &db, uint32_t number) {
  if (absl::Status removed = RemoveHeldMount(db, number); !removed.ok()) {
    LOG(WARNING) << "could not forget FUSE connection " << number
                 << " (the next start looks at it again): " << removed;
  }
}

void DropDeadHold(Context &ctx, const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  ctx.dead_held.erase(id);
}

void RestoreDeadHold(Context &ctx, const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  ctx.dead_held.insert(id);
}

}  // namespace

void DeadConnections::Track(std::vector<DeadConnection> connections,
                            const FileDescriptor &fusectl, bool names_wait) {
  if (ctx_.dead_held.empty() && !ctx_.files_unseen && !names_wait) {
    // Nothing to let go at their going (StartRun kept no file: none was
    // open or written and unforgotten when those runs ended, or the machine
    // has rebooted since), so nothing is tracked, and their rows go now. (A
    // program's mapping alone keeps its file's written hold to the start,
    // which keeps the file: row F3014.)
    for (const DeadConnection &connection : connections) {
      ForgetHeldMount(ctx_.db, connection.number);
    }
    return;
  }
  connections_ = std::move(connections);
  connections_dir_ = &fusectl;
  LOG(INFO) << connections_.size()
            << " FUSE connection(s) of earlier runs of this cache live on: "
            << (ctx_.files_unseen
                    ? "every file stays unknown until they go, as not all "
                      "that were open when they ended are recorded"
                    : absl::StrCat(ctx_.dead_held.size(),
                                   " file(s) open when they ended stay "
                                   "unknown until they go"));
  // A wake-up source only: on a kernel that sends no IN_DELETE (6.12), or
  // with no watch, the next request's wake-up looks all the same.
  absl::StatusOr<FileDescriptor> events = syscalls::inotify_init1(IN_NONBLOCK);
  absl::StatusOr<int> watch =
      events.ok()
          ? syscalls::inotify_add_watch(*events, ProcFdPath(fusectl), IN_DELETE)
          : absl::StatusOr<int>(events.status());
  if (!watch.ok()) {
    LOG(WARNING) << "cannot watch dcfs's fusectl mount for the end of a dead "
                    "connection (each request still looks): "
                 << watch.status();
    return;
  }
  events_ = *std::move(events);
}

void DeadConnections::OnEvents() {
  // What the events name is looked up by number and inode at the end check
  // (LookAgain), so they are read and dropped. inotify(7) needs
  // room for one event only; a page holds many.
  constexpr size_t kEventBytes = 4096;
  alignas(inotify_event) char buf[kEventBytes];
  // Until EAGAIN: the descriptor is non-blocking.
  absl::StatusOr<size_t> read = 0;
  while (read.ok()) read = ReadInotifyEvents(events_, buf, sizeof(buf));
  LogIfFailed(OkIfErrno(read.status(), EAGAIN),
              "could not read the events of FUSE connections that end (each "
              "request still looks)");
}

bool DeadConnections::LookAgain() {
  std::erase_if(connections_, [&](const DeadConnection &connection) {
    if (ConnectionLives(*connections_dir_, connection, own_connection_)) {
      return false;
    }
    LOG(INFO) << "FUSE connection " << connection.number
              << " of an earlier run of this cache is gone";
    // A number this run's mount got names this run's own row now.
    if (own_connection_ != connection.number) {
      ForgetHeldMount(ctx_.db, connection.number);
    }
    return true;
  });
  return connections_.empty();
}

void DeadConnections::LetGo(Request &request,
                            absl::FunctionRef<bool(InodeId)> holds) {
  // DeadGone (formal/dcfs_steps.tla): every open and mapping of the dead
  // mounts has ended. Which connection held which file is not recorded, so
  // the kept files wait for the last connection: a conservative stand-in
  // for the model's single file's `dlive` (its DeadConnectionMayLive),
  // whose DeadEnd steps may all come after this check
  // (DeadConnectionTest.NothingIsClosedUntilTheLastConnectionGoes).
  for (InodeId id : SortedKeys(ctx_.dead_held)) {
    AnswerMark mark(ctx_.answers, id);
    DropDeadHold(ctx_, mark, id);
    // Its row, a mutation's, is one a sync point can clear now, and so one
    // that drives it (row F3020).
    NoteMutationRow(ctx_);
    // The model's DeadGone advances F's guard (`fm.seq`): a sync point
    // whose syncfs began before the dead mount's last writes must not clear
    // the row, nor a fill that read before them record. Here no test can
    // tell it from its absence: a sync point (SyncBacking, BeginSync to
    // ClearDirty) and a fill (BeginFill to its record) each run whole on
    // the loop's one thread, never across this end check. It keeps the
    // code's steps the model's.
    AdvanceGuard(ctx_, id);
    // Held by this run now: the row's mark is that hold's, and its last
    // release records and ends it; or written by this run: its written
    // hold's, which the kernel's last FORGET ends (formal/dcfs_steps.tla,
    // DeadGone).
    if (holds(id)) continue;
    // A remaining row is a mutation's (RecoverDirty, SyncBacking), so
    // LateClose ends its hold without a backing read. If the row is gone,
    // there are no cached attributes to answer with across a source call.
    if (absl::Status closed = LateClose(ctx_, request, id, /*rebooted=*/false);
        !closed.ok()) {
      // Kept, so the late close is tried again at the next end check and
      // the file stays unknown meanwhile; said once.
      RestoreDeadHold(ctx_, mark, id);
      LOG_IF(WARNING, late_close_warned_.insert(id).second)
          << "the late close of inode " << id
          << ", kept for a dead connection, failed (tried again at each "
             "request, logged once): "
          << closed;
    }
  }
  if (!ctx_.dead_held.empty()) return;
  LOG(INFO) << "every dead connection of this cache is gone; the files they "
               "held are closed";
  connections_dir_ = nullptr;
  events_ = FileDescriptor();
  ctx_.events->DeadConnectionsGone(ctx_);
}

}  // namespace dcfs
