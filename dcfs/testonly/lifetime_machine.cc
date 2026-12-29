// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/lifetime_machine.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "bedrock/state_machine/state_machine.h"
#include "dcfs/lifetime.h"
#include "dcfs/lifetime_table.h"

namespace dcfs {
namespace {

using State = LifetimeMachine::State;
using Nodeid = LifetimeMachine::Nodeid;
using Object = LifetimeMachine::Object;
using Run = LifetimeMachine::Run;
using Steps = std::vector<bedrock::MachineStep<State>>;
using Written = Lifetime::Written;

constexpr size_t kIds = LifetimeMachine::kIds;
constexpr size_t kObjects = LifetimeMachine::kObjects;
constexpr uint8_t kNoId = LifetimeMachine::kNoId;
constexpr uint8_t kNoObject = LifetimeMachine::kNoObject;

// Neither a descriptor nor a row is looked at.
struct Descriptor {};
struct Row {};
using Table = LifetimeTable<Descriptor, Row>;

bool IsNamed(const State &state, uint8_t object) {
  return absl::c_linear_search(state.names, object);
}

// A request may start.
bool IsUp(const State &state) {
  return state.run == Run::kUp && state.removal == kNoId;
}

// dcfs's table with what `state` says that it keeps.
class Dcfs {
 public:
  // An OpenHold is answered with a descriptor if `opens`: a limit on them that
  // is reached leaves the same as none.
  Dcfs(State &state, bool opens) : state_(state) {
    for (uint8_t id = 0; id < kIds; ++id) Fill(id, state.ids[id]);
    for (uint8_t id = 0; id < kIds; ++id) {
      Lifetime kept = table_.Of(id);
      CHECK_EQ(kept.lookups, state.ids[id].counted);
      CHECK_EQ(kept.removed, state.ids[id].removed);
      CHECK(kept.written == state.ids[id].written);
    }
    opens_ = opens;
    asked_ = false;
  }

  // Gives the table `input` and does what it answers.
  void Step(Table::Input input) {
    std::vector<Table::Input> inputs;
    inputs.push_back(std::move(input));
    while (!inputs.empty()) {
      absl::StatusOr<Table::Effects> effects =
          table_.Step(std::move(inputs.back()));
      inputs.pop_back();
      CHECK_OK(effects);
      for (const Table::Effect &effect : *effects) Do(effect, inputs);
    }
  }

  // Writes what the table keeps now into the state.
  void Keep() {
    for (uint8_t id = 0; id < kIds; ++id) {
      Lifetime kept = table_.Of(id);
      state_.ids[id].counted = kept.lookups;
      state_.ids[id].removed = kept.removed;
      state_.ids[id].written = kept.written;
    }
  }

  // Whether the answer to an OpenHold mattered.
  bool asked() const { return asked_; }

 private:
  // Does what the table asks for, and adds its answer to `inputs`.
  void Do(const Table::Effect &effect, std::vector<Table::Input> &inputs) {
    if (const auto *hold = std::get_if<Table::OpenHold>(&effect)) {
      asked_ = true;
      inputs.emplace_back(Table::HoldResult{
          .id = hold->id,
          .fd = opens_ ? std::optional(Descriptor{}) : std::nullopt});
    } else if (const auto *drop = std::get_if<Table::DropRecord>(&effect)) {
      Nodeid &id = state_.ids[static_cast<size_t>(drop->id)];
      id.record_named = false;
      if (!drop->give_row_back) return;
      id.row = true;
      id.unlinked = false;
    } else if (std::holds_alternative<Table::LogUndercount>(effect)) {
      state_.undercounted = true;
    }
  }

  void Fill(uint8_t id, const Nodeid &kept) {
    for (uint64_t i = 0; i < kept.counted; ++i) {
      Step(Table::EntryReplied{.id = id});
    }
    if (kept.removed) {
      Step(Table::Retired{.id = id, .held = Descriptor{}, .row = Row{}});
      if (kept.record_named) Step(Table::RecordNamed{.id = id});
    }
    if (kept.written != Written::kNo) {
      Step(Table::WritableOpenBegan{.id = id});
    }
    if (kept.written == Written::kHeld) {
      Step(Table::LastReleased{.id = id, .row_goes = false});
    }
  }

  State &state_;
  bool opens_ = true;
  bool asked_ = false;
  // Enough for each.
  Table table_{kIds};
};

// Adds the step called `name`, in which `change` changes the state and gives
// the table its inputs. If it asks for a hold, there are two: it can be opened,
// or not.
template <typename Change>
void Add(Steps &steps, const State &state, std::string_view name, size_t number,
         Change change) {
  for (bool opens : {true, false}) {
    State next = state;
    Dcfs dcfs(next, opens);
    change(next, dcfs);
    dcfs.Keep();
    steps.push_back({.name = name, .number = number, .next = next});
    if (!dcfs.asked()) return;
  }
}

// An object that nothing names and that no descriptor of dcfs's holds is
// freed.
void Free(State &state) {
  std::array<bool, kObjects + 1> pinned = {};
  for (uint8_t id = 0; id < kIds; ++id) {
    const Nodeid &one = state.ids[id];
    if (one.opens > 0 || one.written == Written::kHeld || one.removed ||
        (state.removal == id && state.removal_held)) {
      pinned[one.object] = true;
    }
  }
  for (uint8_t object = 0; object < kObjects; ++object) {
    if (state.objects[object] == Object::kAlive && !IsNamed(state, object) &&
        !pinned[object]) {
      state.objects[object] = Object::kDead;
    }
  }
}

// As Add, for a step that may free an object.
template <typename Change>
void AddFreeing(Steps &steps, const State &state, std::string_view name,
                size_t number, Change change) {
  size_t before = steps.size();
  Add(steps, state, name, number, change);
  for (size_t i = before; i < steps.size(); ++i) Free(steps[i].next);
}

// The nodeid whose removed record answers for `object`, or kNoId.
uint8_t RecordOf(const State &state, uint8_t object) {
  for (uint8_t id = 0; id < kIds; ++id) {
    if (state.ids[id].removed && state.ids[id].object == object) return id;
  }
  return kNoId;
}

// A resolve records it (UpsertInode), or a TMPFILE an `unlinked` one.
void RecordRow(State &state, uint8_t id, uint8_t object, bool unlinked) {
  if (state.ids[id].row) return;
  state.ids[id].row = true;
  state.ids[id].unlinked = unlinked;
  state.ids[id].object = object;
  state.next_id = id + 1;
}

// An entry reply hands `id` out.
void Reply(State &state, Dcfs &dcfs, uint8_t id) {
  Nodeid &one = state.ids[id];
  if (one.lookups == 0) one.given_for = one.object;
  ++one.lookups;
  dcfs.Step(Table::EntryReplied{.id = id});
}

// `id` is open, for writing if `writes`.
void Open(State &state, Dcfs &dcfs, uint8_t id, bool writes) {
  Nodeid &one = state.ids[id];
  ++one.opens;
  if (!writes) return;
  ++one.writable;
  one.wrote = true;
  dcfs.Step(Table::WritableOpenBegan{.id = id});
}

// RetireRemoved: the row goes, with a descriptor on the object if `held`.
void Retire(State &state, Dcfs &dcfs, uint8_t id, bool held) {
  state.ids[id].row = false;
  state.ids[id].unlinked = false;
  dcfs.Step(
      Table::Retired{.id = id,
                     .held = held ? std::optional(Descriptor{}) : std::nullopt,
                     .row = Row{}});
}

// RELEASE of an open of `id` that may write if `writes`.
void AddRelease(const State &state, uint8_t id, bool writes, Steps &steps) {
  const Nodeid &one = state.ids[id];
  if (writes ? one.writable == 0 : one.opens == one.writable) return;
  AddFreeing(steps, state, "Release", id, [&](State &next, Dcfs &dcfs) {
    --next.ids[id].opens;
    if (writes) --next.ids[id].writable;
    if (next.ids[id].opens > 0) return;
    bool row_goes = one.row && !IsNamed(state, one.object);
    dcfs.Step(Table::LastReleased{.id = id, .row_goes = row_goes});
    if (row_goes) Retire(next, dcfs, id, /*held=*/true);
  });
}

// Phase 3 of the removal (SettleRemoval).
void AddSettle(const State &state, Steps &steps) {
  if (state.run != Run::kUp || state.removal == kNoId) return;
  uint8_t id = state.removal;
  const Nodeid &one = state.ids[id];
  AddFreeing(steps, state, "Settle", id, [&](State &next, Dcfs &dcfs) {
    bool named = IsNamed(state, one.object);
    next.removal = kNoId;
    next.removal_held = false;
    if (one.opens == 0 && !named) {
      Retire(next, dcfs, id, state.removal_held);
      return;
    }
    next.ids[id].unlinked = !named;
    // The resolve gave the row back.
    if (one.removed) dcfs.Step(Table::RowGivenBack{.id = id});
  });
}

// The kernel holds nothing of a nodeid any more.
void LetGo(Nodeid &id) {
  id.lookups = 0;
  id.given_for = kNoObject;
  id.opens = 0;
  id.writable = 0;
  id.wrote = false;
}

// ForgetUnnamedRows, at every start: the rows of files that nothing names.
void Sweep(State &state) {
  for (Nodeid &id : state.ids) {
    if (!id.row || !id.unlinked || IsNamed(state, id.object)) continue;
    id.row = false;
    id.unlinked = false;
  }
}

// The next start: the sweep, and the list of rows to probe, if there is one to
// probe and the start does not skip that.
void AddRestart(const State &state, Steps &steps) {
  if (state.run != Run::kDown) return;
  if (state.clean || state.carried || state.cut == kNoId) {
    Add(steps, state, "Restart", 0, [](State &next, Dcfs &) {
      next.queued = {};
      next.run = Run::kUp;
      next.carried = next.cut != kNoId;
      Sweep(next);
    });
  }
  if (state.cut == kNoId) return;
  Add(steps, state, "RestartAndProbe", 0, [](State &next, Dcfs &) {
    next.queued = {};
    next.queued[next.cut] = true;
    next.run = Run::kProbing;
    next.carried = false;
    Sweep(next);
  });
}

// ProbeRecoveredRows, of one row: the object has no link left, or the backing
// says ESTALE, as it may of one that the disk cannot read.
void AddProbe(const State &state, uint8_t id, Steps &steps) {
  if (!state.queued[id]) return;
  Add(steps, state, "ProbeRow", id, [&](State &next, Dcfs &) {
    next.queued[id] = false;
    if (next.ids[id].row) next.untold[id] = true;
  });
  if (state.objects[state.ids[id].object] != Object::kDead) return;
  Add(steps, state, "ProbeRowGone", id, [&](State &next, Dcfs &) {
    next.queued[id] = false;
    next.ids[id].row = false;
    next.ids[id].unlinked = false;
  });
}

void AddProbes(const State &state, Steps &steps) {
  if (state.run != Run::kProbing) return;
  for (uint8_t id = 0; id < kIds; ++id) AddProbe(state, id, steps);
  if (!absl::c_linear_search(state.queued, true)) {
    Add(steps, state, "ProbesDone", 0,
        [](State &next, Dcfs &) { next.run = Run::kUp; });
  }
}

// syncfs, and then the dirty set is empty.
void AddSyncPoint(const State &state, Steps &steps) {
  if (!IsUp(state) || state.cut == kNoId) return;
  Add(steps, state, "SyncPoint", 0, [](State &next, Dcfs &) {
    next.cut = kNoId;
    next.carried = false;
  });
}

// What dcfs answers a request for `id` with: an object, or ESTALE.
uint8_t Resolve(const State &state, uint8_t id) {
  const Nodeid &one = state.ids[id];
  bool found =
      one.removed || (one.row && state.objects[one.object] == Object::kAlive);
  return found ? one.object : kNoObject;
}

// How many lookups of each nodeid the kernel forgets at once.
using Counts = std::array<uint64_t, kIds>;

// The kernel forgets a nodeid's last lookups only once no file of it is open.
bool MayForget(const State &state, const Counts &counts) {
  for (uint8_t id = 0; id < kIds; ++id) {
    const Nodeid &one = state.ids[id];
    if (counts[id] == 0) continue;
    if (std::cmp_greater(counts[id], one.lookups)) return false;
    if (std::cmp_equal(counts[id], one.lookups) && one.opens > 0) return false;
  }
  return true;
}

void Forget(State &state, Dcfs &dcfs, const Counts &counts) {
  Table::ForgotBatch batch;
  for (uint8_t id = 0; id < kIds; ++id) {
    if (counts[id] == 0) continue;
    Nodeid &one = state.ids[id];
    batch.forgets.push_back({.id = id, .n = counts[id]});
    one.lookups -= static_cast<int>(counts[id]);
    if (one.lookups > 0) continue;
    // The kernel's inode goes, and its I_LINKABLE.
    one.given_for = kNoObject;
    one.wrote = false;
    if (one.object != kNoObject) state.linkable[one.object] = false;
  }
  dcfs.Step(std::move(batch));
}

// A claim about each nodeid.
template <typename Holds>
auto EachId(Holds holds) {
  return [holds](const State &state) {
    for (uint8_t id = 0; id < kIds; ++id) {
      if (!holds(state, id, state.ids[id])) return false;
    }
    return true;
  };
}

}  // namespace

State LifetimeMachine::Start() {
  State state;
  // Each name has an object, and one is not made yet.
  for (uint8_t name = 0; name < kNames; ++name) {
    state.names[name] = name;
    state.objects[name] = Object::kAlive;
  }
  return state;
}

uint8_t LifetimeMachine::RowFor(const State &state, uint8_t object) const {
  for (uint8_t id = 0; id < kIds; ++id) {
    if (state.ids[id].row && state.ids[id].object == object) return id;
  }
  return std::cmp_less(state.next_id, options_.ids) ? state.next_id : kNoId;
}

// LOOKUP of `name`: its row, found or made, handed out. An object that a
// removed record answers for gets its row back (UpsertInode, NoteRowBack).
void LifetimeMachine::AddLookups(const State &state, uint8_t name,
                                 Steps &steps) const {
  uint8_t object = state.names[name];
  if (object == kNoObject) return;
  if (uint8_t id = RecordOf(state, object); id != kNoId) {
    if (state.ids[id].lookups == options_.max_lookups) return;
    Add(steps, state, "Lookup", name, [&](State &next, Dcfs &dcfs) {
      next.ids[id].row = true;
      next.ids[id].unlinked = false;
      dcfs.Step(Table::RowGivenBack{.id = id});
      Reply(next, dcfs, id);
    });
    return;
  }
  uint8_t id = RowFor(state, object);
  if (id == kNoId || state.ids[id].lookups == options_.max_lookups) return;
  Add(steps, state, "Lookup", name, [&](State &next, Dcfs &dcfs) {
    RecordRow(next, id, object, /*unlinked=*/false);
    Reply(next, dcfs, id);
  });
}

// A new file, open (for writing if `writes`), at `name` by a CREATE, or without
// a name by a TMPFILE.
void LifetimeMachine::AddNewFile(const State &state,
                                 std::optional<uint8_t> name, bool writes,
                                 Steps &steps) const {
  const auto *unborn = absl::c_find(state.objects, Object::kUnborn);
  if (unborn == state.objects.end() ||
      std::cmp_equal(state.next_id, options_.ids)) {
    return;
  }
  auto object = static_cast<uint8_t>(unborn - state.objects.begin());
  auto make = [&](State &next, Dcfs &dcfs) {
    uint8_t id = next.next_id;
    next.objects[object] = Object::kAlive;
    next.linkable[object] = !name.has_value();
    if (name.has_value()) next.names[*name] = object;
    RecordRow(next, id, object, /*unlinked=*/!name.has_value());
    Reply(next, dcfs, id);
    Open(next, dcfs, id, writes);
  };
  if (!name.has_value()) {
    Add(steps, state, "Tmpfile", 0, make);
  } else if (state.names[*name] == kNoObject) {
    Add(steps, state, "Create", *name, make);
  }
}

// UNLINK of `name`, or a RENAME of `source` over it: the resolve,
// HoldForRemoval and the system call.
void LifetimeMachine::AddRemove(const State &state, uint8_t name,
                                std::optional<uint8_t> source,
                                Steps &steps) const {
  uint8_t object = state.names[name];
  if (object == kNoObject) return;
  if (source.has_value() &&
      (*source == name || state.names[*source] == kNoObject ||
       state.names[*source] == object)) {
    return;
  }
  uint8_t recorded = RecordOf(state, object);
  uint8_t id = recorded != kNoId ? recorded : RowFor(state, object);
  if (id == kNoId) return;
  AddFreeing(steps, state, "Remove", name, [&](State &next, Dcfs &) {
    if (recorded != kNoId) {
      // Its record goes only at the request's end (SettleReinstated).
      next.ids[id].row = true;
      next.ids[id].unlinked = false;
    } else {
      RecordRow(next, id, object, /*unlinked=*/false);
    }
    next.removal = id;
    next.removal_held = state.ids[id].counted > 0;
    next.names[name] = kNoObject;
    if (source.has_value()) {
      std::swap(next.names[name], next.names[*source]);
    }
  });
}

// LINK of `id` to `name`, which nothing has: of an object with a row, or of a
// removed one (DirCacheFS::LinkRemoved).
void LifetimeMachine::AddLinks(const State &state, uint8_t id, uint8_t name,
                               Steps &steps) const {
  const Nodeid &one = state.ids[id];
  if (one.lookups == options_.max_lookups || state.names[name] != kNoObject) {
    return;
  }
  if (one.row && one.lookups > 0 &&
      state.objects[one.object] == Object::kAlive &&
      (IsNamed(state, one.object) || state.linkable[one.object])) {
    Add(steps, state, "Link", id, [&](State &next, Dcfs &dcfs) {
      next.names[name] = one.object;
      next.linkable[one.object] = false;
      next.ids[id].unlinked = false;
      Reply(next, dcfs, id);
    });
  }
  if (!one.removed || !state.linkable[one.object]) return;
  Add(steps, state, "RelinkRecorded", id, [&](State &next, Dcfs &dcfs) {
    next.names[name] = one.object;
    next.linkable[one.object] = false;
    next.ids[id].row = true;
    next.ids[id].unlinked = false;
    dcfs.Step(Table::RowGivenBack{.id = id});
    Reply(next, dcfs, id);
  });
  // The record failed, so the removed record is told of the name. The reply
  // hands the nodeid out, or is EEXIST, after which the kernel keeps
  // I_LINKABLE.
  for (bool replies : {true, false}) {
    Add(steps, state, "RelinkNoted", id, [&](State &next, Dcfs &dcfs) {
      next.names[name] = one.object;
      next.ids[id].record_named = true;
      dcfs.Step(Table::RecordNamed{.id = id});
      if (!replies) return;
      next.linkable[one.object] = false;
      Reply(next, dcfs, id);
    });
  }
}

void LifetimeMachine::AddOpens(const State &state, uint8_t id, bool writes,
                               Steps &steps) const {
  const Nodeid &one = state.ids[id];
  if (one.lookups == 0 || one.opens == options_.max_opens ||
      Resolve(state, id) == kNoObject) {
    return;
  }
  Add(steps, state, "Open", id,
      [&](State &next, Dcfs &dcfs) { Open(next, dcfs, id, writes); });
}

// FORGET_MULTI, of any number of lookups of each nodeid. A FORGET is one of a
// single nodeid.
void LifetimeMachine::AddForgets(const State &state, Steps &steps) const {
  auto counts_of_one = static_cast<size_t>(options_.max_lookups) + 1;
  size_t choices = 1;
  for (size_t id = 0; id < kIds; ++id) choices *= counts_of_one;
  // Each choice of a count for each nodeid, but none for all.
  for (size_t choice = 1; choice < choices; ++choice) {
    Counts counts = {};
    size_t left = choice;
    for (uint64_t &count : counts) {
      count = left % counts_of_one;
      left /= counts_of_one;
    }
    if (!MayForget(state, counts)) continue;
    AddFreeing(steps, state, "Forget", choice,
               [&](State &next, Dcfs &dcfs) { Forget(next, dcfs, counts); });
  }
}

// DESTROY: the kernel lets go of everything, and sends no FORGET.
void LifetimeMachine::AddDestroy(const State &state, Steps &steps) const {
  bool any_open =
      absl::c_any_of(state.ids, [](const Nodeid &id) { return id.opens > 0; });
  if (any_open && !options_.destroy_with_opens) return;
  AddFreeing(steps, state, "Destroy", 0, [&](State &next, Dcfs &dcfs) {
    dcfs.Step(Table::Destroyed{});
    for (Nodeid &id : next.ids) LetGo(id);
    next.linkable = {};
    next.run = Run::kDown;
    next.clean = true;
  });
}

// The daemon crashes: a removal may be between its system call and its phase 3,
// or a start probing. The database keeps its rows.
void LifetimeMachine::AddCrash(const State &state, Steps &steps) const {
  if (state.run == Run::kDown || state.crashes == options_.max_crashes) return;
  State next = state;
  for (Nodeid &id : next.ids) {
    LetGo(id);
    id.counted = 0;
    id.removed = false;
    id.record_named = false;
    id.written = Written::kNo;
  }
  if (state.removal != kNoId) next.cut = state.removal;
  next.carried = state.carried && state.removal == kNoId;
  next.removal = kNoId;
  next.removal_held = false;
  next.run = Run::kDown;
  next.clean = false;
  ++next.crashes;
  next.queued = {};
  next.linkable = {};
  Free(next);
  steps.push_back({.name = "Crash", .next = next});
}

std::vector<bedrock::MachineStep<State>> LifetimeMachine::StepsFrom(
    const State &state) const {
  Steps steps;
  AddSettle(state, steps);
  AddCrash(state, steps);
  AddRestart(state, steps);
  AddProbes(state, steps);
  AddSyncPoint(state, steps);
  if (!IsUp(state)) return steps;
  AddNewFile(state, std::nullopt, /*writes=*/true, steps);
  for (uint8_t name = 0; name < kNames; ++name) {
    AddLookups(state, name, steps);
    AddRemove(state, name, std::nullopt, steps);
    for (uint8_t source = 0; source < kNames; ++source) {
      AddRemove(state, name, source, steps);
    }
    for (bool writes : {false, true}) AddNewFile(state, name, writes, steps);
    for (uint8_t id = 0; id < kIds; ++id) AddLinks(state, id, name, steps);
  }
  for (uint8_t id = 0; id < kIds; ++id) {
    for (bool writes : {false, true}) {
      AddOpens(state, id, writes, steps);
      AddRelease(state, id, writes, steps);
    }
  }
  AddForgets(state, steps);
  AddDestroy(state, steps);
  return steps;
}

bedrock::MachineClaims<State> LifetimeMachine::Claims() {
  bedrock::MachineClaims<State> claims;
  auto always = [&](std::string_view name,
                    bedrock::MachineClaims<State>::Predicate holds) {
    claims.always.push_back({.name = name, .holds = std::move(holds)});
  };
  // A nodeid that the kernel holds answers for the object that it was handed
  // out for, never another, nor ESTALE.
  always("ReferencedServed",
         EachId([](const State &state, uint8_t id, const Nodeid &one) {
           return one.lookups == 0 || Resolve(state, id) == one.given_for;
         }));
  // A removed record stands for a row, never beside one, but in a removal of
  // a name that its resolve gave a row back for.
  always("NotRetiredWhileReferenced",
         EachId([](const State &state, uint8_t id, const Nodeid &one) {
           bool referenced = one.lookups > 0 || one.opens > 0 ||
                             one.written == Written::kHeld;
           return (!referenced || one.row || one.removed) &&
                  (!one.removed || !one.row || state.removal == id);
         }));
  // Only a file that was opened for writing, and has not had its last FORGET,
  // is a written one, and each such is, but for one with its record still
  // there, which RemovedIdentities::Reinstated tells of.
  always("WrittenUntilLastForget",
         EachId([](const State &, uint8_t, const Nodeid &one) {
           return one.written == Written::kNo
                      ? !one.wrote || !one.row || one.removed
                      : one.wrote && one.lookups > 0 && one.row;
         }));
  // No FORGET forgets what was not counted, and nothing outlives the last.
  always("LookupsExact",
         EachId([](const State &state, uint8_t, const Nodeid &one) {
           return !state.undercounted &&
                  std::cmp_equal(one.counted, one.lookups);
         }));
  always("NothingLeaks", EachId([](const State &, uint8_t, const Nodeid &one) {
           return one.lookups > 0 ||
                  (!one.removed && one.written == Written::kNo);
         }));
  always("UnnamedRowsSwept",
         EachId([](const State &state, uint8_t, const Nodeid &one) {
           return !IsUp(state) || !one.row || !one.unlinked ||
                  IsNamed(state, one.object) || one.opens > 0;
         }));
  always("RowsNameLiveObjects",
         EachId([](const State &state, uint8_t id, const Nodeid &one) {
           return !IsUp(state) || state.untold[id] || !one.row ||
                  state.objects[one.object] == Object::kAlive;
         }));
  always("RecoveryIdempotent",
         EachId([](const State &state, uint8_t id, const Nodeid &) {
           return !state.queued[id] || id == state.cut;
         }));
  return claims;
}

}  // namespace dcfs
