// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a power cut may leave of two disks at one instant (row F422), from a
// record of what was written to them: the block layer's events of both, in one
// sequence, and a dm-log-writes log of each, which has the data. A log alone
// has no order with the other's, and gives an ordinary write only at the next
// FLUSH; the events have the order, and when each request was issued and
// completed.
#ifndef TEST_QEMU_DISK_HISTORY_H_
#define TEST_QEMU_DISK_HISTORY_H_

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

inline constexpr size_t kPairDisks = 2;

// A disk as the trace names it.
struct DiskNumber {
  uint32_t major = 0;
  uint32_t minor = 0;
};

// One event of a write or a FLUSH: block_bio_queue or block_bio_complete.
// Sectors are of 512 bytes; a FLUSH alone has none.
struct DiskEvent {
  enum class Kind { kIssued, kCompleted };
  Kind kind = Kind::kIssued;
  size_t disk = 0;
  uint64_t sector = 0;
  uint64_t sectors = 0;
  bool preflush = false;
  bool fua = false;
};

struct DiskTrace {
  std::vector<DiskEvent> events;
  // Each trace_marker line, and how many events came before it.
  absl::btree_map<std::string, size_t> marks;
};

// Reads the text of a trace (tracefs `trace`) of the two events and of
// trace_marker. Reads of the disks are left out. An error for an event of
// another disk, a request that failed, a mark given twice, and a request that
// is no read, write or FLUSH: a log does not say what a discard leaves.
absl::StatusOr<DiskTrace> ParseDiskTrace(
    std::string_view text, std::span<const DiskNumber, kPairDisks> disks);

// Sectors that hold what an entry of the disk's log wrote: [first, end), from
// the entry's sector `offset` on.
struct Extent {
  uint64_t end = 0;
  size_t entry = 0;
  uint64_t offset = 0;
  // Written out: the coverage report derives a branch count below zero from the
  // defaulted one, and refuses the test.
  friend auto operator<=>(const Extent &a, const Extent &b) {
    return std::tie(a.end, a.entry, a.offset) <=>
           std::tie(b.end, b.entry, b.offset);
  }
  friend bool operator==(const Extent &, const Extent &) = default;
};
// What a disk holds, by first sector. No two extents overlap; what none has is
// as it was before the log began.
using DiskImage = absl::btree_map<uint64_t, Extent>;

// What to write to a disk that holds `from` for it to hold `to`, as arguments
// of `crash_states log-apply`: no two overlap, so their order says nothing.
// Every sector of `from` must be in `to`.
std::vector<std::string> Difference(const DiskImage &from, const DiskImage &to);

// The disks at a cut after the first `cut` events: `durable` is what they must
// hold, `disks` one of what they may.
struct PairState {
  size_t cut = 0;
  std::array<DiskImage, kPairDisks> durable;
  std::array<DiskImage, kPairDisks> disks;
};

// The rule of a disk with a volatile cache
// (Documentation/block/writeback_cache_control.rst, Linux v6.18): a FLUSH that
// has completed made durable each write that had completed when it was issued;
// a FUA write that has completed is durable; any part of the other writes
// issued by then may be there, but one with a PREFLUSH only if what its flush
// covers is.
class DiskHistory {
 public:
  // `logs`: what `crash_states log-list` prints of each disk's log. Ties each
  // write of the trace to its entry: dm-log-writes logs writes of one range in
  // the order they completed in (drivers/md/dm-log-writes.c:normal_end_io,
  // Linux v6.18). An error if one of either has no other, or if two flushes
  // that overtook each other leave that order open.
  static absl::StatusOr<DiskHistory> Make(
      DiskTrace trace, const std::array<std::string, kPairDisks> &logs);

  // States of the disks at the cuts from the mark `from` to the mark `to`, each
  // once. A cut is taken before each event that makes something durable, and
  // at `to`: what may be there only grows between them. The writes that are not
  // durable, each of several blocks in two halves, are all there or not in
  // every combination if they are no more than `choices`, else in that many
  // groups: runs of them at one cut and every n-th at the next.
  absl::StatusOr<std::vector<PairState>> States(std::string_view from,
                                                std::string_view to,
                                                size_t choices) const;

  enum class Volatile { kLost, kKept };
  // Disk `disk` at the mark `at`, with none or all of what is not durable.
  absl::StatusOr<DiskImage> At(size_t disk, std::string_view at,
                               Volatile rest) const;

 private:
  // A write, a FLUSH or both. `entry` is the log's, if it has data.
  struct Request {
    size_t disk = 0;
    uint64_t sector = 0;
    uint64_t sectors = 0;
    bool preflush = false;
    bool fua = false;
    size_t issued = 0;
    size_t completed = 0;
    size_t entry = 0;
  };
  // Sectors [from, to) of a request's data.
  struct Piece {
    size_t request = 0;
    uint64_t from = 0;
    uint64_t to = 0;
  };

  DiskHistory() = default;

  static absl::StatusOr<std::vector<Request>> Requests(const DiskTrace &trace);
  // Finds the entry of each write of disk `disk` in its log.
  absl::Status Tie(size_t disk, std::string_view log);
  // The requests by when they completed.
  std::vector<size_t> ByCompletion() const;
  // Whether the log may have two writes of one range the wrong way round: one
  // that a FLUSH took with it is logged when that FLUSH completes, and another
  // FLUSH, issued after the second write, may complete first.
  bool Overtaken(const Request &first, const Request &second) const;
  absl::StatusOr<size_t> Mark(std::string_view mark) const;
  // Disk `disk` after the first `at` events.
  struct Cut {
    size_t disk = 0;
    size_t at = 0;
    // A write that completed before this event has been flushed.
    size_t flushed = 0;
  };
  Cut CutAt(size_t disk, size_t at) const;
  static bool Durable(const Request &write, const Cut &cut);
  std::vector<Piece> DurablePieces(const Cut &cut) const;
  std::vector<Piece> VolatilePieces(const Cut &cut) const;
  // `kept`, which is in the order its writes were issued in, without the writes
  // whose PREFLUSH covers one that is neither durable nor whole in it.
  std::vector<Piece> Possible(const std::vector<Piece> &kept,
                              const Cut &cut) const;
  // The disk with each combination of its volatile writes, in `groups` groups:
  // runs of them, or every `groups`-th.
  std::vector<DiskImage> Images(const Cut &cut, size_t groups, bool runs) const;
  DiskImage Paint(std::vector<Piece> pieces) const;

  DiskTrace trace_;
  // In the order they were issued in.
  std::vector<Request> requests_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_DISK_HISTORY_H_
