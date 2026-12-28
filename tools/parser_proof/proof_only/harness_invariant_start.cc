// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The link between the requests and the start after them, for crux-llvm: that
// the cache's invariant (cache_invariant.h), which every request leaves, is
// enough for what a start relies on finding (CheckNothingOwedIsLost, which
// harness_start_run.cc assumes). No code of dcfs runs here.

// Proved, for two objects in any state with the invariant, and for a kill of
// dcfs, an unmount of the source and a power cut, whichever changes and stores
// the last one undoes: nothing that is owed is lost.

// Not covered: the access times that a read moves, of which the invariant says
// nothing yet; the security.capability of a file that a mapping stored to,
// which it says nothing of either; a mapping of ids; and that a start and a
// stop leave the invariant.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/functional/bind_front.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/start_ghost.h"

namespace dcfs {
namespace {

// How the run ended.
struct End {
  bool power_cut = false;
  bool source_unmounted = false;
};

// A clause that is left out: a canary's, which shows that it is needed.
constexpr std::string_view kWithout = WITHOUT;

// The others in one, since one assumption for each stops crux, at an assertion
// of its own.
class OneAssumption {
 public:
  void Add(bool holds, std::string_view name) {
    holds_ = holds_ && (holds || name == kWithout);
  }
  void Make() const { Assume(holds_); }

 private:
  bool holds_ = true;
};

// `object`, and `name` in it, have the invariant: a kill leaves the last
// commit, and a power cut perhaps an older one.
void AssumeTheInvariant(const ObjectState &object, const NameState &name,
                        const End &end) {
  OneAssumption all;
  auto add = absl::bind_front(&OneAssumption::Add, &all);
  if (end.power_cut) {
    EachClauseOnDisk(object, add);
    EachClauseOnDisk(name, add);
  } else {
    EachClause(object, add);
    EachClause(name, add);
  }
  all.Make();
}

ObjectState AnyObject() {
  return {.is_dir = Either("is-dir"),
          .links = Any32("links"),
          .change_unsynced = Either("change-unsynced"),
          .store_unsynced = Either("store-unsynced"),
          .in_flight = Either("in-flight"),
          .about_to_change = Either("about-to-change"),
          .open = Either("open"),
          .written = Either("written"),
          .unseen = Either("unseen"),
          .unrecorded = Either("unrecorded"),
          .row = Either("row"),
          .known = Either("known"),
          .current = Either("current"),
          .row_links = Any32("row-links"),
          .dirty = Either("dirty"),
          .store_row = Either("store-row"),
          .held = Either("held"),
          .held_written = Either("held-written")};
}

// A name in the directory `object`.
NameState AnyNameIn(const ObjectState &object) {
  NameState name = {.there = Either("name-there"),
                    .same_object = Either("same-object"),
                    .directory_row = object.row,
                    .directory_dirty = object.dirty,
                    .about_to_change = Either("name-about-to-change")};
  if (Either("found")) {
    name.says = LookupResult::Kind::kFound;
  } else if (Either("absent")) {
    name.says = LookupResult::Kind::kNegative;
  }
  return name;
}

// Whether the database says of it what the source does not have.
bool IsOld(const NameState &name) {
  if (name.says == LookupResult::Kind::kFound) {
    return !name.there || !name.same_object;
  }
  return name.says == LookupResult::Kind::kNegative && name.there;
}

// What the start finds of `object`, and of `name` in it if it is a directory.
void Leave(const ObjectState &object, const NameState &name, const End &end,
           size_t at) {
  bool change_undone =
      end.power_cut && object.change_unsynced && Either("change-undone");
  bool store_undone =
      end.power_cut && object.store_unsynced && Either("store-undone");
  g_start.db.rows[at] = {
      .there = object.row,
      .known = object.known,
      .fresh = object.current && !change_undone && !store_undone,
      // Its names, its listing, its xattrs or its target.
      .rest_old = change_undone || (object.is_dir && IsOld(name)),
      .dirty = object.dirty || object.store_row,
      .mutation = object.dirty,
      .store = !object.dirty && object.store_row,
      .carried = (object.dirty || object.store_row) && Either("carried"),
      .held = object.held,
      .written = object.held_written,
      .copied = object.held && !object.held_written && Either("copied")};
  g_start.objects[at] = {.stored_since = object.store_unsynced,
                         .links = static_cast<uint32_t>(object.links),
                         .regular = !object.is_dir};
}

void Prove() {
  End end = {.power_cut = Either("power-cut"),
             .source_unmounted = Either("source-unmounted")};
  g_start.db.boot = end.power_cut ? LastSeen::kAnother : LastSeen::kThis;
  g_start.db.mount = end.power_cut || end.source_unmounted ? LastSeen::kAnother
                                                           : LastSeen::kThis;
  for (size_t at = 0; at < kStartRows; ++at) {
    ObjectState object = AnyObject();
    NameState name = AnyNameIn(object);
    AssumeTheInvariant(object, name, end);
    Leave(object, name, end, at);
  }
  CheckNothingOwedIsLost();
#ifdef VACUITY_ACCEPT
  Check(!(g_start.db.rows[0].dirty && g_start.db.rows[1].written),
        "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
