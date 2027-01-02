// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The read of a file's attributes into the cache
// (dcfs/backing.cc:RefreshAttrsFromFd, as it is, with FillAttrs, WriteAttrs and
// MayStoreUnseen), for crux-llvm, over the stubs of the metadata cache and of
// the statx (cache_stubs.cc).
//
// Proved, for every inode id, any size, link count, mode and change time that
// the statx answers, and every failure of the statx, of a statement, or of the
// begin or commit of a transaction:
// - the cache takes for current no attributes of a file that the kernel may
//   store to unseen, of a removed file, or whose times are no times: in no
//   state that a power cut may leave either;
// - nothing is recorded where a mutation came between: the snapshot is taken
//   before the statx, and CanFill is asked in the transaction that records;
// - an error leaves the row as it was, and OK means recorded where that is
//   allowed;
// - on NFS (ON_NFS), the same of what is left of the statx without dcfs's own
//   hidden names (SettleStat), which is all that is recorded and given, and of
//   a file that the server may still change (HiddenFiles::IsSuspect). An error
//   may leave the row unknown, as SettleStat may have changed the object;
// - the caller gets the statx's answer whenever there is one, though recording
//   it fail; and the protocol's event says what was recorded.
//
// Not covered: that each stub is what its function does (cache_stubs.cc says
// what tests that); the fields of the statx that the stubs do not compare.

#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <memory>
#include <type_traits>

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/lifetime.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/suspect_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

class Events : public ProtocolEvents {
 public:
  void AttrsFilled(Context &, Ino id, bool recorded) override {
    Check(id == g_cache.id, "event-inode");
    Check(recorded == (g_cache.fill_allowed && g_cache.times_are_times),
          "event-recorded");
    ++filled;
  }
  int filled = 0;
};

// Of a read that filled the cache `filled` times, and found the row `before`.
void CheckAnswer(const absl::Status &answer, const AttrRow &before, bool on_nfs,
                 int filled) {
  if (answer.ok()) {
    Check(g_cache.answered, "answer-no-statx");
    Check(g_cache.settled == on_nfs, "hidden-names-told");
    Check(filled == 1, "answer-event");
    Check(g_cache.row.recorded ==
              (g_cache.fill_allowed && g_cache.times_are_times),
          "answer-recorded");
    bool current = g_cache.times_are_times && !g_cache.unseen &&
                   g_cache.stx.stx_nlink != 0;
    // (What SettleStat made unknown stays so where nothing is recorded.)
    Check(g_cache.fill_allowed ? g_cache.row.known == current
                               : g_cache.row.known == before.known ||
                                     (g_cache.settled && !g_cache.row.known),
          "answer-known");
  } else {
    bool as_before =
        g_cache.row.known == before.known || (on_nfs && !g_cache.row.known);
    Check(as_before && !g_cache.row.recorded, "error-changes-nothing");
    Check(filled == 0, "error-event");
  }
}

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_cache.id = static_cast<InodeId>(Any64("id"));
  g_cache.row.known = Either("known");
  AttrRow before = g_cache.row;
  g_cache.fill_allowed = Either("fill-allowed");
  g_cache.times_are_times = Either("times");
  g_cache.stx.stx_size = Any64("size");
  g_cache.stx.stx_nlink = Any32("nlink");
  g_cache.stx.stx_mode = static_cast<uint16_t>(Any32("mode"));
  g_cache.stx.stx_ctime.tv_sec = static_cast<int64_t>(Any64("ctime"));

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Events events;
  // Each set holds one id, any: the inode's or another's.
  auto any_id = [] { return static_cast<int64_t>(Any64("held")); };
  Storage<absl::flat_hash_set<int64_t>> writable;
  Storage<absl::flat_hash_set<int64_t>> open;
  Storage<WrittenFiles> written;
  Storage<RemovedIdentities> removed;
  std::construct_at(&writable.value);
  std::construct_at(&open.value);
  std::construct_at(&written.value);
  std::construct_at(&removed.value);
  int64_t writable_id = any_id();
  int64_t open_id = any_id();
  int64_t dead_id = any_id();
  int64_t written_id = any_id();
  int64_t reinstated_id = any_id();
  writable.value.insert(writable_id);
  open.value.insert(open_id);
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.open_for_write = &writable.value;
  ctx.value.open_files = &open.value;
  ctx.value.written = &written.value;
  ctx.value.removed = &removed.value;
  written.value.Add(AnswerMark(ctx.value.answers, written_id), written_id);
  removed.value.NoteReinstated(AnswerMark(ctx.value.answers, reinstated_id),
                               reinstated_id);
  ctx.value.dead_held.insert(dead_id);
  ctx.value.events = &events;
  ctx.value.files_unseen = Either("files-unseen");
  // The first call was made: its time is not asked for again.
  g_suspect.id = g_cache.id;
#ifdef ON_NFS
  g_suspect.is = Either("suspect");
  HiddenFilesOfNothing hidden_files;
  hidden_files.GiveTo(ctx.value);
#endif
  g_cache.unseen = writable_id == g_cache.id || open_id == g_cache.id ||
                   dead_id == g_cache.id || written_id == g_cache.id ||
                   reinstated_id == g_cache.id || g_suspect.is ||
                   (ctx.value.files_unseen && S_ISREG(g_cache.stx.stx_mode));

  FileDescriptor fd;
  struct statx fetched = {};
  absl::Status answer =
      RefreshAttrsFromFd(ctx.value, state, g_cache.id, fd, &fetched);

  Check(g_cache.transactions == 0, "transaction-left-open");
  Check(g_cache.asked, "no-statx");
  bool on_nfs = ctx.value.hidden_files.has_value();
  bool is_told = on_nfs ? g_cache.settled : g_cache.answered;
  if (is_told) Check(IsTheStatx(fetched), "fetched");
  CheckAnswer(answer, before, on_nfs, events.filled);
#ifdef VACUITY_ACCEPT
  // The rarest OK: recorded, and taken for current.
  if (answer.ok() && g_cache.row.recorded && g_cache.row.known) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && g_cache.answered) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
