// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spin-up ratchet's arithmetic and judging (guest/spinup_ratchet_test.cc):
// what a window's requests are over its control, the table's parse, and the
// verdict on a window against its rows. Pure functions, tested on the host
// (guest/spinup_ratchet_judge_test.cc) instead of in each of the guest
// targets.
#ifndef TEST_QEMU_GUEST_SPINUP_RATCHET_JUDGE_H_
#define TEST_QEMU_GUEST_SPINUP_RATCHET_JUDGE_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The four kinds of request, in the order the table lists them.
enum class Req { kReads, kWrites, kFlushes, kDiscards };
inline constexpr std::array<Req, 4> kReqs = {Req::kReads, Req::kWrites,
                                             Req::kFlushes, Req::kDiscards};

std::string_view ReqName(Req req);

// What a block device's counters said, or a difference of two readings.
struct Seen {
  uint64_t reads = 0;
  uint64_t writes = 0;
  uint64_t discards = 0;
  uint64_t flushes = 0;
  bool operator==(const Seen &) const = default;
  bool AtLeast(const Seen &other) const;
  uint64_t Of(Req req) const;
  uint64_t Total() const { return reads + writes + discards + flushes; }
  std::string Words() const;
};

Seen Minus(const Seen &after, const Seen &before);

// A window is asleep-eligible when the user's action in it is metadata-only
// or nothing, awake when the user's own data I/O needs the disk.
enum class Kind { kAsleep, kAwake };
// How a window ends: a quiescence of the backing, or nothing (the unmount of
// the backing is the action, and ends it).
enum class End { kSync, kNone };

struct Observed {
  std::string name;
  Kind kind = Kind::kAsleep;
  End end = End::kSync;
  Seen seen;               // what the device saw
  Seen excess;             // what it saw over the control's
  bool excess_ok = true;   // false: the window saw less than the control
  std::string costs = {};  // the daemon's counters and log lines of the window
  // Platform qemu-nfs: how many times the NFS client of the guest called the
  // server in the window, by operation (as /proc/self/mountstats names them),
  // those with at least one call. Judged like the device's kinds, as rows
  // `nfs-OP`; an awake window's are shown only.
  absl::btree_map<std::string, uint64_t> nfs_ops = {};
};

// A window's counts over the control of its end: the quiescence of a clean
// filesystem costs a request or two (ext4 sends a flush), and an unmount of
// one writes its superblocks. An asleep window that saw less than its control
// in any kind is not clamped: it is marked (excess_ok false) and judged a
// problem, since a control that is not additive is wrong. An awake window's
// excess is its raw count.
Observed CountWindow(std::string_view name, Kind kind, End end,
                     const Seen &seen, std::string costs,
                     const Seen &sync_control, const Seen &unmount_control);

// The table: one row for each kind of request of each spinning window,
// `PLATFORM.FS.ATIME.WINDOW.KIND COUNT`, optionally `| reason`, in sorted
// order.
struct Row {
  uint64_t count = 0;
  bool used = false;
};
using Table = absl::btree_map<std::string, Row>;

// Whether a platform's rows are compared by count ("uml-tt": a guest in
// virtual time, whose requests are the same in every run) or by kind only
// (zero or not zero: a guest in real time, whose block layer merges requests
// as their timing falls).
bool PlatformIsExact(std::string_view platform);

// Whether the count of an operation of the NFS client is compared whole (on
// platform qemu-nfs, where the device's kinds are compared by kind only): the
// operations whose number of calls the kernel sources fix for a walk of one
// thread, which no timing, merging or retransmission changes. The others are
// compared by whether there are any.
bool OpIsExact(std::string_view op);

absl::StatusOr<Table> ParseTable(std::string_view text);

std::string RowText(std::string_view key, Req req, uint64_t count);

// The row for a window's `got` calls of the NFS operation `op`: the count for
// an exact operation, the nominal 1 for the others.
std::string OpRowToWrite(std::string_view key, std::string_view op,
                         uint64_t got);

// The row to write into the table for a window that saw `got` requests of a
// kind: its count on a platform that compares counts, the nominal 1 on one
// that compares kinds only (which the parser refuses to see any other).
std::string RowToWrite(std::string_view key, Req req, uint64_t got, bool exact);

// What is wrong with the cost of flushing the backing disk's buffers at a
// window's start (it syncs the filesystem), against what the same flush costs
// a clean backing (the control), or "" if nothing: any difference is work
// dirtied between the start quiescence and the flush, written by the flush
// and counted in no window.
std::string CheckFlushCost(const Seen &cost, const Seen &control);

// What is wrong with one kind of request of an asleep-eligible window against
// its row, if anything. `exact`: the counts are compared whole; otherwise only
// whether there are any.
std::string Problem(std::string_view key, Req req, uint64_t got, uint64_t want,
                    bool exact);

// Shows a window, and judges it against its rows if it is asleep-eligible:
// what is wrong, one line each, or nothing. An awake window is shown, not
// judged.
std::string JudgeWindow(std::string_view prefix, bool exact,
                        const Observed &window, Table &table,
                        int *absl_nonnull spinups);

// What is wrong with a run's windows against the table, one line each.
std::vector<std::string> Judge(std::string_view platform, std::string_view fs,
                               std::string_view atime,
                               const std::vector<Observed> &windows,
                               Table &table);

// The discard option in effect in the options of the filesystem mounted at
// `mountpoint`, from /proc/self/mountinfo's text, or "" if there is none
// ("discard", or btrfs's "discard=async"): a discard is a device request on
// the filesystem's own clock. NotFound if no mount is at `mountpoint`.
absl::StatusOr<std::string> DiscardOptionInEffect(std::string_view mountinfo,
                                                  std::string_view mountpoint);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SPINUP_RATCHET_JUDGE_H_
