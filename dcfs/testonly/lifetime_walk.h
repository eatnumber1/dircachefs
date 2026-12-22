// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_LIFETIME_WALK_H_
#define DCFS_TESTONLY_LIFETIME_WALK_H_

// The lifetime table's exhaustive walk (dcfs/lifetime_table.h; row F2004,
// slice 1; docs/plan/notes/pure-core-trace-validation-2026-12-21.md).
//
// The walk drives one nodeid's LifetimeTable through every state it can
// reach within the bounds below, breadth first, inside a small fake of
// what is not the table: the kernel (its lookup count and open files, which
// FORGETs it may send), the database (the row and its nlink column) and the
// backing filesystem (whether the object has a name, whether O_TMPFILE left
// it linkable). The fake offers each request only where the trace spec's
// step for it is enabled, and answers each OpenHold both ways (opened, or
// failed). Every edge it finds (a state and a request) is then taken once by
// a covering walk, which writes the lines the daemon's recorder would write
// (dcfs/testonly/life_lines.h) into one log, a trace per nodeid: each trace
// starts at a fresh nodeid and goes, by shortest paths in a fixed order, to
// the nearest edge not yet taken until none is reachable.
//
// What validating the log against formal/LifetimeTrace.tla (//formal:
// life_walk_*_test) then proves: every step the table takes from every state
// it reaches here is a step of lifetime.tla's per-nodeid operators (the ones
// its actions apply), for what the table projects (lk, rec, wr: Of), so the
// model's invariants hold of the table's choices within the bounds. With the
// known-bug configurations as the model it must be rejected, which shows the
// walk reaches the steps those bugs change.
//
// What the walk checks itself (WalkLifetimes fails otherwise): the table
// refuses no input the fake offers (none is out of order); every input kind
// but TmpfileUndone (no model step: it undoes a reply never sent) is given;
// every descriptor given to the table comes back exactly once, in an effect,
// at the step where the table stops keeping it (after each request the
// descriptors it holds are one per held written_ entry and one per removed
// record), and in the role it was given for (a hold comes back as a closed
// or reconciled hold, a record's as its DropRecord, a Retired's either kept
// by KeepRecord or closed in its own step), and none is closed inside the
// table, except by the table's own end at a crash; and the walk is
// deterministic (ordered containers only, and the table's own iteration is
// over ordered maps), which lifetime_walk_test checks by walking twice.
//
// What it does not prove: the bounds (two lookups, two opens, one nodeid,
// a cap of 0 or 1); several nodeids at once (the cap they share, a batch of
// several nodeids, DESTROY's order across them); the shell that will call
// the table (dcfs/dir_cache_fs.cc), its effects' executors, and what the
// daemon's recorder writes; failures the model has no step for (a failed
// HoldForRemoval, a failed read of a reinstated row, a removal of a nodeid
// whose record a relink named); and the fake itself, beyond what the trace
// spec checks of each line (the row and nl0 it reports, and the kernel's
// count, which bounds each FORGET).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "dcfs/lifetime.h"

namespace dcfs {

struct LifetimeWalkOptions {
  // The table's cap of held descriptors.
  size_t max_held = 1;
  // The traces' name and the first trace's nodeid (the next ones count up).
  std::string trace = "walk";
  Ino first_id = 2;
};

struct LifetimeWalk {
  // The log: DCFS-LIFE lines, one trace per nodeid.
  std::string log;
  // The graph: the distinct states (the fake's and the table's projection)
  // and edges (a state and a request) the breadth-first walk found.
  int64_t states = 0;
  int64_t edges = 0;
  // The covering walk: its traces and their lines (events and begin lines).
  int64_t traces = 0;
  int64_t lines = 0;
  // How often each input kind was given and each effect kind returned, by
  // name, over the covering walk.
  absl::btree_map<std::string, int64_t> inputs;
  absl::btree_map<std::string, int64_t> effects;
  // The branches the forged-request tests reach seldom: an OpenHold the fake
  // failed, a last release at the cap (HoldCapReached), a record a relink
  // named whose last FORGET gave its row back (DropRecord give_row_back).
  int64_t holds_failed = 0;
  int64_t cap_reached = 0;
  int64_t named_rows_given_back = 0;
};

// Walks the table as above; fails, saying where, on any of the walk's own
// checks.
absl::StatusOr<LifetimeWalk> WalkLifetimes(const LifetimeWalkOptions &options);

// The walks //formal:life_walk_*_test validate, in their log's order: a cap of
// one held descriptor (the hold opened or failed) from nodeid 2, then a cap
// of none (every hold at the cap) from the next nodeid. Both caps, because
// the model leaves the hold free (a release's heldOk) and the table decides
// it by its cap.
absl::StatusOr<std::vector<LifetimeWalk>> WalkBothCaps();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_LIFETIME_WALK_H_
