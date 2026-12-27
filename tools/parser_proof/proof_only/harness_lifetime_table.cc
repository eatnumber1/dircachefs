// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One step of the lifetime table (dcfs/lifetime_table.h: Step, as it is) for
// one nodeid, for crux-llvm. No stub but those of the library (stubs.cc) and of
// absl's tables (small_table_stub.cc) is linked, and the code is a release's,
// with NDEBUG (bitcode.bzl says why).
//
// Proved, by induction over the steps, for each input, any count of lookups,
// any cap of held descriptors and any number held for other files:
// - Holds, below, is true of an empty table and after each step of a table that
//   it is true of: a removed record is only of a nodeid that the kernel has a
//   lookup of; no written file has one, but while the hold that takes its place
//   is being opened; no more descriptors are held than the cap;
// - no descriptor is lost and none is given twice: each that the table or the
//   input had is afterwards in the table or in one effect, unless the input is
//   refused;
// - the table afterwards, and the list of effects in its order, are the ones
//   that the function of the input, below, writes out: so while the kernel has
//   a lookup a FORGET changes the count alone, and at the last a record that a
//   link named gives its row back, before the written file is reconciled with
//   the descriptor that it held, before its warnings are forgotten;
// - an input out of order is refused and changes nothing;
// - what the table has for another nodeid stays, but at DESTROY.
//
// Assumed: a nodeid has fewer than 2^64 - 1 lookups.
//
// Not covered: the count of another nodeid's lookups (the stub of the hash
// table takes one entry); a batch of more than two entries, or of two nodeids;
// DESTROY with more than one nodeid; the step and argument that a note of a
// FORGET carries; the text of a refusal; that the shell (DirCacheFS) gives the
// inputs at the right time and carries out what the effects say.

#include PROVED_HEADER

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/lifetime.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): what Expose defines is a friend in
// this namespace, not in the unnamed one, and so are the types that it is for.

// The table's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};

// A descriptor, by its number: only the mover has it then.
class Token {
 public:
  explicit Token(int number) : number_(number) {}
  Token(Token &&other) noexcept : number_(std::exchange(other.number_, 0)) {}
  Token &operator=(Token &&other) noexcept {
    number_ = std::exchange(other.number_, 0);
    return *this;
  }
  Token(const Token &) = delete;
  Token &operator=(const Token &) = delete;
  ~Token() = default;
  int number() const { return number_; }

 private:
  int number_ = 0;
};
using Table = LifetimeTable<Token, int>;

struct LookupsTag {};
constexpr auto MemberOf(LookupsTag);
template struct Expose<LookupsTag, &Table::lookups_>;
struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &Table::written_>;
struct HeldTag {};
constexpr auto MemberOf(HeldTag);
template struct Expose<HeldTag, &Table::held_>;
struct RecordsTag {};
constexpr auto MemberOf(RecordsTag);
template struct Expose<RecordsTag, &Table::records_>;
struct PendingTag {};
constexpr auto MemberOf(PendingTag);
template struct Expose<PendingTag, &Table::pending_>;
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr Ino kId = 7;
constexpr Ino kOther = 8;
// The descriptors: the written file's, the record's and the input's; and the
// rows: the record's and the input's.
constexpr int kWrittenFd = 1;
constexpr int kRecordFd = 2;
constexpr int kInputFd = 3;
constexpr int kOldRow = 11;
constexpr int kNewRow = 12;
// What another nodeid has: a written file's entry and a record, which no step
// lets it have at once, so that both tables have an entry that is to stay.
constexpr int kOthersWrittenFd = 4;
constexpr int kOthersRecordFd = 5;
constexpr int kOthersRow = 13;

// Whether the hold of a written file is being opened, and what for.
enum class Asked { kNo, kRelease, kRowBack, kForOther };

// What the table has for the nodeid. A descriptor is 0 if there is none.
struct State {
  bool counted = false;
  uint64_t lookups = 0;
  bool written = false;
  int written_fd = 0;
  bool record = false;
  int record_fd = 0;
  int row = 0;
  bool named = false;
  Asked asked = Asked::kNo;
  // How many descriptors the table counts, those of other files included.
  size_t held = 0;
  friend bool operator==(const State &, const State &) = default;
};

size_t HeldHere(const State &state) { return state.written_fd != 0 ? 1 : 0; }

// Whether what was asked for is of a table that could ask for it.
bool RightlyAsked(const State &state, size_t cap) {
  if (state.asked == Asked::kNo) return true;
  if (state.held >= cap) return false;
  if (state.asked == Asked::kForOther) return true;
  if (!state.written || state.written_fd != 0) return false;
  return state.record == (state.asked == Asked::kRowBack);
}

// What is true of the table between two steps.
bool Holds(const State &state, size_t others, size_t cap) {
  if (state.counted != (state.lookups != 0)) return false;
  if (state.record && !state.counted) return false;
  if (state.record != (state.record_fd != 0)) return false;
  if (state.written && state.record && state.asked != Asked::kRowBack) {
    return false;
  }
  if (!RightlyAsked(state, cap)) return false;
  // The first, so that the sum does not overflow.
  return others <= cap && state.held == others + HeldHere(state) &&
         state.held <= cap;
}

using PendingHold =
    std::remove_reference_t<decltype(std::declval<Table &>().*
                                     MemberOf(PendingTag()))>::value_type;
using Record =
    std::remove_reference_t<decltype(std::declval<Table &>().*
                                     MemberOf(RecordsTag()))>::mapped_type;

State StateOf(Table &table, Ino id = kId) {
  State now;
  std::optional<uint64_t> lookups = table.Counted(id);
  now.counted = lookups.has_value();
  now.lookups = lookups.value_or(0);
  auto &written = table.*MemberOf(WrittenTag());
  if (auto entry = written.find(id); entry != written.end()) {
    now.written = true;
    if (entry->second.has_value()) {
      now.written_fd = entry->second->number();
      Check(now.written_fd != 0, "moved-out-and-left");
    }
  }
  auto &records = table.*MemberOf(RecordsTag());
  if (auto entry = records.find(id); entry != records.end()) {
    now.record = true;
    now.record_fd = entry->second.fd.number();
    now.row = entry->second.row;
    now.named = entry->second.named;
  }
  if (auto &pending = table.*MemberOf(PendingTag()); pending.has_value()) {
    using For = decltype(pending->hold_for);
    if (pending->id != kId) {
      now.asked = Asked::kForOther;
    } else {
      now.asked = pending->hold_for == For::kRelease ? Asked::kRelease
                                                     : Asked::kRowBack;
    }
  }
  now.held = table.*MemberOf(HeldTag());
  return now;
}

void AddAnother(Table &table) {
  (table.*MemberOf(WrittenTag())).emplace(kOther, Token(kOthersWrittenFd));
  (table.*MemberOf(RecordsTag()))
      .emplace(kOther, Record{.fd = Token(kOthersRecordFd),
                              .row = kOthersRow,
                              .named = false});
}

// Whether that is as it was added.
bool AnotherIsLeft(Table &table) {
  State other = StateOf(table, kOther);
  return !other.counted && other.written &&
         other.written_fd == kOthersWrittenFd && other.record &&
         other.record_fd == kOthersRecordFd && other.row == kOthersRow &&
         !other.named;
}

// Puts the table, a new one, in any state that Holds is true of, and returns
// that.
State AnyState(Table &table, size_t others, size_t cap) {
  Check(Holds(StateOf(table), /*others=*/0, cap), "holds-of-an-empty-table");
  if (Either("counted")) {
    (table.*MemberOf(LookupsTag())).emplace(kId, Any64("lookups"));
  }
  size_t &held = table.*MemberOf(HeldTag());
  held = others;
  if (Either("written")) {
    std::optional<Token> fd;
    if (Either("holds")) {
      fd.emplace(kWrittenFd);
      ++held;
    }
    (table.*MemberOf(WrittenTag())).emplace(kId, std::move(fd));
  }
  if (Either("record")) {
    (table.*MemberOf(RecordsTag()))
        .emplace(kId, Record{.fd = Token(kRecordFd),
                             .row = kOldRow,
                             .named = Either("named")});
  }
  if (Either("asked")) {
    auto &pending = table.*MemberOf(PendingTag());
    using For = decltype(pending->hold_for);
    pending.emplace(PendingHold{
        .id = Either("for-other") ? kOther : kId,
        .hold_for = Either("release") ? For::kRelease : For::kRowBack});
  }
  State state = StateOf(table);
  Assume(Holds(state, others, cap));
  Assume(state.lookups < UINT64_MAX);
  return state;
}

// An effect, as its kind and what it carries.
enum class Kind {
  kNone,
  kClose,
  kKeep,
  kDrop,
  kOpenHold,
  kCapReached,
  kUndercount,
  kLastGone,
  kReconcile,
  kForgetWarnings,
  kNoted,
};
struct Told {
  Kind kind = Kind::kNone;
  int fd = 0;
  int row = 0;
  bool gives_row_back = false;
  uint64_t given = 0;
  uint64_t lookups = 0;
  bool removed = false;
  Lifetime::Written written = Lifetime::Written::kNo;
  friend bool operator==(const Told &, const Told &) = default;
};

// The effects of a step, in their order.
class List {
 public:
  void Add(const Told &told) {
    Check(size_ < told_.size(), "too-many-effects");
    if (size_ < told_.size()) told_[size_++] = told;
  }
  // How often `fd` is in one.
  int Gives(int fd) const {
    int count = 0;
    for (const Told &told : told_) {
      if (told.fd == fd) ++count;
    }
    return count;
  }
  friend bool operator==(const List &, const List &) = default;

 private:
  // More than any step here has.
  static constexpr size_t kMost = 10;
  std::array<Told, kMost> told_ = {};
  size_t size_ = 0;
};

Told ToldOf(const Table::Effect &effect) {
  if (const auto *close = std::get_if<Table::CloseFd>(&effect)) {
    return {.kind = Kind::kClose, .fd = close->fd.number()};
  }
  if (const auto *keep = std::get_if<Table::KeepRecord>(&effect)) {
    Check(keep->id == kId, "another-nodeid");
    return {.kind = Kind::kKeep};
  }
  if (const auto *drop = std::get_if<Table::DropRecord>(&effect)) {
    Check(drop->id == kId, "another-nodeid");
    return {.kind = Kind::kDrop,
            .fd = drop->fd.number(),
            .row = drop->row,
            .gives_row_back = drop->give_row_back};
  }
  if (const auto *hold = std::get_if<Table::OpenHold>(&effect)) {
    Check(hold->id == kId, "another-nodeid");
    return {.kind = Kind::kOpenHold};
  }
  if (std::holds_alternative<Table::HoldCapReached>(effect)) {
    return {.kind = Kind::kCapReached};
  }
  if (const auto *under = std::get_if<Table::LogUndercount>(&effect)) {
    Check(under->id == kId, "another-nodeid");
    return {.kind = Kind::kUndercount,
            .given = under->n,
            .lookups = under->counted};
  }
  if (const auto *gone = std::get_if<Table::LastLookupGone>(&effect)) {
    Check(gone->id == kId, "another-nodeid");
    return {.kind = Kind::kLastGone};
  }
  if (const auto *reconcile = std::get_if<Table::Reconcile>(&effect)) {
    Check(reconcile->files.size() == 1, "files-to-reconcile");
    if (reconcile->files.size() != 1) return {.kind = Kind::kReconcile};
    const Table::Reconciled &file = reconcile->files.front();
    Check(file.id == kId, "another-nodeid");
    return {.kind = Kind::kReconcile,
            .fd = file.held.has_value() ? file.held->number() : 0};
  }
  if (const auto *warnings = std::get_if<Table::ForgetWarnings>(&effect)) {
    Check(warnings->id == kId, "another-nodeid");
    return {.kind = Kind::kForgetWarnings};
  }
  const auto &noted = std::get<Table::Noted>(effect);
  Check(noted.id == kId, "another-nodeid");
  return {.kind = Kind::kNoted,
          .lookups = noted.after.lookups,
          .removed = noted.after.removed,
          .written = noted.after.written};
}

Told NoteOf(const State &state) {
  using enum Lifetime::Written;
  Told told = {
      .kind = Kind::kNoted, .lookups = state.lookups, .removed = state.record};
  if (state.written) told.written = state.written_fd != 0 ? kHeld : kNoFd;
  return told;
}

// What a step is to leave, starting from what there was.
struct Expected {
  State state;
  List effects;
  bool refused = false;
  size_t others = 0;
  size_t cap = 0;

  void DropRecord(bool gives_row_back) {
    effects.Add({.kind = Kind::kDrop,
                 .fd = state.record_fd,
                 .row = state.row,
                 .gives_row_back = gives_row_back});
    state.record = false;
    state.record_fd = 0;
    state.row = 0;
    state.named = false;
  }
  // The written file's entry goes; returns the descriptor that it held.
  int TakeWritten() {
    int fd = state.written_fd;
    state.held -= HeldHere(state);
    state.written = false;
    state.written_fd = 0;
    return fd;
  }
  // One entry of a FORGET: whether it was the last, with the descriptor of the
  // written file that is then to be reconciled, if there is one.
  bool Forget(uint64_t given, std::optional<int> &reconcile) {
    if (state.lookups > given) {
      state.lookups -= given;
      return false;
    }
    if (!state.counted || state.lookups < given) {
      effects.Add({.kind = Kind::kUndercount,
                   .given = given,
                   .lookups = state.lookups});
    }
    state.counted = false;
    state.lookups = 0;
    if (state.record) DropRecord(state.named);
    effects.Add({.kind = Kind::kLastGone});
    if (state.written) reconcile = TakeWritten();
    return true;
  }
};

// Checks what a step that was taken left. `input_fd` is the descriptor that the
// input carried, or 0.
void CheckTaken(const State &before, const State &now,
                const Table::Effects &effects, const Expected &expected,
                int input_fd) {
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  List told;
  for (const Table::Effect &effect : effects) told.Add(ToldOf(effect));
  for (int fd : {kWrittenFd, kRecordFd, kInputFd}) {
    bool had =
        before.written_fd == fd || before.record_fd == fd || input_fd == fd;
    int has = told.Gives(fd) + (now.written_fd == fd ? 1 : 0) +
              (now.record_fd == fd ? 1 : 0);
    Check(has == (had ? 1 : 0), "each-descriptor-once");
  }
  Check(Holds(now, expected.others, expected.cap), "holds-between-steps");
  Check(now == expected.state, "table-afterwards");
  Check(told == expected.effects, "effects");
}

void CheckRefused(const State &before, const State &now) {
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  Check(now == before, "changed-by-a-refused-input");
}

// The proof of one input: a table in any state, and its cap.
struct Case {
  size_t cap = Any64("cap");
  size_t others = Any64("held-for-others");
  Table table = Table(cap);
  State before = AnyState(table, others, cap);

  // What an input other than HoldResult starts from.
  Expected Start() const {
    Expected expected;
    expected.state = before;
    expected.refused = before.asked != Asked::kNo;
    expected.others = others;
    expected.cap = cap;
    return expected;
  }
  void Take(Table::Input input, const Expected &expected, int input_fd = 0) {
    // DESTROY is for every nodeid.
    bool another = !std::holds_alternative<Table::Destroyed>(input);
    if (another) AddAnother(table);
    absl::StatusOr<Table::Effects> effects = table.Step(std::move(input));
    if (another) Check(AnotherIsLeft(table), "another-nodeids-entries");
    State now = StateOf(table);
    Check(effects.ok() == !expected.refused, "refused");
    if (effects.ok()) {
      CheckTaken(before, now, *effects, expected, input_fd);
    } else {
      CheckRefused(before, now);
    }
  }
};

[[maybe_unused]] void ProveCounted() {
  Case run;
  Expected expected = run.Start();
  if (Either("reply")) {
    expected.state.counted = true;
    ++expected.state.lookups;
    run.Take(Table::EntryReplied{.id = kId}, expected);
    return;
  }
  // A removed object gets no entry: it has no row.
  if (!run.before.record) expected.state.written = true;
  run.Take(Table::WritableOpenBegan{.id = kId}, expected);
}

[[maybe_unused]] void ProveRecord() {
  Case run;
  Expected expected = run.Start();
  if (!run.before.record) expected.refused = true;
  if (Either("named-again")) {
    expected.state.named = true;
    run.Take(Table::RecordNamed{.id = kId}, expected);
    return;
  }
  if (!expected.refused) {
    expected.state.written = true;
    if (run.before.held < run.cap) {
      expected.state.asked = Asked::kRowBack;
      expected.effects.Add({.kind = Kind::kOpenHold});
    } else {
      expected.DropRecord(/*gives_row_back=*/false);
    }
  }
  run.Take(Table::RowGivenBack{.id = kId}, expected);
}

[[maybe_unused]] void ProveLastReleased() {
  Case run;
  Expected expected = run.Start();
  bool row_goes = Either("row-goes");
  if (!row_goes && run.before.written && run.before.written_fd == 0) {
    if (run.before.held < run.cap) {
      expected.state.asked = Asked::kRelease;
      expected.effects.Add({.kind = Kind::kOpenHold});
    } else {
      expected.effects.Add({.kind = Kind::kCapReached});
    }
  }
  run.Take(Table::LastReleased{.id = kId, .row_goes = row_goes}, expected);
}

[[maybe_unused]] void ProveHoldResult() {
  Case run;
  Expected expected = run.Start();
  expected.refused =
      run.before.asked == Asked::kNo || run.before.asked == Asked::kForOther;
  bool opened = Either("opened");
  if (!expected.refused) {
    expected.state.asked = Asked::kNo;
    if (opened) {
      expected.state.written_fd = kInputFd;
      ++expected.state.held;
    }
    if (run.before.asked == Asked::kRowBack) {
      expected.DropRecord(/*gives_row_back=*/false);
    }
  }
  std::optional<Token> fd;
  if (opened) fd.emplace(kInputFd);
  run.Take(Table::HoldResult{.id = kId, .fd = std::move(fd)}, expected,
           opened ? kInputFd : 0);
}

[[maybe_unused]] void ProveRetired() {
  Case run;
  Expected expected = run.Start();
  bool held = Either("held");
  bool row = Either("row");
  if (int fd = expected.TakeWritten(); fd != 0) {
    expected.effects.Add({.kind = Kind::kClose, .fd = fd});
  }
  if (held && row && run.before.counted) {
    if (run.before.record) expected.DropRecord(/*gives_row_back=*/false);
    expected.state.record = true;
    expected.state.record_fd = kInputFd;
    expected.state.row = kNewRow;
    expected.effects.Add({.kind = Kind::kKeep});
  } else if (held) {
    expected.effects.Add({.kind = Kind::kClose, .fd = kInputFd});
  }
  Table::Retired retired = {
      .id = kId, .held = std::nullopt, .row = std::nullopt};
  if (held) retired.held.emplace(kInputFd);
  if (row) retired.row = kNewRow;
  run.Take(std::move(retired), expected, held ? kInputFd : 0);
}

[[maybe_unused]] void ProveForgot() {
  Case run;
  Expected expected = run.Start();
  uint64_t given = Any64("nlookup");
  std::optional<int> reconcile;
  bool last = expected.Forget(given, reconcile);
  if (reconcile.has_value()) {
    expected.effects.Add({.kind = Kind::kReconcile, .fd = *reconcile});
  }
  if (last) expected.effects.Add({.kind = Kind::kForgetWarnings});
  expected.effects.Add(NoteOf(expected.state));
  run.Take(Table::Forgot{.forget = {.id = kId, .n = given}}, expected);
}

// A batch that names the nodeid twice. Whether the first entry gives back the
// last lookup is fixed, for two runs of half the length.
template <bool kFirstIsTheLast>
[[maybe_unused]] void ProveForgotTwice() {
  Case run;
  Expected expected = run.Start();
  std::vector<Table::Forgetting> forgets = {
      {.id = kId, .n = Any64("nlookup")}, {.id = kId, .n = Any64("nlookup-2")}};
  Assume((run.before.lookups <= forgets[0].n) == kFirstIsTheLast);
  std::optional<int> reconcile;
  int lasts = 0;
  for (const Table::Forgetting &forget : forgets) {
    if (expected.Forget(forget.n, reconcile)) ++lasts;
    expected.effects.Add(NoteOf(expected.state));
  }
  if (reconcile.has_value()) {
    expected.effects.Add({.kind = Kind::kReconcile, .fd = *reconcile});
  }
  for (; lasts > 0; --lasts) {
    expected.effects.Add({.kind = Kind::kForgetWarnings});
  }
  run.Take(Table::ForgotBatch{.forgets = std::move(forgets)}, expected);
}

[[maybe_unused]] void ProveEnd() {
  Case run;
  Expected expected = run.Start();
  if (Either("undone")) {
    if (int fd = expected.TakeWritten(); fd != 0) {
      expected.effects.Add({.kind = Kind::kClose, .fd = fd});
    }
    run.Take(Table::TmpfileUndone{.id = kId}, expected);
    return;
  }
  if (run.before.written) {
    int fd = expected.TakeWritten();
    expected.effects.Add({.kind = Kind::kReconcile, .fd = fd});
  }
  if (run.before.record) expected.DropRecord(run.before.named);
  expected.state.counted = false;
  expected.state.lookups = 0;
  run.Take(Table::Destroyed{}, expected);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::PROVED_INPUT();
  return 0;
}
