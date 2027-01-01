// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_CHANGE_CLOCK_H_
#define DCFS_CHANGE_CLOCK_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/inlined_vector.h"

namespace dcfs {

// Which inodes are being changed, and which have changed since a given time,
// by inode id. Not thread-safe.
struct ChangeClock {
  // A logical clock, advanced by every change.
  uint64_t seq = 0;
  // Times older than this are invalid for every inode (set when `touched` is
  // pruned or a change of all inodes ends).
  uint64_t floor = 0;
  // Inode id -> number of changes begun and not ended. Entries are erased when
  // they reach 0.
  absl::flat_hash_map<int64_t, int> inflight = {};
  // Changes of every inode, counted separately from per-inode changes.
  int all_inflight = 0;
  // Inode id -> `seq` at its latest change (a Move, Begin or End). Pruned
  // (cleared, raising `floor`) when it would grow past `max_touched` entries.
  absl::flat_hash_map<int64_t, uint64_t> touched = {};
  // Our choice, not a measurement: at most 2.2 MiB, for a table of 2^17 slots
  // of 17 bytes (an entry and absl's control byte) holds this many.
  static constexpr size_t kDefaultMaxTouched = size_t{1} << 16;
  // The prune bound: memory for `touched` against how often a prune makes
  // the fills running at that moment skip caching (and a sync point
  // running then keep every dirty row). A setting rather than a constant:
  // the bound trades memory against how often a prune happens.
  size_t max_touched = kDefaultMaxTouched;

  // `id` has changed.
  void Move(int64_t id);
  // A change of `id` that lasts until End(id).
  void Begin(int64_t id);
  void End(int64_t id);
  // A change of all inodes that lasts until EndAll, without visiting them.
  void BeginAll();
  void EndAll();
  // Whether `id` is not being changed and has not changed since `since`, a
  // value of `seq`.
  bool UnchangedSince(int64_t id, uint64_t since) const;
};

// The mark of files whose sets in memory (which are held, written, open for
// writing) are about to change, in Context::answers: an answer from the cache
// that looked at one of them meanwhile is built again
// (docs/rules/design/coroutine-ready-rules.md, point 7;
// formal/cached_answer.tla). Made before the first of the transaction and the
// change of the sets, it ends after the last of both, and after what a failure
// changes back. Each function that changes such a set takes it, so that no
// change is made without one. It may end before a caller's commit if the change
// only adds doubt (point 7). Move-only.
class AnswerMark {
 public:
  // Marks each of `ids` (one named twice, once). `answers` must outlive it.
  AnswerMark(ChangeClock &answers, std::span<const int64_t> ids);
  AnswerMark(ChangeClock &answers, int64_t id)
      : AnswerMark(answers, std::span(&id, 1)) {}
  AnswerMark(AnswerMark &&other) noexcept;
  AnswerMark &operator=(AnswerMark &&) = delete;
  AnswerMark(const AnswerMark &) = delete;
  AnswerMark &operator=(const AnswerMark &) = delete;
  ~AnswerMark();

  bool Names(int64_t id) const;
  // For a change of `id` that cannot fail: logs that it goes on with a mark
  // that does not name it, a broken invariant.
  void ExpectNames(int64_t id) const;

 private:
  ChangeClock *absl_nonnull answers_;
  // Sorted, each once. None once moved from.
  // Inline for one, which most marks are of: no allocation at each open.
  absl::InlinedVector<int64_t, 1> ids_;
};

// The answer mark for a change that affects every inode. Like AnswerMark,
// it spans the transaction and the in-memory change. Its clock outlives it.
class AllAnswerMark {
 public:
  explicit AllAnswerMark(ChangeClock &answers) : answers_(answers) {
    answers_.BeginAll();
  }
  AllAnswerMark(const AllAnswerMark &) = delete;
  AllAnswerMark &operator=(const AllAnswerMark &) = delete;
  AllAnswerMark(AllAnswerMark &&) = delete;
  AllAnswerMark &operator=(AllAnswerMark &&) = delete;
  ~AllAnswerMark() { answers_.EndAll(); }

 private:
  ChangeClock &answers_;
};

}  // namespace dcfs

#endif  // DCFS_CHANGE_CLOCK_H_
