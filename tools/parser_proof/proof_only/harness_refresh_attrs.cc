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
// - the caller gets the statx's answer whenever there is one, though recording
//   it fail; and the protocol's event says what was recorded.
//
// Not covered: a held file that only WrittenFiles or RemovedIdentities knows
// (their maps are dear for crux; MayStoreUnseen asks them as the other three);
// that each stub is what its function does (cache_stubs.cc says what tests
// that); the fields of the statx that the stubs do not compare.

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
#include "dcfs/context.h"
#include "dcfs/lifetime.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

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

void Prove() {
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
  std::construct_at(&writable.value);
  std::construct_at(&open.value);
  int64_t writable_id = any_id();
  int64_t open_id = any_id();
  int64_t dead_id = any_id();
  writable.value.insert(writable_id);
  open.value.insert(open_id);
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.open_for_write = &writable.value;
  ctx.value.open_files = &open.value;
  ctx.value.dead_held.insert(dead_id);
  ctx.value.events = &events;
  ctx.value.files_unseen = Either("files-unseen");
  // The first call was made: its time is not asked for again.
  ctx.value.request.first_backing_call = "first";
  g_cache.unseen = writable_id == g_cache.id || open_id == g_cache.id ||
                   dead_id == g_cache.id ||
                   (ctx.value.files_unseen && S_ISREG(g_cache.stx.stx_mode));

  FileDescriptor fd;
  struct statx fetched = {};
  absl::Status answer = RefreshAttrsFromFd(ctx.value, ctx.value.request,
                                           g_cache.id, fd, &fetched);

  Check(g_cache.transactions == 0, "transaction-left-open");
  Check(g_cache.asked, "no-statx");
  if (g_cache.answered) Check(IsTheStatx(fetched), "fetched");
  if (answer.ok()) {
    Check(g_cache.answered, "answer-no-statx");
    Check(events.filled == 1, "answer-event");
    Check(g_cache.row.recorded ==
              (g_cache.fill_allowed && g_cache.times_are_times),
          "answer-recorded");
    bool current = g_cache.times_are_times && !g_cache.unseen &&
                   g_cache.stx.stx_nlink != 0;
    Check(g_cache.row.known == (g_cache.fill_allowed ? current : before.known),
          "answer-known");
  } else {
    Check(g_cache.row.known == before.known && !g_cache.row.recorded,
          "error-changes-nothing");
    Check(events.filled == 0, "error-event");
  }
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
