// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Held (dcfs/held.h), proved as it is: an object ends once, when the last Held
// of it lets go, and not before.
//
// Any two Helds, each of nothing or of an object of its own, or both of one;
// any one step: a copy or a move of either to either (itself too), a letting
// go, or a third Held, to read, that outlives the one it was made of; then each
// lets go. After the step and after each of those, an object has ended exactly
// if no Held of it is left, and each Held is of the object that it was given.
//
// One step is enough: what it leaves is again two such Helds, and the ends of
// both show whether the counts are right too.
//
// Not covered: more than three at once (a count knows nothing but its number);
// two threads, which the atomic count is for.

#include PROVED_HEADER

#include <array>
#include <cstddef>
#include <utility>

#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// Each Held may have an object of its own.
constexpr size_t kMost = 2;
constexpr size_t kNone = kMost;

std::array<int, kMost> g_ends;

// An object, which notes its end. One that was moved from is none.
class Thing {
 public:
  explicit Thing(size_t id) : id_(id) {}
  Thing(Thing &&other) noexcept : id_(std::exchange(other.id_, kNone)) {}
  Thing &operator=(Thing &&) = delete;
  Thing(const Thing &) = delete;
  Thing &operator=(const Thing &) = delete;
  ~Thing() {
    if (id_ != kNone) ++g_ends[id_];
  }
  size_t id() const { return id_; }

 private:
  size_t id_;
};

// The Helds, and which object each is to have.
struct Slots {
  std::array<Held<Thing>, kMost> held;
  std::array<size_t, kMost> ids = {kNone, kNone};
};

void MakeAny(Slots &slots, std::array<bool, kMost> &made) {
  for (size_t i = 0; i < kMost; ++i) {
    if (Either("none")) continue;
    if (i > 0 && Either("shared")) {
      slots.held[i] = Held<Thing>(slots.held[0]);
      slots.ids[i] = slots.ids[0];
      continue;
    }
    slots.held[i] = Held<Thing>(Thing(i));
    slots.ids[i] = i;
    made[i] = true;
  }
}

// Each Held is of its object, and what has no Held left has ended, once.
void CheckAll(const Slots &slots, const std::array<bool, kMost> &made) {
  for (size_t i = 0; i < kMost; ++i) {
    size_t id = slots.ids[i];
    Check((slots.held[i] == nullptr) == (id == kNone), "held-nothing");
    Check((slots.held[i].get() == nullptr) == (id == kNone), "held-nothing");
    if (id == kNone) continue;
    Check(g_ends[id] == 0, "ended-while-held");
    Check(slots.held[i]->id() == id && (*slots.held[i]).id() == id,
          "another-object");
  }
  Check((slots.held[0] == slots.held[1]) == (slots.ids[0] == slots.ids[1]),
        "same-object");
  for (size_t id = 0; id < kMost; ++id) {
    bool has = slots.ids[0] == id || slots.ids[1] == id;
    Check(g_ends[id] == (made[id] && !has ? 1 : 0), "ends");
  }
}

void AnyStep(Slots &slots) {
  size_t from = Either("the-first") ? 0 : 1;
  Held<Thing> &source = slots.held[from];
  size_t &id = slots.ids[from];
  if (Either("let-go")) {
    source.LetGo();
    id = kNone;
    return;
  }
  if (Either("read")) {
    Held<const Thing> read = source;
    source.LetGo();
    Check((read == nullptr) == (id == kNone), "read-nothing");
    if (id != kNone) {
      Check(g_ends[id] == 0 && read->id() == id, "read-after-its-end");
    }
    id = kNone;
    return;
  }
  size_t to = Either("itself") ? from : 1 - from;
  if (Either("copy")) {
    slots.held[to] = Held<Thing>(source);
    slots.ids[to] = id;
  } else {
    slots.held[to] = std::move(source);
    slots.ids[to] = std::exchange(id, kNone);
  }
}

void Prove() {
  std::array<bool, kMost> made = {};
  Slots slots;
  MakeAny(slots, made);
  CheckAll(slots, made);
  AnyStep(slots);
  CheckAll(slots, made);
#ifdef VACUITY_ACCEPT
  if (slots.ids[0] != kNone) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_ends[0] != 0) Check(false, "vacuity-refuse");
#endif
  for (size_t i = 0; i < kMost; ++i) {
    slots.held[i].LetGo();
    slots.ids[i] = kNone;
    CheckAll(slots, made);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
