// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may record what about an inode while mutations of it overlap
// (metadata_cache.h, "Fills vs. concurrent mutations"): Mutation::Owns and
// CanFill, after every order of the operations that move the guards, over the
// real tables and a real BeginMutation, each answer compared with the rule.
//
// The walk is over states, not over sequences: a state that was reached before
// is not left again, so when no new one comes up, a sequence of any length has
// been looked at. That holds because a state is written down with what its
// sequence numbers compare as, in place of the numbers (State::Key).
//
// It rests on two things read in the code (ChangeClock's functions,
// RegisterMutation, Mutation::Owns, Mutation::End, CanFill;
// metadata_cache.cc), which no test says:
//
//   - They compare ids for equality alone, and never go through a table in its
//     own order. So which three ids it is does not matter, and one that is
//     asked about, one that is named with it and one more to fill the table
//     are enough, and states that differ in which id is which count as one.
//   - They compare a sequence number with a snapshot's (greater or not) or with
//     the one a mutation took (equal or not) and do no more with it, and each
//     new one is above all before. So a number that a mutation took and the
//     table no longer has never comes back, a later snapshot is not below any
//     number there is, and the answers to those comparisons are all of a state.
//
// And FillGuards::max_touched, 2 here and 65536 in dcfs, is only ever compared
// with how many ids the table has. That a table of 65536 does as one of 2 is
// read there, not tested.

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <list>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_rows.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;

constexpr std::array<InodeId, 3> kIds = {
    1, 2, std::numeric_limits<InodeId>::max()};  // sorted
constexpr size_t kRemembered = 2;

// A truth in a state's name.
std::string_view Mark(bool holds) { return holds ? "+" : "-"; }

// The ids in some order, for a state's name in which each is its place there.
using Order = std::array<InodeId, kIds.size()>;

struct Step {
  enum class Kind {
    kBegin,       // a mutation of `ids`
    kBeginFails,  // one whose phase 1 does not commit
    kEnd,         // the end of the live mutation `which`
    kAdvance,     // AdvanceGuard of ids[0]
    kSnapshot,    // BeginFill
  };
  Kind kind;
  std::vector<InodeId> ids;
  size_t which = 0;
};

std::string Name(const Step &step) {
  constexpr auto kNames = std::to_array<std::string_view>(
      {"begin", "begin fails", "end", "advance", "snapshot"});
  return absl::StrCat(kNames[static_cast<size_t>(step.kind)], "(",
                      absl::StrJoin(step.ids, ","), " #", step.which, ")");
}

std::string Names(const std::vector<Step> &steps) {
  return absl::StrJoin(steps, " ",
                       [](std::string *absl_nonnull out, const Step &step) {
                         absl::StrAppend(out, Name(step));
                       });
}

// The rule, from what happened and with no clock: whoever will want to record
// something keeps the ids that something has happened to since.
class Rule {
 public:
  // Of a mutation or a fill: since its start.
  struct Watcher {
    // A mutation's, each once. In their order: the end happens to them in it,
    // and which of them the full table forgets depends on it.
    std::vector<InodeId> named;
    absl::btree_set<InodeId> happened;
  };

  void Begin(std::span<const InodeId> ids) {
    Watcher &mutation = live_.emplace_back();
    for (InodeId id : ids) {
      if (absl::c_linear_search(mutation.named, id)) continue;
      mutation.named.push_back(id);
      Happens(id);
      // Its own beginning is nothing that happened to it.
      mutation.happened.erase(id);
    }
  }
  void End(size_t which) {
    Watcher ended = live_[which];
    live_.erase(live_.begin() + static_cast<std::ptrdiff_t>(which));
    for (InodeId id : ended.named) Happens(id);
  }
  void Happens(InodeId id) {
    if (!remembered_.contains(id) && remembered_.size() == kRemembered) {
      // No more fit: all is forgotten, and whoever asks has to be told that
      // anything may have happened.
      remembered_.clear();
      for (Watcher &mutation : live_) mutation.happened = All();
      fill_.happened = All();
    }
    remembered_.insert(id);
    for (Watcher &mutation : live_) mutation.happened.insert(id);
    fill_.happened.insert(id);
  }
  void Snapshot() { fill_.happened.clear(); }

  // Nothing has happened to the id since its phase 1, and no other is in
  // flight on it.
  bool Owns(size_t which, InodeId id) const {
    return absl::c_linear_search(live_[which].named, id) &&
           !live_[which].happened.contains(id) && InFlight(id) == 1;
  }
  // Nothing has happened to it since the snapshot, and none is in flight.
  bool CanFill(InodeId id) const {
    return !fill_.happened.contains(id) && InFlight(id) == 0;
  }
  std::string Key(const Order &order) const {
    std::string key;
    for (InodeId id : order) {
      absl::StrAppend(&key, " ", Mark(remembered_.contains(id)),
                      Mark(fill_.happened.contains(id)));
      for (const Watcher &mutation : live_) {
        absl::StrAppend(
            &key, ",",
            absl::c_find(mutation.named, id) - mutation.named.begin(),
            Mark(mutation.happened.contains(id)));
      }
    }
    return key;
  }

 private:
  static absl::btree_set<InodeId> All() { return {kIds.begin(), kIds.end()}; }
  int64_t InFlight(InodeId id) const {
    return absl::c_count_if(live_, [id](const Watcher &mutation) {
      return absl::c_linear_search(mutation.named, id);
    });
  }

  std::vector<Watcher> live_;
  Watcher fill_;
  absl::btree_set<InodeId> remembered_;
};

// The guards, and the rule beside them.
class State {
 public:
  explicit State(Context &ctx) : ctx_(ctx) {
    ctx_.fills = FillGuards();
    ctx_.fills.max_touched = kRemembered;
  }

  void Take(const Step &step) {
    switch (step.kind) {
      case Step::Kind::kBegin:
        Begin(step.ids);
        break;
      case Step::Kind::kBeginFails:
        BeginFails(step.ids);
        break;
      case Step::Kind::kEnd:
        End(step.which);
        break;
      case Step::Kind::kAdvance:
        AdvanceGuard(ctx_, step.ids[0]);
        rule_.Happens(step.ids[0]);
        break;
      case Step::Kind::kSnapshot:
        fill_ = BeginFill(ctx_);
        rule_.Snapshot();
        break;
    }
  }

  // What answers other than the rule does; "" if none.
  std::string Wrong() const {
    std::string wrong;
    size_t which = 0;
    for (const Live &live : live_) {
      for (InodeId id : kIds) {
        if (live.mutation.Owns(id) == rule_.Owns(which, id)) continue;
        absl::StrAppend(&wrong, " Owns(#", which, ", ", id, ")");
      }
      ++which;
    }
    for (InodeId id : kIds) {
      if (CanFill(ctx_, fill_, id) == rule_.CanFill(id)) continue;
      absl::StrAppend(&wrong, " CanFill(", id, ")");
    }
    return wrong;
  }

  // Whether a sync point that took the snapshot keeps other rows than the rule
  // does, of all three dirty before it: ClearDirty has CanFill's comparisons
  // again.
  absl::StatusOr<bool> ClearsWrongly() {
    RETURN_IF_ERROR(ctx_.db.Exec("DELETE FROM dirty"));
    RETURN_IF_ERROR(MarkDirty(ctx_, kIds));
    RETURN_IF_ERROR(ClearDirty(
        ctx_, {.fills = fill_, .seq = ctx_.dirty.seq, .open_for_write = {}},
        /*keep=*/{}));
    ASSIGN_OR_RETURN(std::vector<InodeId> kept, ListDirty(ctx_));
    return absl::c_any_of(kIds, [&](InodeId id) {
      return absl::c_linear_search(kept, id) == rule_.CanFill(id);
    });
  }

  // All that a later answer can depend on: of each id how many mutations are in
  // flight, whether the table has it and whether since the snapshot; of each
  // mutation whether the table still has what it took; whether the table has
  // forgotten since the snapshot; and the rule's own. States that differ in
  // which id is which alone are one: the first name of all orders.
  std::string Key() const {
    Order order = kIds;
    std::string first = Key(order);
    while (absl::c_next_permutation(order)) {
      first = std::min(first, Key(order));
    }
    return first;
  }
  std::string Key(const Order &order) const {
    const FillGuards &fills = ctx_.fills;
    std::string key = fills.floor > fill_.seq ? "forgot" : "";
    for (InodeId id : order) {
      auto inflight = fills.inflight.find(id);
      absl::StrAppend(&key, " ",
                      inflight == fills.inflight.end() ? -1 : inflight->second,
                      Mark(Touched(id) != 0), Mark(Touched(id) > fill_.seq));
      for (const Live &live : live_) {
        absl::StrAppend(&key, Mark(live.took.at(id) == Touched(id)));
      }
    }
    return absl::StrCat(key, ";", rule_.Key(order));
  }

 private:
  struct Live {
    Mutation mutation;
    // The numbers of the table that it took in its phase 1, which Owns compares
    // with the table's; kNone of an id that is not its, or that was forgotten
    // before its phase 1 ended.
    absl::btree_map<InodeId, uint64_t> took;
  };
  static constexpr uint64_t kNone = ~uint64_t{0};

  // The table's number of `id`, 0 for none.
  uint64_t Touched(InodeId id) const {
    auto touched = ctx_.fills.touched.find(id);
    return touched == ctx_.fills.touched.end() ? 0 : touched->second;
  }

  void Begin(std::span<const InodeId> ids) {
    AssertMayWaitForDisk();
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginMutation(ctx_, ids, [] {
                           return absl::OkStatus();
                         }));
    absl::btree_map<InodeId, uint64_t> took;
    for (InodeId id : kIds) {
      bool has = absl::c_linear_search(ids, id) && Touched(id) != 0;
      took[id] = has ? Touched(id) : kNone;
    }
    live_.push_back({.mutation = std::move(mutation), .took = std::move(took)});
    rule_.Begin(ids);
  }
  void BeginFails(std::span<const InodeId> ids) {
    AssertMayWaitForDisk();
    EXPECT_THAT(
        BeginMutation(ctx_, ids, [] { return ErrnoToStatus(EIO, "no"); }),
        ::testing::Not(IsOk()));
  }
  void End(size_t which) {
    auto live = std::next(live_.begin(), static_cast<std::ptrdiff_t>(which));
    live->mutation.End();
    for (InodeId id : kIds) EXPECT_FALSE(live->mutation.Owns(id));
    // (And once more, by its destructor, which must do nothing.)
    live_.erase(live);
    rule_.End(which);
  }

  Context &ctx_;
  std::list<Live> live_;
  CacheFill fill_;
  Rule rule_;
};

// Each list of at least one of `ids` and at most as many as there are, one that
// has an id twice or three times included.
std::vector<std::vector<InodeId>> Lists(std::span<const InodeId> ids) {
  std::vector<std::vector<InodeId>> lists = {{}};
  for (size_t i = 0; i < lists.size(); ++i) {
    if (lists[i].size() == ids.size()) continue;
    for (InodeId id : ids) {
      std::vector<InodeId> longer = lists[i];
      longer.push_back(id);
      lists.push_back(std::move(longer));
    }
  }
  lists.erase(lists.begin());
  return lists;
}

std::vector<Step> StepsWith(size_t live, size_t most_live,
                            std::span<const InodeId> ids) {
  std::vector<Step> steps = {{.kind = Step::Kind::kSnapshot, .ids = {}}};
  for (InodeId id : ids) {
    steps.push_back({.kind = Step::Kind::kAdvance, .ids = {id}});
  }
  for (size_t which = 0; which < live; ++which) {
    steps.push_back({.kind = Step::Kind::kEnd, .ids = {}, .which = which});
  }
  if (live == most_live) return steps;
  for (const std::vector<InodeId> &named : Lists(ids)) {
    steps.push_back({.kind = Step::Kind::kBegin, .ids = named});
  }
  steps.push_back(
      {.kind = Step::Kind::kBeginFails, .ids = {ids.begin(), ids.end()}});
  return steps;
}

class FillGuardsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(::testing::TempDir(), "cache_"));
    ASSERT_OK_AND_ASSIGN(db_,
                         OpenCacheDatabase(absl::StrCat(dir, "/cache.sqlite")));
    ASSERT_THAT(Migrate(db_, RootIdentity{.backing_ino = 2,
                                          .backing_gen = 0,
                                          .btime = std::nullopt}),
                IsOk());
  }

  struct Walked {
    size_t states = 0;
    // Whether those are all there are.
    bool all = false;
  };
  // Looks at every state that at most `most_live` overlapping mutations, all
  // that happens being to `ids`, reach in `depth` steps.
  Walked Walk(size_t most_live, std::span<const InodeId> ids,
              size_t depth = std::numeric_limits<size_t>::max()) {
    absl::flat_hash_set<std::string> seen;
    std::vector<std::vector<Step>> paths = {{}};
    for (size_t length = 0; !paths.empty() && length < depth; ++length) {
      std::vector<std::vector<Step>> next;
      for (const std::vector<Step> &path : paths) {
        Leave(path, most_live, ids, seen, next);
        if (HasFailure()) return {};
      }
      paths = std::move(next);
    }
    return {.states = seen.size(), .all = paths.empty()};
  }

 private:
  // Takes each step from where `path` leads; those to a new state go to `next`.
  void Leave(const std::vector<Step> &path, size_t most_live,
             std::span<const InodeId> ids,
             absl::flat_hash_set<std::string> &seen,
             std::vector<std::vector<Step>> &next) {
    size_t live = 0;
    for (const Step &step : path) {
      live += step.kind == Step::Kind::kBegin ? 1 : 0;
      live -= step.kind == Step::Kind::kEnd ? 1 : 0;
    }
    for (const Step &step : StepsWith(live, most_live, ids)) {
      std::vector<Step> longer = path;
      longer.push_back(step);
      State state(ctx_);
      for (const Step &each : longer) state.Take(each);
      std::string wrong = state.Wrong();
      bool is_new = seen.insert(state.Key()).second;
      EXPECT_THAT(wrong, IsEmpty()) << "after " << Names(longer);
      if (HasFailure()) return;
      if (!is_new) continue;
      EXPECT_THAT(state.ClearsWrongly(), IsOkAndHolds(false))
          << "after " << Names(longer);
      next.push_back(std::move(longer));
    }
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_{std::seed_seq{1}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
};

// How many states there are is asserted, too: a walk that has lost a step, or a
// Key that has lost a part of a state, looks at fewer and finds nothing wrong.

TEST_F(FillGuardsTest, TwoOverlappingMutationsInEveryState) {
  constexpr size_t kStates = 2196;
  Walked walked = Walk(/*most_live=*/2, kIds);
  EXPECT_TRUE(walked.all);
  EXPECT_EQ(walked.states, kStates);
}

TEST_F(FillGuardsTest, ThreeOverlappingMutations) {
  // Not all of them: more steps reach many more.
  constexpr size_t kLive = 3;
  constexpr size_t kSteps = 4;
  constexpr size_t kStates = 4633;
  Walked walked = Walk(kLive, kIds, kSteps);
  EXPECT_FALSE(walked.all);
  EXPECT_EQ(walked.states, kStates);
}

// As many in flight on one id as the walks above never have.
TEST_F(FillGuardsTest, FourOverlappingMutationsOfOneIdInEveryState) {
  constexpr size_t kLive = 4;
  constexpr size_t kStates = 19;
  Walked walked = Walk(kLive, std::span(kIds).first(1));
  EXPECT_TRUE(walked.all);
  EXPECT_EQ(walked.states, kStates);
}

}  // namespace
}  // namespace dcfs
