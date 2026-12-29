// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The model of nodeids, formal/lifetime.tla, as a state machine in C++ with
// LifetimeTable (dcfs/lifetime_table.h) in it: each step gives the table the
// inputs that the request gives it. What is modelled is around the table: the
// kernel, the database, the backing file system, crashes and starts.
//
// Unlike the walk (lifetime_walk.h) it has several nodeids and names, and what
// holds of them together. Each step starts from a new table. That a table
// keeps what no input changes is proved by harness_lifetime_table.cc.
#ifndef DCFS_TESTONLY_LIFETIME_MACHINE_H_
#define DCFS_TESTONLY_LIFETIME_MACHINE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "bedrock/state_machine/state_machine.h"
#include "dcfs/lifetime.h"

namespace dcfs {

// Not covered:
// - The daemon's written files and removed records: DirCacheFS gives its table
//   only the counts of lookups, and keeps those two itself (row F2004). The
//   machine checks the table that they are to move to.
// - The limit on held descriptors, a Forgot that is no batch, a TmpfileUndone,
//   a nodeid twice in one batch, and subvolumes.
// - A HoldForRemoval that fails, and failures of the database but a relink's.
class LifetimeMachine {
 public:
  static constexpr size_t kNames = 2;
  static constexpr size_t kObjects = 3;
  static constexpr size_t kIds = 3;
  static constexpr uint8_t kNoObject = kObjects;
  static constexpr uint8_t kNoId = kIds;

  // The bounds, and what is left to chance (lifetime.tla's constants).
  struct Options {
    // Nodeids that may be handed out, at most kIds.
    int ids = 2;
    int max_lookups = 2;
    int max_opens = 2;
    int max_crashes = 1;
    bool destroy_with_opens = false;
  };

  // One nodeid.
  struct Nodeid {
    // The kernel's: its lookups, the object that they were handed out for, its
    // open files, and those that may write.
    int lookups = 0;
    uint8_t given_for = kNoObject;
    int opens = 0;
    int writable = 0;
    // A writable open since the lookups last rose from 0.
    bool wrote = false;
    // The database's: its row, and whether the row's nlink is 0.
    bool row = false;
    bool unlinked = false;
    // What the table keeps for it (LifetimeTable::Of), and whether its removed
    // record was told of a name (LifetimeTable::RecordNamed).
    uint64_t counted = 0;
    bool removed = false;
    Lifetime::Written written = Lifetime::Written::kNo;
    bool record_named = false;
    // The object that its row was made for.
    uint8_t object = kNoObject;

    // Clang counts a defaulted comparison many times over, here to 4 * 10^9,
    // which reads as an artifact (docs/coverage.md).
    [[gnu::no_profile_instrument_function]] friend bool operator==(
        const Nodeid &, const Nodeid &) = default;
    template <typename H>
    friend H AbslHashValue(H h, const Nodeid &id) {
      return H::combine(std::move(h), id.lookups, id.given_for, id.opens,
                        id.writable, id.wrote, id.row, id.unlinked, id.counted,
                        id.removed, id.written, id.record_named, id.object);
    }
  };

  enum class Object : uint8_t { kUnborn, kAlive, kDead };
  enum class Run : uint8_t { kUp, kDown, kProbing };

  struct State {
    std::array<Nodeid, kIds> ids;
    // The next row's nodeid: none is handed out twice.
    uint8_t next_id = 0;
    std::array<uint8_t, kNames> names = {};
    std::array<Object, kObjects> objects = {};
    // Objects that O_TMPFILE made and nothing has named: I_LINKABLE.
    std::array<bool, kObjects> linkable = {};
    // The removal between its system call and its phase 3, and whether
    // HoldForRemoval holds the object.
    uint8_t removal = kNoId;
    bool removal_held = false;
    Run run = Run::kUp;
    bool clean = true;
    int crashes = 0;
    // The row that a crash cut in a removal: in the dirty set.
    uint8_t cut = kNoId;
    bool carried = false;
    // The rows that the start still has to probe, and those whose probe could
    // not tell.
    std::array<bool, kIds> queued = {};
    std::array<bool, kIds> untold = {};
    // A FORGET of more than was counted has been seen.
    bool undercounted = false;

    // As Nodeid's.
    [[gnu::no_profile_instrument_function]] friend bool operator==(
        const State &, const State &) = default;
    template <typename H>
    friend H AbslHashValue(H h, const State &state) {
      return H::combine(std::move(h), state.ids, state.next_id, state.names,
                        state.objects, state.linkable, state.removal,
                        state.removal_held, state.run, state.clean,
                        state.crashes, state.cut, state.carried, state.queued,
                        state.untold, state.undercounted);
    }
  };

  explicit LifetimeMachine(const Options &options) : options_(options) {}

  static State Start();
  std::vector<bedrock::MachineStep<State>> StepsFrom(const State &state) const;

  // lifetime.tla's invariants.
  static bedrock::MachineClaims<State> Claims();

 private:
  using Steps = std::vector<bedrock::MachineStep<State>>;

  // The nodeid whose row is `object`'s, or the next with a new one; kNoId if
  // the nodeids are used up.
  uint8_t RowFor(const State &state, uint8_t object) const;

  void AddLookups(const State &state, uint8_t name, Steps &steps) const;
  void AddNewFile(const State &state, std::optional<uint8_t> name, bool writes,
                  Steps &steps) const;
  void AddRemove(const State &state, uint8_t name,
                 std::optional<uint8_t> source, Steps &steps) const;
  void AddLinks(const State &state, uint8_t id, uint8_t name,
                Steps &steps) const;
  void AddOpens(const State &state, uint8_t id, bool writes,
                Steps &steps) const;
  void AddForgets(const State &state, Steps &steps) const;
  void AddDestroy(const State &state, Steps &steps) const;
  void AddCrash(const State &state, Steps &steps) const;

  Options options_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_LIFETIME_MACHINE_H_
