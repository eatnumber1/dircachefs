// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/disk_history.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// The sectors of 4 KiB, the block of the three filesystems and the unit that a
// disk writes whole (its physical sector): a write is torn only between two.
constexpr uint64_t kBlockSectors = 8;

// A write as the trace and the log both name it.
using Range = std::tuple<uint64_t, uint64_t, bool>;

absl::Status BadLine(std::string_view what, std::string_view line) {
  return InvalidArgumentErrorBuilder() << what << ": '" << line << "'";
}

// The flags of a request as include/trace/events/block.h prints them
// (kernel/trace/blktrace.c:blk_fill_rwbs, Linux v6.18): an F for a PREFLUSH,
// the operation, then an F for FUA, among letters that change nothing here.
struct Flags {
  char operation = 0;
  bool preflush = false;
  bool fua = false;
};
absl::StatusOr<Flags> ParseFlags(std::string_view text) {
  Flags flags;
  flags.preflush = absl::ConsumePrefix(&text, "F");
  if (text.empty()) return BadLine("no operation in the flags", text);
  flags.operation = text.front();
  flags.fua = absl::StrContains(text.substr(1), 'F');
  return flags;
}

// "253,1 FWFSM 2048 + 8 [comm]", or "[0]", the error, of a completed one.
// Nothing for a read.
absl::StatusOr<std::optional<DiskEvent>> ParseEvent(
    DiskEvent::Kind kind, std::string_view payload,
    std::span<const DiskNumber, kPairDisks> disks) {
  constexpr size_t kWords = 6;
  std::array<std::string_view, kWords> words =
      absl::StrSplit(payload, absl::MaxSplits(' ', kWords - 1));
  auto [device, letters, sector, plus, sectors, end] = words;
  DiskNumber number;
  DiskEvent event = {.kind = kind};
  if (plus != "+" || end.empty() || !absl::SimpleAtoi(sector, &event.sector) ||
      !absl::SimpleAtoi(sectors, &event.sectors)) {
    return BadLine("not a block event", payload);
  }
  std::pair<std::string_view, std::string_view> numbers =
      absl::StrSplit(device, absl::MaxSplits(',', 1));
  if (!absl::SimpleAtoi(numbers.first, &number.major) ||
      !absl::SimpleAtoi(numbers.second, &number.minor)) {
    return BadLine("not a block event", payload);
  }
  auto disk = absl::c_find_if(disks, [&number](const DiskNumber &other) {
    return other.major == number.major && other.minor == number.minor;
  });
  if (disk == disks.end()) return BadLine("an event of another disk", payload);
  event.disk = static_cast<size_t>(disk - disks.begin());
  ASSIGN_OR_RETURN(Flags flags, ParseFlags(letters));
  if (kind == DiskEvent::Kind::kCompleted && end != "[0]") {
    return BadLine("a request failed", payload);
  }
  if (flags.operation == 'R') return std::nullopt;
  if (flags.operation != 'W') {
    return BadLine("neither a read, a write nor a FLUSH", payload);
  }
  event.preflush = flags.preflush;
  event.fua = flags.fua;
  return event;
}

// Where the data goes of the writes of one disk that have not completed.
class UnderWay {
 public:
  // An error if `write` overlaps one of them: the disk may take the two in
  // either order.
  absl::Status Begin(const DiskEvent &write) {
    if (write.sectors == 0) return absl::OkStatus();
    uint64_t end = write.sector + write.sectors;
    auto after = ends_.lower_bound(end);
    if (after != ends_.begin() && std::prev(after)->second > write.sector) {
      return InvalidArgumentErrorBuilder()
             << "a write of sector " << write.sector << " of disk "
             << write.disk << " and one that overlaps it at once: which the "
             << "disk takes last is not known";
    }
    ends_[write.sector] = end;
    return absl::OkStatus();
  }
  void End(const DiskEvent &write) {
    if (write.sectors > 0) ends_.erase(write.sector);
  }

 private:
  // By first sector. No two overlap.
  absl::btree_map<uint64_t, uint64_t> ends_;
};

// The writes with data of a log, as `crash_states log-list` prints it:
// "<index> <sector> <sectors> <flags>[ <mark>]". By range, in log order.
absl::StatusOr<absl::btree_map<Range, std::deque<size_t>>> ParseLog(
    std::string_view log) {
  absl::btree_map<Range, std::deque<size_t>> entries;
  for (std::string_view line : absl::StrSplit(log, '\n', absl::SkipEmpty())) {
    constexpr size_t kWords = 4;
    std::array<std::string_view, kWords> words = absl::StrSplit(line, ' ');
    auto [index, first, length, letters] = words;
    size_t entry = 0;
    uint64_t sector = 0;
    uint64_t sectors = 0;
    if (letters.empty() || !absl::SimpleAtoi(index, &entry) ||
        !absl::SimpleAtoi(first, &sector) ||
        !absl::SimpleAtoi(length, &sectors)) {
      return BadLine("not an entry of a log", line);
    }
    std::vector<std::string_view> flags = absl::StrSplit(letters, '|');
    if (absl::c_linear_search(flags, "DISCARD")) {
      return BadLine("a discard in a log", line);
    }
    if (sectors == 0 || absl::c_linear_search(flags, "MARK")) continue;
    entries[{sector, sectors, absl::c_linear_search(flags, "FUA")}].push_back(
        entry);
  }
  return entries;
}

// Puts [first, extent.end) over what `image` has there.
void PaintOver(DiskImage &image, uint64_t first, const Extent &extent) {
  auto it = image.upper_bound(first);
  if (it != image.begin()) --it;
  while (it != image.end() && it->first < extent.end) {
    auto [old_first, old] = *it;
    if (old.end <= first) {
      ++it;
      continue;
    }
    image.erase(it);
    if (old_first < first) {
      image[old_first] = {
          .end = first, .entry = old.entry, .offset = old.offset};
    }
    if (old.end > extent.end) {
      image[extent.end] = {.end = old.end,
                           .entry = old.entry,
                           .offset = old.offset + (extent.end - old_first)};
    }
    it = image.upper_bound(first);
  }
  image[first] = extent;
}

}  // namespace

absl::StatusOr<DiskTrace> ParseDiskTrace(
    std::string_view text, std::span<const DiskNumber, kPairDisks> disks) {
  constexpr std::string_view kIssued = ": block_bio_queue: ";
  constexpr std::string_view kCompleted = ": block_bio_complete: ";
  constexpr std::string_view kMark = ": tracing_mark_write: ";
  DiskTrace trace;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    if (size_t at = line.find(kMark); at != std::string_view::npos) {
      std::string mark(line.substr(at + kMark.size()));
      if (!trace.marks.emplace(std::move(mark), trace.events.size()).second) {
        return BadLine("a mark given twice", line);
      }
      continue;
    }
    DiskEvent::Kind kind = DiskEvent::Kind::kIssued;
    size_t at = line.find(kIssued);
    size_t length = kIssued.size();
    if (at == std::string_view::npos) {
      kind = DiskEvent::Kind::kCompleted;
      at = line.find(kCompleted);
      length = kCompleted.size();
    }
    if (at == std::string_view::npos) return BadLine("not an event", line);
    ASSIGN_OR_RETURN(std::optional<DiskEvent> event,
                     ParseEvent(kind, line.substr(at + length), disks));
    if (event.has_value()) trace.events.push_back(*event);
  }
  return trace;
}

std::vector<std::string> Difference(const DiskImage &from,
                                    const DiskImage &to) {
  std::vector<std::string> writes;
  for (const auto &[first, extent] : to) {
    uint64_t at = first;
    auto write_until = [&](uint64_t end) {
      if (at < end) {
        writes.push_back(absl::StrCat(extent.entry, ":",
                                      extent.offset + (at - first), "-",
                                      extent.offset + (end - first)));
      }
    };
    auto it = from.upper_bound(first);
    if (it != from.begin()) --it;
    for (; it != from.end() && it->first < extent.end; ++it) {
      const auto &[old_first, old] = *it;
      // The same sectors of the same entry are there already.
      if (old.end <= at || old.entry != extent.entry ||
          old_first - old.offset != first - extent.offset) {
        continue;
      }
      write_until(old_first);
      at = std::min(old.end, extent.end);
    }
    write_until(extent.end);
  }
  return writes;
}

absl::StatusOr<std::vector<DiskHistory::Request>> DiskHistory::Requests(
    const DiskTrace &trace) {
  std::vector<Request> requests;
  // Those not completed yet, by disk and range, oldest first. Of two FLUSHes
  // the trace does not say which has completed: the older, which covers less.
  absl::btree_map<std::pair<size_t, Range>, std::deque<size_t>> open;
  std::array<UnderWay, kPairDisks> under_way;
  for (size_t at = 0; at < trace.events.size(); ++at) {
    const DiskEvent &event = trace.events[at];
    std::deque<size_t> &same =
        open[{event.disk, {event.sector, event.sectors, event.fua}}];
    if (event.kind == DiskEvent::Kind::kIssued) {
      RETURN_IF_ERROR(under_way[event.disk].Begin(event));
      same.push_back(requests.size());
      requests.push_back({.disk = event.disk,
                          .sector = event.sector,
                          .sectors = event.sectors,
                          .preflush = event.preflush,
                          .fua = event.fua,
                          .issued = at});
      continue;
    }
    if (same.empty()) {
      return InvalidArgumentErrorBuilder()
             << "event " << at << " completes a write of sector "
             << event.sector << " of disk " << event.disk
             << " that was not issued";
    }
    under_way[event.disk].End(event);
    requests[same.front()].completed = at;
    same.pop_front();
  }
  for (const auto &[key, same] : open) {
    if (same.empty()) continue;
    return InvalidArgumentErrorBuilder()
           << "a write of sector " << std::get<0>(key.second) << " of disk "
           << key.first << " has not completed";
  }
  return requests;
}

std::vector<size_t> DiskHistory::ByCompletion() const {
  std::vector<size_t> order(requests_.size());
  absl::c_iota(order, size_t{0});
  absl::c_sort(order, [&](size_t a, size_t b) {
    return requests_[a].completed < requests_[b].completed;
  });
  return order;
}

bool DiskHistory::Overtaken(const Request &first, const Request &second) const {
  return absl::c_any_of(requests_, [&](const Request &early) {
    return early.preflush && early.disk == first.disk &&
           early.issued > first.completed && early.issued < second.completed &&
           absl::c_any_of(
               requests_,
               [&](const Request &late) {
                 return late.preflush && late.disk == first.disk &&
                        late.issued > second.completed &&
                        late.completed < early.completed;
               });
  });
}

absl::Status DiskHistory::Tie(size_t disk, std::string_view log) {
  ASSIGN_OR_RETURN(auto entries, ParseLog(log));
  // The last write of each range so far.
  absl::btree_map<Range, size_t> last;
  for (size_t i : ByCompletion()) {
    Request &request = requests_[i];
    if (request.disk != disk || request.sectors == 0) continue;
    Range range = {request.sector, request.sectors, request.fua};
    std::deque<size_t> &same = entries[range];
    if (same.empty()) {
      return InvalidArgumentErrorBuilder()
             << "the log of disk " << disk << " lacks a write of sector "
             << request.sector;
    }
    request.entry = same.front();
    same.pop_front();
    auto [before, is_first] = last.try_emplace(range, i);
    if (!is_first && !request.fua &&
        Overtaken(requests_[before->second], request)) {
      return InvalidArgumentErrorBuilder()
             << "two writes of sector " << request.sector << " of disk " << disk
             << " whose order in the log is not known";
    }
    before->second = i;
  }
  for (const auto &[range, same] : entries) {
    if (same.empty()) continue;
    return InvalidArgumentErrorBuilder()
           << "entry " << same.front() << " of the log of disk " << disk
           << " is no write of the trace";
  }
  return absl::OkStatus();
}

absl::StatusOr<DiskHistory> DiskHistory::Make(
    DiskTrace trace, const std::array<std::string, kPairDisks> &logs) {
  DiskHistory history;
  ASSIGN_OR_RETURN(history.requests_, Requests(trace));
  history.trace_ = std::move(trace);
  for (size_t disk = 0; disk < kPairDisks; ++disk) {
    RETURN_IF_ERROR(history.Tie(disk, logs[disk]));
  }
  return history;
}

absl::StatusOr<size_t> DiskHistory::Mark(std::string_view mark) const {
  auto it = trace_.marks.find(mark);
  if (it == trace_.marks.end()) {
    return NotFoundErrorBuilder() << "no mark '" << mark << "' in the trace";
  }
  return it->second;
}

DiskHistory::Cut DiskHistory::CutAt(size_t disk, size_t at) const {
  Cut cut = {.disk = disk, .at = at};
  for (const Request &request : requests_) {
    if (request.disk == disk && request.preflush && request.completed < at) {
      cut.flushed = std::max(cut.flushed, request.issued);
    }
  }
  return cut;
}

bool DiskHistory::Durable(const Request &write, const Cut &cut) {
  return write.completed < (write.fua ? cut.at : cut.flushed);
}

std::vector<DiskHistory::Piece> DiskHistory::DurablePieces(
    const Cut &cut) const {
  std::vector<Piece> pieces;
  for (size_t i = 0; i < requests_.size(); ++i) {
    const Request &write = requests_[i];
    if (write.disk == cut.disk && write.sectors > 0 && Durable(write, cut)) {
      pieces.push_back({.request = i, .from = 0, .to = write.sectors});
    }
  }
  return pieces;
}

std::vector<DiskHistory::Piece> DiskHistory::VolatilePieces(
    const Cut &cut) const {
  std::vector<Piece> pieces;
  for (size_t i = 0; i < requests_.size(); ++i) {
    const Request &write = requests_[i];
    if (write.disk != cut.disk || write.sectors == 0 ||
        write.issued >= cut.at || Durable(write, cut)) {
      continue;
    }
    uint64_t half = write.sectors / kBlockSectors / 2 * kBlockSectors;
    if (half > 0) pieces.push_back({.request = i, .from = 0, .to = half});
    pieces.push_back({.request = i, .from = half, .to = write.sectors});
  }
  return pieces;
}

std::vector<DiskHistory::Piece> DiskHistory::Possible(
    const std::vector<Piece> &kept, const Cut &cut) const {
  std::vector<Piece> possible;
  // How much of each write is in it.
  absl::btree_map<size_t, uint64_t> there;
  for (const Piece &piece : kept) {
    const Request &write = requests_[piece.request];
    bool flushed = true;
    for (size_t i = 0; write.preflush && flushed && i < piece.request; ++i) {
      const Request &other = requests_[i];
      flushed = other.disk != cut.disk || other.sectors == 0 ||
                other.completed >= write.issued || Durable(other, cut) ||
                there[i] == other.sectors;
    }
    if (!flushed) continue;
    there[piece.request] += piece.to - piece.from;
    possible.push_back(piece);
  }
  return possible;
}

DiskImage DiskHistory::Paint(std::vector<Piece> pieces) const {
  // What a sector holds is what completed last there.
  absl::c_stable_sort(pieces, [&](const Piece &a, const Piece &b) {
    return requests_[a.request].completed < requests_[b.request].completed;
  });
  DiskImage image;
  for (const Piece &piece : pieces) {
    const Request &write = requests_[piece.request];
    PaintOver(image, write.sector + piece.from,
              {.end = write.sector + piece.to,
               .entry = write.entry,
               .offset = piece.from});
  }
  return image;
}

std::vector<DiskImage> DiskHistory::Images(const Cut &cut, size_t groups,
                                           bool runs) const {
  std::vector<Piece> durable = DurablePieces(cut);
  std::vector<Piece> rest = VolatilePieces(cut);
  std::vector<DiskImage> images;
  for (size_t taken = 0; taken < size_t{1} << groups; ++taken) {
    std::vector<Piece> kept;
    for (size_t i = 0; i < rest.size(); ++i) {
      size_t group = runs ? i * groups / rest.size() : i % groups;
      if ((taken >> group & 1) != 0) kept.push_back(rest[i]);
    }
    std::vector<Piece> pieces = Possible(kept, cut);
    pieces.insert(pieces.end(), durable.begin(), durable.end());
    images.push_back(Paint(std::move(pieces)));
  }
  return images;
}

absl::StatusOr<std::vector<PairState>> DiskHistory::States(
    std::string_view from, std::string_view to, size_t choices) const {
  ASSIGN_OR_RETURN(size_t first, Mark(from));
  ASSIGN_OR_RETURN(size_t last, Mark(to));
  absl::btree_set<size_t> cuts = {last};
  for (const Request &request : requests_) {
    if ((request.fua || request.preflush) && request.completed >= first &&
        request.completed < last) {
      cuts.insert(request.completed);
    }
  }
  std::vector<PairState> states;
  absl::btree_set<std::array<DiskImage, kPairDisks>> seen;
  bool runs = false;
  for (size_t at : cuts) {
    runs = !runs;
    Cut one = CutAt(0, at);
    Cut other = CutAt(1, at);
    size_t of_one = VolatilePieces(one).size();
    size_t of_other = VolatilePieces(other).size();
    // Half of the choices each, and what one does not need is the other's.
    size_t groups = std::min(
        of_one, std::max(choices / 2, choices - std::min(choices, of_other)));
    std::vector<DiskImage> others =
        Images(other, std::min(of_other, choices - groups), runs);
    std::array<DiskImage, kPairDisks> durable = {Paint(DurablePieces(one)),
                                                 Paint(DurablePieces(other))};
    for (const DiskImage &image : Images(one, groups, runs)) {
      for (const DiskImage &with : others) {
        if (!seen.insert({image, with}).second) continue;
        states.push_back(
            {.cut = at, .durable = durable, .disks = {image, with}});
      }
    }
  }
  return states;
}

absl::StatusOr<DiskImage> DiskHistory::At(size_t disk, std::string_view at,
                                          Volatile rest) const {
  ASSIGN_OR_RETURN(size_t event, Mark(at));
  Cut cut = CutAt(disk, event);
  std::vector<Piece> pieces = DurablePieces(cut);
  if (rest == Volatile::kKept) {
    std::vector<Piece> kept = VolatilePieces(cut);
    pieces.insert(pieces.end(), kept.begin(), kept.end());
  }
  return Paint(std::move(pieces));
}

}  // namespace dcfs
