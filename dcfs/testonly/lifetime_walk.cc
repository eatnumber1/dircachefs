// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/lifetime_walk.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/overload.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "dcfs/lifetime.h"
#include "dcfs/lifetime_table.h"
#include "dcfs/testonly/life_lines.h"

namespace dcfs {
namespace {

// The bounds: MC_lifetime.cfg's MaxLookups and MaxOpens (lookups counted to
// 2, two opens per nodeid).
constexpr int kMaxLookups = 2;
constexpr int kMaxOpens = 2;
// chosen: far above any count these bounds give (the fake's state has 8
// small fields and the table's projection 3); a table whose state ran away
// (a count that no longer follows the kernel's) stops the walk here instead
// of filling memory.
constexpr size_t kMaxStates = 100'000;

class Ledger;

// A descriptor as the walk gives it to the table: a numbered token whose
// end the ledger hears of, so that the walk knows where each went.
class FakeFd {
 public:
  FakeFd(Ledger *ledger, int64_t token) : ledger_(ledger), token_(token) {}
  FakeFd(FakeFd &&other) noexcept
      : ledger_(other.ledger_), token_(std::exchange(other.token_, -1)) {}
  FakeFd &operator=(FakeFd &&other) noexcept {
    if (this != &other) {
      End();
      ledger_ = other.ledger_;
      token_ = std::exchange(other.token_, -1);
    }
    return *this;
  }
  FakeFd(const FakeFd &) = delete;
  FakeFd &operator=(const FakeFd &) = delete;
  ~FakeFd() { End(); }

  // The token, which this FakeFd no longer holds.
  int64_t Release() && { return std::exchange(token_, -1); }
  int64_t token() const { return token_; }

 private:
  // A token destroyed while still held: closed where it was dropped.
  void End();

  Ledger *ledger_;
  int64_t token_;
};

// Every token given to the table, and where each went: back in an effect
// (returned), or destroyed while held (dropped somewhere, not handed back).
class Ledger {
 public:
  FakeFd Open() {
    given_.insert(next_);
    return {this, next_++};
  }
  absl::Status Return(FakeFd fd) {
    int64_t token = std::move(fd).Release();
    if (!given_.contains(token) || !returned_.insert(token).second) {
      return InternalErrorBuilder()
             << "descriptor " << token << " came back twice, or was never "
             << "given";
    }
    return absl::OkStatus();
  }
  void Destroyed(int64_t token) { destroyed_.insert(token); }
  // The tokens given and neither returned nor destroyed: those the table
  // holds.
  size_t Outstanding() const {
    return given_.size() - returned_.size() - destroyed_.size();
  }
  size_t destroyed() const { return destroyed_.size(); }

 private:
  absl::btree_set<int64_t> given_;
  absl::btree_set<int64_t> returned_;
  absl::btree_set<int64_t> destroyed_;
  int64_t next_ = 0;
};

void FakeFd::End() {
  if (token_ >= 0) ledger_->Destroyed(std::exchange(token_, -1));
}

// The removed record's row: nothing of it is read.
struct WalkRow {};

using Table = LifetimeTable<FakeFd, WalkRow>;

// The fake around the table: the kernel's count and open files (k, op, wo),
// the database's row and its nlink column (row, nl0), the backing
// filesystem's name and O_TMPFILE's I_LINKABLE (named, linkable), and
// whether nothing has happened to the nodeid yet (fresh: only then may a
// CREATE or TMPFILE make it, as LifetimeTrace.tla's T_LifeCreate needs).
struct Env {
  int k = 0;
  int op = 0;
  int wo = 0;
  bool named = false;
  bool row = false;
  bool nl0 = false;
  bool linkable = false;
  bool fresh = true;
  auto operator<=>(const Env &) const = default;
};

// A state of the walk: the fake's, and the table's projection. Complete for
// the table: the one field of its per-nodeid state Of does not show, a
// removed record's `named`, is true exactly when the record exists and the
// object has a name (a record is made only for an object with no name,
// Retired; the only request that names it while the record stays is
// kRelinkEntry, which sets it), and an OpenHold is always answered within
// the request that asked for it.
struct Key {
  Env env;
  uint64_t lk = 0;
  bool rec = false;
  Lifetime::Written wr = Lifetime::Written::kNo;
  auto operator<=>(const Key &) const = default;
};

enum class Kind {
  kLookup,          // LOOKUP by a name (T_LifeLookup)
  kLookupDot,       // LOOKUP of "." or ".." (T_LifeLookupDot)
  kLink,            // LINK of a nodeid with a row (T_LifeLink)
  kRelinkRecorded,  // LINK of a removed object, recorded (T_LifeRelink)
  kRelinkEntry,     // ... whose record failed (T_LifeRelink)
  kCreate,          // T_LifeCreate
  kTmpfile,         // T_LifeTmpfile
  kOpen,            // T_LifeOpen
  kRelease,         // T_LifeRelease
  kRemoved,         // an unlink's or a rename's removal (T_LifeRemoved)
  kForget,          // FORGET (T_LifeForget)
  kBatch,           // FORGET_MULTI's entries (T_LifeForget each)
  kDestroy,         // DESTROY, the stop, the next start (T_LifeDestroy,
                    // T_LifeRestart, T_LifeStart)
  kCrash,           // a crash, the next start (T_LifeCrash, T_LifeStart)
};

struct Action {
  Kind kind = Kind::kLookup;
  bool w = false;                 // kCreate, kOpen, kRelease: may write
  bool hold_ok = true;            // whether an OpenHold it asks for succeeds
  bool name_left = false;         // kRemoved: the object keeps another name
  std::vector<uint64_t> ns = {};  // kForget, kBatch: each entry's nlookup
};

std::string ActionName(const Action &action) {
  static constexpr auto kNames = std::to_array<std::string_view>(
      {"lookup", "lookup_dot", "link", "relink_recorded", "relink_entry",
       "create", "tmpfile", "open", "release", "removed", "forget", "batch",
       "destroy", "crash"});
  return absl::StrCat(kNames[static_cast<size_t>(action.kind)],
                      " w=", static_cast<int>(action.w),
                      " hold_ok=", static_cast<int>(action.hold_ok),
                      " name_left=", static_cast<int>(action.name_left),
                      " n=", absl::StrJoin(action.ns, ","));
}

// Every request with its arguments, in the walk's fixed order; Enabled says
// which the fake offers in a state.
std::vector<Action> Candidates() {
  std::vector<Action> out;
  for (bool hold_ok : {true, false}) {
    out.push_back({.kind = Kind::kLookup, .hold_ok = hold_ok});
  }
  out.push_back({.kind = Kind::kLookupDot});
  out.push_back({.kind = Kind::kLink});
  for (bool hold_ok : {true, false}) {
    out.push_back({.kind = Kind::kRelinkRecorded, .hold_ok = hold_ok});
  }
  out.push_back({.kind = Kind::kRelinkEntry});
  for (bool w : {false, true}) out.push_back({.kind = Kind::kCreate, .w = w});
  out.push_back({.kind = Kind::kTmpfile});
  for (bool w : {false, true}) out.push_back({.kind = Kind::kOpen, .w = w});
  for (bool w : {false, true}) {
    for (bool hold_ok : {true, false}) {
      out.push_back({.kind = Kind::kRelease, .w = w, .hold_ok = hold_ok});
    }
  }
  for (bool name_left : {false, true}) {
    for (bool hold_ok : {true, false}) {
      out.push_back(
          {.kind = Kind::kRemoved, .hold_ok = hold_ok, .name_left = name_left});
    }
  }
  for (uint64_t n = 1; n <= kMaxLookups; ++n) {
    out.push_back({.kind = Kind::kForget, .ns = {n}});
    out.push_back({.kind = Kind::kBatch, .ns = {n}});
  }
  // Two entries of the one nodeid in a batch: the kernel can send them
  // (LifetimeTable's Apply of a ForgotBatch says how).
  for (uint64_t a = 1; a < kMaxLookups; ++a) {
    for (uint64_t b = 1; a + b <= kMaxLookups; ++b) {
      out.push_back({.kind = Kind::kBatch, .ns = {a, b}});
    }
  }
  out.push_back({.kind = Kind::kDestroy});
  out.push_back({.kind = Kind::kCrash});
  return out;
}

std::string_view InputName(const Table::Input &input) {
  static constexpr auto kNames = std::to_array<std::string_view>(
      {"EntryReplied", "WritableOpenBegan", "RowGivenBack", "RecordNamed",
       "LastReleased", "HoldResult", "Retired", "Forgot", "ForgotBatch",
       "TmpfileUndone", "Destroyed"});
  static_assert(std::size(kNames) == std::variant_size_v<Table::Input>);
  return kNames[input.index()];
}

std::string_view EffectName(const Table::Effect &effect) {
  static constexpr auto kNames = std::to_array<std::string_view>(
      {"CloseFd", "KeepRecord", "DropRecord", "OpenHold", "HoldCapReached",
       "LogUndercount", "LastLookupGone", "Reconcile", "ForgetWarnings",
       "Noted"});
  static_assert(std::size(kNames) == std::variant_size_v<Table::Effect>);
  return kNames[effect.index()];
}

// Which token the table holds in each role, as the walk gave them (one
// nodeid, so at most one of each): `held`, the written entry's hold (the
// fd of a HoldResult); `record`, the removed record's (the Retired.held a
// KeepRecord kept); `retired`, the Retired.held of the request being made,
// until the table keeps it (KeepRecord) or hands it back (CloseFd). Each
// token that comes back must be the one its role holds: the count alone
// would pass a table that kept one token in another's place.
struct Roles {
  std::optional<int64_t> held;
  std::optional<int64_t> record;
  std::optional<int64_t> retired;
};

// One nodeid, its table and the fake around it, as a request leaves them;
// with `out`, the lines it writes and the counts.
struct Live {
  Live(size_t max_held, Env start, Ino nodeid)
      : table(std::make_unique<Table>(max_held)),
        env(start),
        id(nodeid),
        cap(max_held) {}

  // First: the table's descriptors end in it, the table's end included.
  Ledger ledger;
  Roles roles;
  std::unique_ptr<Table> table;
  Env env;
  Ino id;
  size_t cap;
  // The request being made: how an OpenHold is answered, and whether one
  // was asked for.
  bool hold_ok = true;
  bool hold_asked = false;
  // The covering walk's output; null while the graph is explored.
  LifetimeWalk *out = nullptr;
  std::string trace;
  int64_t line = 0;
};

Key KeyOf(const Live &live) {
  Lifetime kept = live.table->Of(live.id);
  return Key{.env = live.env,
             .lk = kept.lookups,
             .rec = kept.removed,
             .wr = kept.written};
}

void Write(Live &live, std::string_view cause, std::string_view ev,
           std::string_view fields) {
  if (live.out == nullptr) return;
  absl::StrAppend(&live.out->log, LifeLineText(live.trace, live.id, ++live.line,
                                               cause, ev, fields));
  ++live.out->lines;
}

std::string RowSt(const Live &live) {
  return absl::StrCat(",\"st\":{", LifeRowJson(live.env.row, live.env.nl0),
                      "}");
}

// A step's line: what the table keeps (with the fake's open files as refs)
// and the fake's row.
void Note(Live &live, LifetimeStep step, uint64_t arg, Lifetime kept,
          std::string_view via = "") {
  kept.refs = live.env.op;
  LifeEvent event = LifeStepEvent(step, arg, via);
  Write(live, "LifetimeChanged", event.ev,
        absl::StrCat(event.fields, ",\"st\":{", KeptJson(kept), ",",
                     LifeRowJson(live.env.row, live.env.nl0), "}"));
}

absl::Status Run(Live &live, Table::Input input);

std::string RoleText(const std::optional<int64_t> &role) {
  return role.has_value() ? absl::StrCat("descriptor ", *role) : "none";
}

// `fd` back from the table as `what`: it must be the token `role` holds.
absl::Status ReturnAs(Live &live, FakeFd fd, std::optional<int64_t> &role,
                      std::string_view what) {
  if (role != fd.token()) {
    return InternalErrorBuilder()
           << "descriptor " << fd.token() << " came back as " << what
           << ", which is " << RoleText(role);
  }
  role.reset();
  return live.ledger.Return(std::move(fd));
}

// A descriptor the walk gives the table in a Retired.
FakeFd GiveRetired(Live &live) {
  FakeFd fd = live.ledger.Open();
  live.roles.retired = fd.token();
  return fd;
}

// CloseFd: a written entry's hold (Retired, TmpfileUndone), or the
// Retired.held the table did not keep.
absl::Status CloseFd(Live &live, Table::CloseFd &e) {
  bool hold = live.roles.held == e.fd.token();
  return ReturnAs(live, std::move(e.fd),
                  hold ? live.roles.held : live.roles.retired,
                  hold ? "the written entry's hold, closed"
                       : "the retired descriptor, closed");
}

// KeepRecord: the record keeps this request's Retired.held, in place of
// none (a record it replaced was dropped first).
absl::Status KeepRecord(Live &live) {
  if (!live.roles.retired.has_value() || live.roles.record.has_value()) {
    return InternalErrorBuilder()
           << "a record kept with the retired descriptor "
           << RoleText(live.roles.retired) << " while the record holds "
           << RoleText(live.roles.record);
  }
  live.roles.record = std::exchange(live.roles.retired, std::nullopt);
  return absl::OkStatus();
}

// A removed record goes: a named one's row back first (RecordNamedRow).
absl::Status DropRecord(Live &live, Table::DropRecord &e) {
  if (e.give_row_back) {
    live.env.row = true;
    live.env.nl0 = false;
    if (live.out != nullptr) ++live.out->named_rows_given_back;
  }
  return ReturnAs(live, std::move(e.fd), live.roles.record,
                  "the removed record's");
}

// OpenHold answered as the request says: a new descriptor, or none.
absl::Status AnswerHold(Live &live, const Table::OpenHold &e) {
  live.hold_asked = true;
  std::optional<FakeFd> fd;
  if (live.hold_ok) {
    if (live.roles.held.has_value()) {
      return InternalErrorBuilder()
             << "a hold asked for while the written "
             << "entry holds " << RoleText(live.roles.held);
    }
    fd = live.ledger.Open();
    live.roles.held = fd->token();
  } else if (live.out != nullptr) {
    ++live.out->holds_failed;
  }
  return Run(live, Table::HoldResult{.id = e.id, .fd = std::move(fd)});
}

absl::Status ReturnReconciled(Live &live, Table::Reconcile &e) {
  for (Table::Reconciled &file : e.files) {
    if (file.held.has_value()) {
      RETURN_IF_ERROR(ReturnAs(live, *std::move(file.held), live.roles.held,
                               "the written entry's hold, reconciled"));
    }
  }
  return absl::OkStatus();
}

void CountCap(Live &live) {
  if (live.out != nullptr) ++live.out->cap_reached;
}

// Does what `effect` asks of the shell, as the fake: descriptors back to
// the ledger, a named record's row back, OpenHold answered.
absl::Status Execute(Live &live, Table::Effect &effect) {
  if (live.out != nullptr) ++live.out->effects[std::string(EffectName(effect))];
  return std::visit(
      absl::Overload{
          [&](Table::CloseFd &e) { return CloseFd(live, e); },
          [&](Table::KeepRecord &) { return KeepRecord(live); },
          [&](Table::DropRecord &e) { return DropRecord(live, e); },
          [&](Table::OpenHold &e) { return AnswerHold(live, e); },
          [&](Table::HoldCapReached &) {
            CountCap(live);
            return absl::OkStatus();
          },
          [&](Table::LogUndercount &e) -> absl::Status {
            // The fake's FORGETs never exceed the kernel's count.
            return InternalErrorBuilder()
                   << "a FORGET of " << e.n << " lookups of nodeid " << e.id
                   << " the table counted " << e.counted << " of";
          },
          [&](Table::LastLookupGone &) { return absl::OkStatus(); },
          [&](Table::Reconcile &e) { return ReturnReconciled(live, e); },
          [&](Table::ForgetWarnings &) { return absl::OkStatus(); },
          [&](Table::Noted &e) {
            Note(live, e.step, e.arg, e.after);
            return absl::OkStatus();
          },
      },
      effect);
}

absl::Status Run(Live &live, Table::Input input) {
  std::string name(InputName(input));
  if (live.out != nullptr) ++live.out->inputs[name];
  absl::StatusOr<Table::Effects> effects = live.table->Step(std::move(input));
  if (!effects.ok()) {
    return InternalErrorBuilder()
           << "the table refused " << name
           << ", which the fake offered: " << effects.status();
  }
  for (Table::Effect &effect : *effects) {
    RETURN_IF_ERROR(Execute(live, effect));
  }
  return absl::OkStatus();
}

// The kernel forgets only lookups it holds, all of them only with no file
// open (lifetime.tla's MayForgetS).
bool MayForget(const Env &env, const std::vector<uint64_t> &ns) {
  int forgotten = 0;
  for (uint64_t n : ns) forgotten += static_cast<int>(n);
  return forgotten <= env.k && (forgotten < env.k || env.op == 0);
}

// A LINK of a nodeid with a row: the kernel links only a nodeid it holds,
// and refuses one with no name left unless O_TMPFILE made it linkable
// (fs/namei.c:vfs_link, Linux v7.3-rc7 and v6.12; lifetime.tla's Link).
bool MayLink(const Env &env) {
  return env.row && env.k > 0 && env.k < kMaxLookups &&
         (env.named || env.linkable);
}

// A LINK of a removed object: only an O_TMPFILE one never named
// (lifetime.tla's RelinkRemoved).
bool MayRelink(const Env &env, bool rec) {
  return rec && !env.named && env.linkable && env.k > 0 && env.k < kMaxLookups;
}

bool Enabled(const Live &live, const Action &action) {
  const Env &env = live.env;
  bool rec = live.table->HasRecord(live.id);
  switch (action.kind) {
    case Kind::kLookup:
      return env.named && env.k < kMaxLookups;
    case Kind::kLookupDot:
      return env.row && env.k < kMaxLookups;
    case Kind::kLink:
      return MayLink(env);
    case Kind::kRelinkRecorded:
    case Kind::kRelinkEntry:
      return MayRelink(env, rec);
    case Kind::kCreate:
    case Kind::kTmpfile:
      return env.fresh && !env.named;
    case Kind::kOpen:
      return env.k > 0 && (env.row || rec) && env.op < kMaxOpens;
    case Kind::kRelease:
      return env.op > 0 && (action.w ? env.wo > 0 : env.op > env.wo);
    case Kind::kRemoved:
      // A name to remove; an object that a removed record answers for has one
      // at most, which a relink gave it whose record failed.
      return env.named && !(rec && action.name_left);
    case Kind::kForget:
    case Kind::kBatch:
      return MayForget(env, action.ns);
    case Kind::kDestroy:
    case Kind::kCrash:
      return true;
  }
  return false;
}

// The descriptors the table holds are one per held written_ entry and one
// per removed record, and none was destroyed but by the table's end.
absl::Status CheckDescriptors(const Live &live, size_t destroyed_before,
                              const Action &action) {
  Lifetime kept = live.table->Of(live.id);
  size_t expected = (kept.written == Lifetime::Written::kHeld ? 1 : 0) +
                    (kept.removed ? 1 : 0);
  if (live.ledger.Outstanding() != expected) {
    return InternalErrorBuilder()
           << "after " << ActionName(action) << " the table holds "
           << live.ledger.Outstanding() << " descriptors, not " << expected;
  }
  if (live.ledger.destroyed() != destroyed_before) {
    return InternalErrorBuilder() << "a descriptor was closed inside the "
                                  << "table during " << ActionName(action);
  }
  // And they are the tokens of those roles: the retired one kept or back.
  bool holds = kept.written == Lifetime::Written::kHeld;
  if (live.roles.held.has_value() != holds ||
      live.roles.record.has_value() != kept.removed ||
      live.roles.retired.has_value()) {
    return InternalErrorBuilder()
           << "after " << ActionName(action) << " the table holds a hold "
           << "of " << RoleText(live.roles.held) << ", a record of "
           << RoleText(live.roles.record) << " and a retired "
           << RoleText(live.roles.retired) << " for " << KeptJson(kept);
  }
  return absl::OkStatus();
}

// The next start's sweep (ForgetUnnamedRows): a row with nlink 0 and no
// name goes.
void Start(Live &live) {
  if (live.env.row && live.env.nl0 && !live.env.named) {
    live.env.row = false;
    live.env.nl0 = false;
  }
  Write(live, "RunStarted", "start", RowSt(live));
}

// After a stop or a crash, the kernel holds nothing and the next process
// starts with an empty table.
void NewProcess(Live &live) {
  live.table = std::make_unique<Table>(live.cap);
  live.roles = Roles{};
  live.env.k = 0;
  live.env.op = 0;
  live.env.wo = 0;
  live.env.linkable = false;
}

// The requests, each as the shell will make it: the inputs in the order
// DirCacheFS reaches them, the fake's state changed where the database or
// the kernel would change, and the request's line.

absl::Status MakeLookup(Live &live) {
  Env &env = live.env;
  if (live.table->HasRecord(live.id)) {
    // The resolve reinstated its row (UpsertInode through the record's
    // identity), and the reply settles it (SettleReinstated).
    env.row = true;
    env.nl0 = false;
    RETURN_IF_ERROR(Run(live, Table::RowGivenBack{.id = live.id}));
  } else if (!env.row) {
    env.row = true;
    env.nl0 = false;
  }
  RETURN_IF_ERROR(Run(live, Table::EntryReplied{.id = live.id}));
  ++env.k;
  env.fresh = false;
  Note(live, LifetimeStep::kLookup, 0, live.table->Of(live.id), "lookup");
  return absl::OkStatus();
}

absl::Status MakeLookupDot(Live &live) {
  RETURN_IF_ERROR(Run(live, Table::EntryReplied{.id = live.id}));
  ++live.env.k;
  Note(live, LifetimeStep::kLookup, 0, live.table->Of(live.id), "dot");
  return absl::OkStatus();
}

absl::Status MakeLink(Live &live) {
  live.env.named = true;
  live.env.linkable = false;
  live.env.nl0 = false;
  RETURN_IF_ERROR(Run(live, Table::EntryReplied{.id = live.id}));
  ++live.env.k;
  Note(live, LifetimeStep::kLookup, 0, live.table->Of(live.id), "link");
  return absl::OkStatus();
}

// LinkRemoved: the row recorded (`recorded`), or the record failed and
// notes the name.
absl::Status MakeRelink(Live &live, bool recorded) {
  Env &env = live.env;
  env.named = true;
  env.linkable = false;
  if (recorded) {
    env.row = true;
    env.nl0 = false;
    RETURN_IF_ERROR(Run(live, Table::RowGivenBack{.id = live.id}));
  } else {
    RETURN_IF_ERROR(Run(live, Table::RecordNamed{.id = live.id}));
  }
  RETURN_IF_ERROR(Run(live, Table::EntryReplied{.id = live.id}));
  ++env.k;
  Note(live, LifetimeStep::kLookup, 0, live.table->Of(live.id), "link");
  return absl::OkStatus();
}

// CREATE (`tmpfile` false: open for writing iff `w`) or TMPFILE.
absl::Status MakeCreate(Live &live, bool tmpfile, bool w) {
  Env &env = live.env;
  env.row = true;
  env.nl0 = tmpfile;
  env.named = !tmpfile;
  env.linkable = tmpfile;
  if (w) RETURN_IF_ERROR(Run(live, Table::WritableOpenBegan{.id = live.id}));
  env.op = 1;
  env.wo = w ? 1 : 0;
  RETURN_IF_ERROR(Run(live, Table::EntryReplied{.id = live.id}));
  env.k = 1;
  env.fresh = false;
  Note(live, tmpfile ? LifetimeStep::kTmpfile : LifetimeStep::kCreated,
       w && !tmpfile ? 1 : 0, live.table->Of(live.id));
  return absl::OkStatus();
}

absl::Status MakeOpen(Live &live, bool w) {
  if (w) RETURN_IF_ERROR(Run(live, Table::WritableOpenBegan{.id = live.id}));
  ++live.env.op;
  if (w) ++live.env.wo;
  Note(live, LifetimeStep::kOpened, w ? 1 : 0, live.table->Of(live.id));
  return absl::OkStatus();
}

// The last release retires the row of an object with no link left
// (Release's delete_row), after its hold (Release, then RetireRemoved with
// the shared descriptor).
absl::Status LastRelease(Live &live) {
  Env &env = live.env;
  bool row_goes = env.row && !env.named;
  RETURN_IF_ERROR(
      Run(live, Table::LastReleased{.id = live.id, .row_goes = row_goes}));
  env.op = 0;
  if (!row_goes) return absl::OkStatus();
  env.row = false;
  env.nl0 = false;
  return Run(live,
             Table::Retired{
                 .id = live.id, .held = GiveRetired(live), .row = WalkRow{}});
}

absl::Status MakeRelease(Live &live, bool w) {
  if (live.env.op > 1) {
    --live.env.op;
  } else {
    RETURN_IF_ERROR(LastRelease(live));
  }
  if (w) --live.env.wo;
  Note(live, LifetimeStep::kReleased, w ? 1 : 0, live.table->Of(live.id));
  return absl::OkStatus();
}

// An unlink or a rename over the object: the resolve records the row, or gives
// a removed record's object its row back; HoldForRemoval holds the object if
// the kernel holds the nodeid; phase 3 settles it (SettleRemoval), and then the
// record goes, if no other has taken its place (SettleReinstated).
absl::Status MakeRemoved(Live &live, bool name_left) {
  Env &env = live.env;
  if (!env.row) {
    env.row = true;
    env.nl0 = false;
  }
  bool held = live.table->Counted(live.id).has_value();
  env.named = name_left;
  env.fresh = false;
  if (env.op > 0 || name_left) {
    env.nl0 = env.op > 0 && !name_left;
    if (live.table->HasRecord(live.id)) {
      RETURN_IF_ERROR(Run(live, Table::RowGivenBack{.id = live.id}));
    }
  } else {
    env.row = false;
    env.nl0 = false;
    std::optional<FakeFd> fd;
    if (held) fd = GiveRetired(live);
    RETURN_IF_ERROR(
        Run(live, Table::Retired{
                      .id = live.id, .held = std::move(fd), .row = WalkRow{}}));
  }
  Note(live, LifetimeStep::kRemoved, held ? 1 : 0, live.table->Of(live.id));
  return absl::OkStatus();
}

// FORGET, or a FORGET_MULTI's entries (`batch`), each of the nodeid.
absl::Status MakeForget(Live &live, const std::vector<uint64_t> &ns,
                        bool batch) {
  if (batch) {
    Table::ForgotBatch forgets;
    for (uint64_t n : ns) forgets.forgets.push_back({.id = live.id, .n = n});
    RETURN_IF_ERROR(Run(live, std::move(forgets)));
  } else {
    RETURN_IF_ERROR(
        Run(live, Table::Forgot{.forget = {.id = live.id, .n = ns[0]}}));
  }
  for (uint64_t n : ns) live.env.k -= static_cast<int>(n);
  // The kernel's inode, and its I_LINKABLE, go with its last lookup
  // (lifetime.tla's LinkableKept).
  if (live.env.k == 0) live.env.linkable = false;
  return absl::OkStatus();
}

// DESTROY, the stop and the next start: DESTROY hands every descriptor
// back before the process ends.
absl::Status MakeDestroy(Live &live, const Action &action,
                         size_t destroyed_before) {
  RETURN_IF_ERROR(Run(live, Table::Destroyed{}));
  Write(live, "Destroyed", "destroy", RowSt(live));
  RETURN_IF_ERROR(CheckDescriptors(live, destroyed_before, action));
  NewProcess(live);
  Write(live, "RunStarting", "restart", RowSt(live));
  Start(live);
  return absl::OkStatus();
}

// A crash and the next start: the process ends with whatever the table
// held.
absl::Status MakeCrash(Live &live, const Action &action) {
  NewProcess(live);
  Write(live, "RunStarting", "crash", RowSt(live));
  Start(live);
  return CheckDescriptors(live, live.ledger.destroyed(), action);
}

// Makes request `action` of the table (the Make* above), then checks the
// descriptors it holds.
absl::Status Request(Live &live, const Action &action,
                     size_t destroyed_before) {
  switch (action.kind) {
    case Kind::kLookup:
      return MakeLookup(live);
    case Kind::kLookupDot:
      return MakeLookupDot(live);
    case Kind::kLink:
      return MakeLink(live);
    case Kind::kRelinkRecorded:
    case Kind::kRelinkEntry:
      return MakeRelink(live, action.kind == Kind::kRelinkRecorded);
    case Kind::kCreate:
    case Kind::kTmpfile:
      return MakeCreate(live, action.kind == Kind::kTmpfile,
                        action.kind == Kind::kTmpfile || action.w);
    case Kind::kOpen:
      return MakeOpen(live, action.w);
    case Kind::kRelease:
      return MakeRelease(live, action.w);
    case Kind::kRemoved:
      return MakeRemoved(live, action.name_left);
    case Kind::kForget:
    case Kind::kBatch:
      return MakeForget(live, action.ns, action.kind == Kind::kBatch);
    case Kind::kDestroy:
      return MakeDestroy(live, action, destroyed_before);
    case Kind::kCrash:
      return MakeCrash(live, action);
  }
  return InternalErrorBuilder()
         << "no request of kind " << static_cast<int>(action.kind);
}

absl::Status Make(Live &live, const Action &action) {
  live.hold_ok = action.hold_ok;
  live.hold_asked = false;
  size_t destroyed_before = live.ledger.destroyed();
  RETURN_IF_ERROR(Request(live, action, destroyed_before));
  // DESTROY and a crash check theirs, around the process's end.
  if (action.kind == Kind::kDestroy || action.kind == Kind::kCrash) {
    return absl::OkStatus();
  }
  return CheckDescriptors(live, destroyed_before, action);
}

// The two roots: a nodeid of an object that has a name (a LOOKUP hands it
// out), and one of an object not made yet (a CREATE or TMPFILE makes it).
constexpr std::array kRoots = {Env{.named = true}, Env{.named = false}};

struct Edge {
  Action action;
  size_t to;
};

struct Node {
  Key key;
  size_t root;
  std::vector<Action> path = {};
};

struct Graph {
  std::vector<Node> nodes;
  std::vector<std::vector<Edge>> edges;
  std::vector<size_t> roots;
};

// A live nodeid in `node`'s state, made by its path from its root.
absl::StatusOr<std::unique_ptr<Live>> Replay(const LifetimeWalkOptions &options,
                                             const Node &node) {
  auto live = std::make_unique<Live>(options.max_held, kRoots[node.root],
                                     options.first_id);
  for (const Action &action : node.path) RETURN_IF_ERROR(Make(*live, action));
  return live;
}

// The state `action` leads to from `from`, or nullopt if the fake does not
// offer it there, or if it is a failing hold that the request never asked
// for (the same edge as the succeeding one).
absl::StatusOr<std::optional<Key>> Successor(const LifetimeWalkOptions &options,
                                             const Node &from,
                                             const Action &action) {
  ASSIGN_OR_RETURN(std::unique_ptr<Live> live, Replay(options, from));
  if (!Enabled(*live, action)) return std::nullopt;
  if (absl::Status made = Make(*live, action); !made.ok()) {
    return InternalErrorBuilder()
           << "from the state of path ["
           << absl::StrJoin(from.path, "; ",
                            [](std::string *out, const Action &a) {
                              absl::StrAppend(out, ActionName(a));
                            })
           << "], " << ActionName(action) << ": " << made;
  }
  if (!action.hold_ok && !live->hold_asked) return std::nullopt;
  return KeyOf(*live);
}

absl::StatusOr<Graph> Explore(const LifetimeWalkOptions &options) {
  Graph graph;
  absl::btree_map<Key, size_t> index;
  std::deque<size_t> queue;
  std::vector<Action> candidates = Candidates();
  auto add = [&](Node node) -> size_t {
    auto [it, added] = index.try_emplace(node.key, graph.nodes.size());
    if (added) {
      graph.nodes.push_back(std::move(node));
      graph.edges.emplace_back();
      queue.push_back(it->second);
    }
    return it->second;
  };
  for (size_t root = 0; root < std::size(kRoots); ++root) {
    Live live(options.max_held, kRoots[root], options.first_id);
    graph.roots.push_back(add(Node{.key = KeyOf(live), .root = root}));
  }
  while (!queue.empty()) {
    if (graph.nodes.size() > kMaxStates) {
      return InternalErrorBuilder() << "more than " << kMaxStates << " states";
    }
    size_t from = queue.front();
    queue.pop_front();
    for (const Action &action : candidates) {
      ASSIGN_OR_RETURN(std::optional<Key> key,
                       Successor(options, graph.nodes[from], action));
      if (!key.has_value()) continue;
      std::vector<Action> path = graph.nodes[from].path;
      path.push_back(action);
      size_t to = add(Node{.key = *key,
                           .root = graph.nodes[from].root,
                           .path = std::move(path)});
      graph.edges[from].push_back(Edge{.action = action, .to = to});
    }
  }
  return graph;
}

// The edges, from `from`, to the nearest node with an edge not taken yet
// (breadth first, in edge order), and that edge; nullopt if none is
// reachable.
std::optional<std::vector<std::pair<size_t, size_t>>> PathToUntaken(
    const Graph &graph,
    const absl::btree_set<std::pair<size_t, size_t>> &untaken, size_t from) {
  absl::btree_map<size_t, std::pair<size_t, size_t>>
      came_by;  // node -> (node, edge)
  absl::btree_set<size_t> seen = {from};
  std::deque<size_t> queue = {from};
  while (!queue.empty()) {
    size_t at = queue.front();
    queue.pop_front();
    for (size_t e = 0; e < graph.edges[at].size(); ++e) {
      if (!untaken.contains({at, e})) continue;
      std::vector<std::pair<size_t, size_t>> path = {{at, e}};
      for (size_t back = at; back != from; back = came_by[back].first) {
        path.push_back(came_by[back]);
      }
      absl::c_reverse(path);
      return path;
    }
    for (size_t e = 0; e < graph.edges[at].size(); ++e) {
      size_t to = graph.edges[at][e].to;
      if (seen.insert(to).second) {
        came_by[to] = {at, e};
        queue.push_back(to);
      }
    }
  }
  return std::nullopt;
}

// One trace: a fresh nodeid from `root`, taking the nearest edge not taken
// yet, by the shortest path, until none is reachable.
absl::Status WalkOneTrace(const LifetimeWalkOptions &options,
                          const Graph &graph, size_t root, Ino id,
                          absl::btree_set<std::pair<size_t, size_t>> &untaken,
                          LifetimeWalk &walk) {
  Live live(options.max_held, kRoots[graph.nodes[root].root], id);
  live.out = &walk;
  live.trace = options.trace;
  Write(live, "LifetimeChanged", "begin",
        absl::StrCat(",\"st\":{", KeptJson(Lifetime{}), ",",
                     LifeRowJson(live.env.row, live.env.nl0), "}"));
  size_t at = root;
  while (std::optional<std::vector<std::pair<size_t, size_t>>> path =
             PathToUntaken(graph, untaken, at)) {
    for (auto [from, e] : *path) {
      const Edge &edge = graph.edges[from][e];
      RETURN_IF_ERROR(Make(live, edge.action));
      if (KeyOf(live) != graph.nodes[edge.to].key) {
        return InternalErrorBuilder()
               << ActionName(edge.action) << " did not reach the state "
               << "it reached while the graph was explored";
      }
      untaken.erase({from, e});
      at = edge.to;
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<LifetimeWalk> WalkLifetimes(const LifetimeWalkOptions &options) {
  ASSIGN_OR_RETURN(Graph graph, Explore(options));
  LifetimeWalk walk;
  walk.states = static_cast<int64_t>(graph.nodes.size());
  absl::btree_set<std::pair<size_t, size_t>> untaken;
  for (size_t at = 0; at < graph.edges.size(); ++at) {
    for (size_t e = 0; e < graph.edges[at].size(); ++e) untaken.insert({at, e});
  }
  walk.edges = static_cast<int64_t>(untaken.size());
  Ino id = options.first_id;
  for (size_t root : graph.roots) {
    while (PathToUntaken(graph, untaken, root).has_value()) {
      RETURN_IF_ERROR(WalkOneTrace(options, graph, root, id++, untaken, walk));
      ++walk.traces;
    }
  }
  return walk;
}

absl::StatusOr<std::vector<LifetimeWalk>> WalkBothCaps() {
  std::vector<LifetimeWalk> walks;
  Ino first_id = 2;
  for (size_t max_held : {size_t{1}, size_t{0}}) {
    ASSIGN_OR_RETURN(LifetimeWalk walk, WalkLifetimes({.max_held = max_held,
                                                       .trace = "walk",
                                                       .first_id = first_id}));
    first_id += walk.traces;
    walks.push_back(std::move(walk));
  }
  return walks;
}

}  // namespace dcfs
