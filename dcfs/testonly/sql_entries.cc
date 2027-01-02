// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that have an exhaustive test (sql_exhaustive.h): each with the
// statements it prepares, its arguments, the function itself and what it
// does, as a plain function of the database before. The scope, the
// mutants and the comparison are derived (sql_exhaustive.cc).
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/log/globals.h"
#include "absl/random/bit_gen_ref.h"
#include "absl/random/distributions.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/clock_reading.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/fsck.h"
#include "dcfs/fsck_source.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/sql_statements.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/sql_exhaustive.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// Two inodes with a dirty row and a name each, the names made in the other
// order: what shows the ORDER BY on the names.
constexpr int kRowsToShowAnOrder = 6;
constexpr int kRowsForTwoStubs = 6;
// Of the attribute tuples (SqlScopeShape).
constexpr size_t kNoneAndADirectorys = 2;
// An inode, its directory record and an xattr.
constexpr int kRowsForAListingAndAnXattr = 3;
// The root, a directory in it, its name, record and dirty mark.
constexpr int kRowsForAMarkedDirectory = 5;
// The root, a directory in it with its record, an inode in that, both names.
constexpr int kRowsForADepthOfTwo = 6;
constexpr int64_t kDirectoryBelowRoot = 2;
constexpr int64_t kObjectInIt = 3;

// The inodes of an object and a directory, the object's dirty row, the
// directory's, and a name; and, with a second directory, its inode and name.
constexpr int kRowsOfAHolder = 5;
constexpr int kIdsForTwoHolders = 3;
constexpr int kRowsOfTwoHolders = 7;

int64_t Number(const SqlCell &cell) { return std::get<int64_t>(cell); }

const std::string &Text(const SqlCell &cell) {
  return std::get<std::string>(cell);
}

bool Is(const SqlCell &cell, std::string_view text) {
  const std::string *s = std::get_if<std::string>(&cell);
  return s != nullptr && *s == text;
}

// Whether a listing of `of` must probe the name first: an unknown one, but for
// a listed one where only the names are given.
bool MustBeProbed(const SqlRow &name, ListingOf of) {
  return Is(name["state"], "unknown") &&
         (of == ListingOf::kObjects || name["d_ino"] == SqlCell());
}

// IsDirComplete: no row, or a flag of 0, is "not complete"; a flag of 1 is
// complete unless a name of the directory is unknown and not listed; any other
// flag is damaged, which the function refuses.
SqlOutcome WhetherDirComplete(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t flag = 0;
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("inode") == Number(args[0])) {
      flag = row.Int("children_complete");
    }
  }
  bool unknown = SqlCount(out.after, "dentries", [&](const SqlRow &row) {
                   return row.Int("parent") == Number(args[0]) &&
                          MustBeProbed(row, ListingOf::kNames);
                 }) > 0;
  out.code = flag == 0 || flag == 1 ? absl::StatusCode::kOk
                                    : absl::StatusCode::kInvalidArgument;
  out.rows = {{int64_t{flag == 1 && !unknown}}};
  return out;
}

// IsNameLeftUnknown: whether the name has a row that says nothing of it.
SqlOutcome WhetherNameIsLeftUnknown(const SqlDb &db,
                                    std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool left = SqlCount(out.after, "dentries", [&](const SqlRow &row) {
                return row.Int("parent") == Number(args[0]) &&
                       row["name"] == args[1] &&
                       MustBeProbed(row, ListingOf::kNames);
              }) > 0;
  out.rows = {{int64_t{left}}};
  return out;
}

// ListUnknownRows: the names of a directory after a cursor that a listing of
// `of` must probe, in the order of their rows, as many as asked for.
SqlSpec UnknownRowsAfter(ListingOf of) {
  return [of](const SqlDb &db, std::span<const SqlCell> args) {
    SqlOutcome out{.after = db};
    int64_t rowid = 0;  // The rows are in the order they were made.
    for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
      ++rowid;
      if (std::ssize(out.rows) == Number(args[2])) break;
      if (MustBeProbed(row, of) && row.Int("parent") == Number(args[0]) &&
          rowid > Number(args[1])) {
        out.rows.push_back({rowid, row["name"]});
      }
    }
    return out;
  };
}

// NextWithUnknownNames: the first directory after an id that has an unknown
// name.
SqlOutcome NextWithUnknown(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<int64_t> next;
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    int64_t parent = row.Int("parent");
    if (Is(row["state"], "unknown") && parent > Number(args[0]) &&
        parent < next.value_or(std::numeric_limits<int64_t>::max())) {
      next = parent;
    }
  }
  if (next.has_value()) out.rows = {{*next}};
  return out;
}

// GetListingState: the directory's flag (no row: 0; a damaged one is refused),
// and, if it has a row, the first name after the cursor that a listing of `of`
// must probe.
SqlOutcome TheListingState(const SqlDb &db, std::span<const SqlCell> args,
                           ListingOf of) {
  SqlOutcome out{.after = db};
  SqlCells state = {int64_t{0}, SqlCell{}};
  SqlOutcome unknown = UnknownRowsAfter(of)(
      db, std::vector<SqlCell>{args[0], args[1], int64_t{1}});
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("inode") != Number(args[0])) continue;
    int64_t flag = row.Int("children_complete");
    if (flag != 0 && flag != 1) out.code = absl::StatusCode::kInvalidArgument;
    state[0] = flag;
    if (!unknown.rows.empty()) state[1] = unknown.rows.front()[0];
  }
  out.rows = {std::move(state)};
  return out;
}

// `names` as rows: the directory and the name.
std::vector<SqlCells> RowsOf(const NamesByDirectory &names) {
  std::vector<SqlCells> rows;
  for (const auto &[dir, in_it] : names) {
    for (const std::string &name : in_it) rows.push_back({dir, name});
  }
  return rows;
}

// ListNamesToForget: the names of what a mutation's row stands for (not
// carried) and, with a dead connection alive, of the held files, by directory
// and then in the order they were made.
SqlOutcome NamesToForget(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> forgotten;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (row.Int("carried") == 0 && Is(row["reason"], "mutation")) {
      forgotten.insert(row.Int("inode"));
    }
  }
  if (Number(args[0]) != 0) {
    for (const SqlRow &row : SqlRowsOf(out.after, "held_inodes")) {
      forgotten.insert(row.Int("inode"));
    }
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "present") && forgotten.contains(row.Int("inode"))) {
      out.rows.push_back({row["parent"], row["name"]});
    }
  }
  std::ranges::stable_sort(out.rows, {},
                           [](const SqlCells &r) { return Number(r[0]); });
  return out;
}

// What the stub rows that go with a name do to the counter: it counts each.
void CountDropped(SqlDb &db, int64_t gone) {
  for (const SqlRow &row : SqlRowsOf(db, "cache_state")) {
    row["subvolume_rows_dropped"] = row.Int("subvolume_rows_dropped") + gone;
  }
}

// The row of `table` for `id` in its column `key`, if there is one.
std::optional<SqlRow> RowOf(SqlDb &db, std::string_view table,
                            std::string_view key, int64_t id) {
  for (const SqlRow &row : SqlRowsOf(db, table)) {
    if (row.Int(key) == id) {
      return row;
    }
  }
  return std::nullopt;
}

// DeleteInode: NotFound if there is no row. Else the row goes, the names that
// led to it become unknown, and everything that hangs off it goes: its names,
// its directory record, symlink target, xattrs, hold, and its stub rows, each
// of which is counted once. Its dirty row stays, and has its generation.
bool RemoveInode(SqlDb &after, int64_t id) {
  if (std::optional<SqlRow> row = RowOf(after, "inodes", "id", id)) {
    if (std::optional<SqlRow> dirty = RowOf(after, "dirty", "inode", id)) {
      (*dirty)["fuse_gen"] = (*row)["fuse_gen"];
    }
  }
  if (SqlEraseIf(after, "inodes",
                 [&](const SqlRow &row) { return row.Int("id") == id; }) == 0) {
    return false;
  }
  for (const SqlRow &row : SqlRowsOf(after, "dentries")) {
    if (row["inode"] == SqlCell(id)) {
      row["state"] = std::string("unknown");
      row["inode"] = SqlCell{};
    }
  }
  auto child = [&](const SqlRow &row) { return row.Int("parent") == id; };
  SqlEraseIf(after, "dentries", child);
  CountDropped(after, SqlEraseIf(after, "subvolumes", child));
  for (std::string_view table :
       {"directories", "symlinks", "xattrs", "held_inodes"}) {
    SqlEraseIf(after, table,
               [&](const SqlRow &row) { return row.Int("inode") == id; });
  }
  return true;
}

SqlOutcome WithoutInode(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!RemoveInode(out.after, Number(args[0]))) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  return out;
}

// The directories that present names lead to from the root, past the names of
// the root that `past` has the letters of; nothing leads to one of `doubted`.
absl::btree_set<int64_t> DirectoriesReached(
    SqlDb &db, const std::string &past,
    const absl::btree_set<int64_t> &doubted) {
  absl::btree_set<int64_t> listed;
  for (const SqlRow &row : SqlRowsOf(db, "directories")) {
    listed.insert(row.Int("inode"));
  }
  absl::btree_set<int64_t> reached = {kRootInode};
  for (bool grew = true; grew;) {
    grew = false;
    for (const SqlRow &row : SqlRowsOf(db, "dentries")) {
      int64_t parent = row.Int("parent");
      if (!Is(row["state"], "present") || !reached.contains(parent)) continue;
      int64_t id = row.Int("inode");
      bool skipped = parent == kRootInode &&
                     past.find(Text(row["name"])) != std::string::npos;
      if (skipped || doubted.contains(id) || !listed.contains(id)) continue;
      grew = reached.insert(id).second || grew;
    }
  }
  return reached;
}

// The inodes with a mutation's row that is not carried.
absl::btree_set<int64_t> Doubted(SqlDb &db) {
  absl::btree_set<int64_t> doubted;
  for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
    if (Is(row["reason"], "mutation") &&
        row["carried"] == SqlCell(int64_t{0})) {
      doubted.insert(row.Int("inode"));
    }
  }
  return doubted;
}

// ListNotShownOutside: each directory that is not reached, and anything else
// with more links than names in those that are. A mutation's row that is not
// carried has no name that shows it.
SqlOutcome NotShownOutside(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> doubted = Doubted(out.after);
  absl::btree_set<int64_t> reached =
      DirectoriesReached(out.after, Text(args[0]), doubted);
  absl::btree_map<int64_t, int64_t> names;
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "present") && reached.contains(row.Int("parent")) &&
        !doubted.contains(row.Int("inode"))) {
      ++names[row.Int("inode")];
    }
  }
  absl::btree_set<int64_t> ids;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    int64_t id = row.Int("id");
    bool directory = row["mode"] != SqlCell() &&
                     S_ISDIR(static_cast<mode_t>(row.Int("mode")));
    bool shown =
        directory ? reached.contains(id)
                  : row["nlink"] != SqlCell() && names[id] >= row.Int("nlink");
    if (id != kRootInode && !shown) ids.insert(id);
  }
  for (int64_t id : ids) {
    out.rows.push_back({id});
  }
  return out;
}

// ListNotShownOutside with a name for each letter of the argument.
absl::StatusOr<std::vector<SqlCells>> RunListNotShownOutside(
    Context &ctx, std::span<const SqlCell> args) {
  absl::btree_set<std::string> names;
  for (char c : Text(args[0])) {
    names.emplace(1, c);
  }
  ASSIGN_OR_RETURN(std::vector<InodeId> ids, ListNotShownOutside(ctx, names));
  std::vector<SqlCells> rows;
  rows.reserve(ids.size());
  for (InodeId id : ids) {
    rows.push_back({id});
  }
  return rows;
}

// ForgetSides, of one inode: its count and attributes are unknown, its xattrs
// too; its own names go, with a stub for each that had one, counted, and its
// listing is incomplete, a generation on.
SqlOutcome WithoutItsSide(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  bool found = false;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != id) continue;
    found = true;
    row["nlink"] = SqlCell{};
    row["attrs_valid"] = int64_t{0};
    row["xattrs_complete"] = int64_t{0};
  }
  if (!found) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  SqlEraseIf(out.after, "xattrs",
             [&](const SqlRow &row) { return row.Int("inode") == id; });
  auto own = [&](const SqlRow &row) { return row.Int("parent") == id; };
  SqlEraseIf(out.after, "dentries", own);
  CountDropped(out.after, SqlEraseIf(out.after, "subvolumes", own));
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("inode") == id) {
      row["children_complete"] = int64_t{0};
      row["epoch"] = row.Int("epoch") + 1;
    }
  }
  return out;
}

// KnownOutside: the inode has a count of links.
SqlOutcome WhetherKnownOutside(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool known = SqlCount(out.after, "inodes", [&](const SqlRow &row) {
                 return row["id"] == args[0] && row["nlink"] != SqlCell();
               }) > 0;
  out.rows = {{int64_t{known}}};
  return out;
}

// ModeIfNotKnownOutside: that of an inode with none.
SqlOutcome ModeNotKnownOutside(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row["id"] == args[0] && row["nlink"] == SqlCell()) {
      out.rows = {{row["mode"] == SqlCell() ? SqlCell(int64_t{0})
                                            : SqlCell(row.Int("mode"))}};
    }
  }
  return out;
}

// The attributes of a directory but for its count.
SqlTuple DirectoryNotKnownOutside() {
  SqlTuple tuple = SqlAttributeTuples()[1];
  tuple["nlink"] = SqlCell{};
  return tuple;
}

SqlOutcome NamesCounted(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  out.rows = {{SqlCount(out.after, "dentries", [&](const SqlRow &row) {
    return row["inode"] == args[0];
  })}};
  return out;
}

// HasDoubtedRow and HasRowBelowRoot.
SqlOutcome AnyDoubtedRow(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  bool any = SqlCount(out.after, "dirty", [](const SqlRow &row) {
               return Is(row["reason"], "mutation") &&
                      row["carried"] == SqlCell(int64_t{0});
             }) > 0;
  out.rows = {{int64_t{any}}};
  return out;
}
SqlOutcome AnyRowBelowRoot(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  bool any = SqlCount(out.after, "inodes", [](const SqlRow &row) {
               return row.Int("id") != kRootInode;
             }) > 0;
  out.rows = {{int64_t{any}}};
  return out;
}

SqlOutcome InodesCounted(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  out.rows = {
      {SqlCount(out.after, "inodes", [](const SqlRow &) { return true; })}};
  return out;
}

// ForgetValues: the row holds no attribute, as one that never had any.
SqlOutcome WithoutItsValues(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != Number(args[0])) continue;
    row["attrs_valid"] = int64_t{0};
    for (std::string_view column :
         {"mode", "nlink", "uid", "gid", "rdev", "size", "blocks", "blksize",
          "atime_s", "atime_ns", "mtime_s", "mtime_ns", "ctime_s", "ctime_ns",
          "btime_s", "btime_ns"}) {
      row[column] = SqlCell{};
    }
  }
  return out;
}

SqlOutcome InodesListed(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  std::vector<std::pair<int64_t, int64_t>> by_number;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    by_number.emplace_back(row.Int("backing_ino"), row.Int("id"));
  }
  absl::c_sort(by_number);
  for (const auto &[number, id] : by_number) out.rows.push_back({id});
  return out;
}

// PresentName: a present name of the inode (its parent and name), any one of
// them, or none if there is none.
SqlOutcome OnePresentName(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::vector<SqlCells> names;
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "present") && row["inode"] == args[0]) {
      names.push_back({row["parent"], row["name"]});
    }
  }
  if (names.empty()) {
    return out;
  }
  out.rows = {names.front()};
  for (SqlCells &name : names) {
    out.alternatives.push_back(
        SqlAnswer{.rows = {std::move(name)}, .after = db});
  }
  return out;
}

bool IsKept(const SqlCell &names, const SqlCell &name) {
  return Text(names).find(Text(name)) != std::string::npos;
}

// PruneDentriesNotIn: every name of the directory that is not among those kept
// goes, whatever its state; a refused or unknown name takes its stub row with
// it, which the counter counts.
SqlOutcome WithoutNamesNotKept(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  SqlDb before = db;
  int64_t stubs = 0;
  for (SqlRow name : SqlRowsOf(before, "dentries")) {
    bool doomed =
        name.Int("parent") == Number(args[0]) && !IsKept(args[1], name["name"]);
    bool has_stub =
        Is(name["state"], "refused") || Is(name["state"], "unknown");
    if (doomed && has_stub) {
      stubs += SqlEraseIf(out.after, "subvolumes", [&](const SqlRow &stub) {
        return stub["parent"] == name["parent"] && stub["name"] == name["name"];
      });
    }
  }
  SqlEraseIf(out.after, "dentries", [&](const SqlRow &row) {
    return row.Int("parent") == Number(args[0]) &&
           !IsKept(args[1], row["name"]);
  });
  CountDropped(out.after, stubs);
  return out;
}

// ListRowsToRecover: the rows the last run left (not carried), by inode, in
// three lists as rows of a kind and an inode: those of a mutation, those of
// the mutation rows that are directories with a complete listing (a flag of
// 1), and those of an access time or an unseen store, the attributes alone.
SqlOutcome RowsToRecoverOf(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_map<int64_t, int64_t> listing;
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    listing[row.Int("inode")] = row.Int("children_complete");
  }
  absl::btree_map<int64_t, bool> mutation_row;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (row.Int("carried") == 0) {
      mutation_row[row.Int("inode")] = Is(row["reason"], "mutation");
    }
  }
  std::vector<SqlCells> mutated;
  std::vector<SqlCells> listed;
  std::vector<SqlCells> accessed;
  for (const auto &[id, mutation] : mutation_row) {
    if (!mutation) {
      accessed.push_back({std::string("accessed"), id});
      continue;
    }
    mutated.push_back({std::string("mutated"), id});
    auto flag = listing.find(id);
    if (flag != listing.end() && flag->second == 1) {
      listed.push_back({std::string("listed"), id});
    }
  }
  out.rows = std::move(mutated);
  out.rows.insert(out.rows.end(), listed.begin(), listed.end());
  out.rows.insert(out.rows.end(), accessed.begin(), accessed.end());
  return out;
}

// A row of this `needs` or more stays through a sync point (schema.sql).
constexpr int64_t kNeedsStays = 3;
// The needs a dead-open hold's row has at least: its writes are still to come.
constexpr int64_t kNeedsOfADeadOpen = 2;
// The rows of two held inodes with a dirty row of a mutation each: the row of
// inodes, of held_inodes and of dirty, of both.
constexpr int kRowsOfTwoHeldMutations = 6;
// RecoverDirty's scopes: a hold, its row and its inode, twice; and a left
// row with its inode, a name and a directory's listing.
constexpr int kRowsOfADeadOpen = 4;
constexpr int kRowsOfARecovery = 4;
constexpr int kRowsOfTwoDirtyRows = 2;
// The arguments of FindOldestDirty with two bounds: both, and the kept.
constexpr size_t kArgumentsOfTwoBounds = 3;

// `oldest` after a row of this seq: the least seq there is, 0 for none.
void Older(int64_t &oldest, int64_t seq) {
  oldest = oldest == 0 ? seq : std::min(oldest, seq);
}

// CarryDirty: every dirty row is carried (the last run's rows are the start's
// own to keep); it returns how many dirty rows there are, and what the cache
// knows of them in memory: the clock is at the largest seq, and the oldest
// seq of a mutation's row a sync point may clear (needs below 3, a seq past
// 0), and of an access time's, are the ones that drive it (0: none does).
SqlOutcome AllCarried(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  int64_t rows = 0;
  int64_t largest = 0;
  int64_t oldest_mutation = 0;
  int64_t oldest_atime = 0;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    row["carried"] = int64_t{1};
    ++rows;
    largest = std::max(largest, row.Int("seq"));
    bool clearable = row.Int("needs") < kNeedsStays && row.Int("seq") > 0;
    if (clearable && Is(row["reason"], "mutation")) {
      Older(oldest_mutation, row.Int("seq"));
    } else if (clearable && Is(row["reason"], "atime")) {
      Older(oldest_atime, row.Int("seq"));
    }
  }
  out.rows = {{rows},
              {largest, int64_t{oldest_mutation != 0}, oldest_mutation,
               int64_t{oldest_atime != 0}, oldest_atime}};
  return out;
}

// UncarryDirty: no dirty row is carried.
SqlOutcome NoneCarried(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    row["carried"] = int64_t{0};
  }
  return out;
}

// ForgetEveryOwner: no attributes are known, no xattr's value and no refused
// name; which other names there are, and which there are not, still is.
SqlOutcome NoOwnerKnown(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    row["attrs_valid"] = int64_t{0};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "xattrs")) {
    if (row["state"] != SqlCell("present")) continue;
    row["state"] = "unknown";
    row["value"] = SqlCell{};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (row["state"] == SqlCell("refused")) row["state"] = "unknown";
  }
  return out;
}

// ForgetEverySide: nothing is known of any inode and of no name, and every
// listing is incomplete, a generation on. No row goes.
SqlOutcome NothingKnown(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    row["attrs_valid"] = int64_t{0};
    row["xattrs_complete"] = int64_t{0};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "xattrs")) {
    row["state"] = "unknown";
    row["value"] = SqlCell{};
    row["recorded"] = int64_t{0};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    row["children_complete"] = int64_t{0};
    row["epoch"] = row.Int("epoch") + 1;
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    row["state"] = "unknown";
    row["inode"] = SqlCell{};
    row["d_ino"] = SqlCell{};
    row["d_type"] = SqlCell{};
  }
  return out;
}

// ForgetEveryFilesAttrs: no regular file's attributes are known.
SqlOutcome NoFileKnown(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row["mode"] != SqlCell() &&
        S_ISREG(static_cast<mode_t>(row.Int("mode")))) {
      row["attrs_valid"] = int64_t{0};
    }
  }
  return out;
}

// DoubtUnlinkedRows: of a count of 0 nothing is known from now on.
SqlOutcome UnlinkedDoubted(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row["nlink"] == SqlCell(int64_t{0})) {
      row["nlink"] = SqlCell{};
      row["attrs_valid"] = int64_t{0};
    }
  }
  return out;
}

constexpr std::array<std::string_view, 2> kOldestReasons = {"mutation",
                                                            "atime"};

// A kept inode: the 'w' argument's `id:set`.
struct Keeper {
  int64_t id = 0;
  int64_t set = 0;  // 0 dead_held, 1 open_for_write, 2 unmarked_holds
};

std::vector<Keeper> KeepersOf(std::string_view text) {
  std::vector<Keeper> keepers;
  if (text.empty()) {
    return keepers;  // nobody keeps anything: the one empty text that is legal
  }
  // A pair that does not parse, is empty, has a piece too many or names a set
  // there is not would read as "nobody keeps it", in the function's sets and
  // in the specification alike: nothing would show.
  for (std::string_view pair : absl::StrSplit(text, ',')) {
    std::vector<std::string_view> pieces = absl::StrSplit(pair, ':');
    CHECK_EQ(pieces.size(), 2u) << "a 'w' pair is not id:set: '" << pair << "'";
    Keeper keeper;
    CHECK(absl::SimpleAtoi(pieces[0], &keeper.id) &&
          absl::SimpleAtoi(pieces[1], &keeper.set))
        << "a 'w' pair is not id:set: '" << pair << "'";
    CHECK(keeper.set >= 0 && keeper.set < kSqlKeepingSets)
        << "a 'w' pair names a set there is not: '" << pair << "'";
    keepers.push_back(keeper);
  }
  return keepers;
}

// The set a keeper is in: 0 dead_held, 1 open_for_write, 2 unmarked_holds.
absl::flat_hash_set<int64_t> &SetOf(int64_t which,
                                    absl::flat_hash_set<int64_t> &dead_held,
                                    absl::flat_hash_set<int64_t> &open,
                                    absl::flat_hash_set<int64_t> &unmarked) {
  if (which == 0) {
    return dead_held;
  }
  if (which == 1) {
    return open;
  }
  CHECK_EQ(which, 2) << "there are three sets that keep an id";
  return unmarked;
}

// What the arguments of FindOldestDirty say: one bound for both reasons and
// the kept inodes ("bw"), or the two bounds and the kept inodes ("bbw").
struct OldestArguments {
  int64_t mutation_bound = 0;
  int64_t atime_bound = 0;
  std::string kept = {};
};

OldestArguments OldestArgumentsOf(std::span<const SqlCell> args) {
  if (args.size() == kArgumentsOfTwoBounds) {
    return {.mutation_bound = std::get<int64_t>(args[0]),
            .atime_bound = std::get<int64_t>(args[1]),
            .kept = std::get<std::string>(args[2])};
  }
  return {.mutation_bound = std::get<int64_t>(args[0]),
          .atime_bound = std::get<int64_t>(args[0]),
          .kept = std::get<std::string>(args[1])};
}

// FindOldestDirty: of each reason, the seq of the oldest row a sync point may
// clear (not a failed one, not one of a kept inode) past the bound of the
// reason; 0 if there is none. The statement looks at the oldest rows only as
// many as the inodes kept, and one more: the answer is the same.
SqlOutcome OldestClearable(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  OldestArguments given = OldestArgumentsOf(args);
  std::vector<Keeper> kept = KeepersOf(given.kept);
  SqlCells oldest;
  for (std::string_view reason : kOldestReasons) {
    int64_t bound =
        reason == kOldestReasons[0] ? given.mutation_bound : given.atime_bound;
    int64_t seq = 0;
    for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
      bool clearable = Is(row["reason"], reason) &&
                       row.Int("needs") < kNeedsStays &&
                       row.Int("seq") > bound &&
                       !absl::c_any_of(kept, [&](const Keeper &keeper) {
                         return keeper.id == row.Int("inode");
                       });
      if (clearable && (seq == 0 || row.Int("seq") < seq)) {
        seq = row.Int("seq");
      }
    }
    oldest.emplace_back(seq);
  }
  out.rows.push_back(std::move(oldest));
  return out;
}

// ListCoveredNew, then ClearCoveredNew with what it found (as a sync point
// does). A *new object* of the stretch (after, last] is a dirty row with
// needs 0 made at or before `before`. It is *covered* if some directory that
// holds it by a present name has no mutation row that is as old as `before`
// or that failed (formal/writeback.tla, SweepsCreated: some directory, not
// every one: the file is durable with the name in that one, and the other's
// old row stays, to be synced for itself). The list is the covered objects'
// ids in order, and their rows are gone.
bool HasOldOrFailedMutationRow(SqlDb &db, int64_t directory, int64_t before) {
  return absl::c_any_of(SqlRowsOf(db, "dirty"), [&](const SqlRow &row) {
    return row.Int("inode") == directory && Is(row["reason"], "mutation") &&
           (row.Int("seq") <= before || row.Int("needs") == kNeedsStays);
  });
}

bool SomeDirectoryHolds(SqlDb &db, int64_t object, int64_t before) {
  return absl::c_any_of(SqlRowsOf(db, "dentries"), [&](const SqlRow &name) {
    return Is(name["state"], "present") && name.Int("inode") == object &&
           !HasOldOrFailedMutationRow(db, name.Int("parent"), before);
  });
}

SqlOutcome CoveredNewGoes(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t after = Number(args[0]);
  int64_t last = Number(args[1]);
  int64_t before = Number(args[2]);
  absl::btree_set<int64_t> covered;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    int64_t object = row.Int("inode");
    if (object > after && object <= last && row.Int("needs") == 0 &&
        row.Int("seq") <= before &&
        SomeDirectoryHolds(out.after, object, before)) {
      covered.insert(object);
    }
  }
  for (int64_t object : covered) {
    out.rows.push_back({object});
  }
  SqlEraseIf(out.after, "dirty", [&](const SqlRow &row) {
    return covered.contains(row.Int("inode"));
  });
  return out;
}

// ---------------------------------------------------------------------------
// RecoverDirty: what a start makes of the rows a crash left.
//
// Precondition of dead_open: no dirty row is carried (StartRun runs
// UncarryDirty whenever a dead connection lives, and never CarryDirty with
// it); the scope of the dead-open block has none, the recovery's has both.
//
// The rows left are the dirty rows not carried when the recovery reads them,
// after the dead-open block. A *forgotten inode* has its attributes and its
// xattrs unknown (attrs_valid and xattrs_complete 0) and no xattr row and no
// symlink target. An *unknown name* is a dentry of state unknown with no
// inode, never an absent one. A directory's *own names* (its parent column)
// are deleted, which reads unknown only because its listing is then not
// complete (children_complete 0, epoch one more).

// The cells of a row of `table`, those named and NULL elsewhere.
void AddRow(SqlDb &db, std::string_view table,
            std::initializer_list<std::pair<std::string_view, SqlCell>> named) {
  SqlTable &t = db.find(table)->second;
  SqlCells row(t.columns.size());
  for (const auto &[column, cell] : named) {
    row[static_cast<size_t>(absl::c_find(t.columns, column) -
                            t.columns.begin())] = cell;
  }
  t.rows.push_back(std::move(row));
}

// The table's largest seq: the clock the start goes on from.
int64_t LargestSeq(SqlDb &db) {
  int64_t largest = 0;
  for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
    largest = std::max(largest, row.Int("seq"));
  }
  return largest;
}

bool HasRow(SqlDb &db, std::string_view table, std::string_view key,
            int64_t id) {
  return absl::c_any_of(SqlRowsOf(db, table),
                        [&](const SqlRow &row) { return row.Int(key) == id; });
}

// The dead-open block's holds: every regular file with a mutation's row has
// one, a copy of none.
void HoldRegularFiles(SqlDb &db) {
  std::vector<int64_t> files;
  for (const SqlRow &inode : SqlRowsOf(db, "inodes")) {
    const int64_t *mode = std::get_if<int64_t>(&inode["mode"]);
    if (mode != nullptr && (*mode & S_IFMT) == S_IFREG) {
      files.push_back(inode.Int("id"));
    }
  }
  for (int64_t id : files) {
    bool mutated =
        absl::c_any_of(SqlRowsOf(db, "dirty"), [&](const SqlRow &row) {
          return row.Int("inode") == id && Is(row["reason"], "mutation");
        });
    if (mutated && !HasRow(db, "held_inodes", "inode", id)) {
      AddRow(db, "held_inodes",
             {{"inode", id}, {"copied", int64_t{0}}, {"written", int64_t{0}}});
    }
  }
}

// Every held inode's row a mutation's, of `seq` if it had none and of at
// least needs 2; whether there was a hold.
bool MarkHeldInodes(SqlDb &db, int64_t seq) {
  std::vector<int64_t> held;
  for (const SqlRow &row : SqlRowsOf(db, "held_inodes")) {
    held.push_back(row.Int("inode"));
  }
  for (int64_t id : held) {
    bool found = false;
    for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
      if (row.Int("inode") == id) {
        found = true;
        row["reason"] = std::string("mutation");
        row["needs"] = std::max(row.Int("needs"), kNeedsOfADeadOpen);
      }
    }
    if (!found) {
      AddRow(db, "dirty",
             {{"inode", id},
              {"reason", std::string("mutation")},
              {"seq", seq},
              {"carried", int64_t{0}},
              {"needs", kNeedsOfADeadOpen},
              {"untold", int64_t{0}}});
    }
  }
  return !held.empty();
}

// The dead-open block: holds, marks, and holds that stand for no copy.
void DeadOpenBlock(SqlDb &db, int64_t seq) {
  HoldRegularFiles(db);
  if (MarkHeldInodes(db, seq)) {
    for (const SqlRow &row : SqlRowsOf(db, "cache_state")) {
      row["clean_shutdown"] = int64_t{0};
    }
  }
  for (const SqlRow &row : SqlRowsOf(db, "held_inodes")) {
    row["copied"] = int64_t{0};
    row["written"] = int64_t{0};
  }
}

// The inodes of the rows left, by what they are for.
struct LeftRows {
  absl::btree_set<int64_t> mutated = {};  // a mutation's
  absl::btree_set<int64_t> others = {};   // an access time's or a store's
  absl::btree_set<int64_t> stored = {};   // a store's
};

LeftRows LeftOf(SqlDb &db) {
  LeftRows left;
  for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
    if (row.Int("carried") != 0) {
      continue;
    }
    if (Is(row["reason"], "mutation")) {
      left.mutated.insert(row.Int("inode"));
    } else {
      left.others.insert(row.Int("inode"));
    }
    if (Is(row["reason"], "store")) {
      left.stored.insert(row.Int("inode"));
    }
  }
  return left;
}

// The id in a cell, or none for a NULL.
std::optional<int64_t> IdIn(const SqlCell &cell) {
  const int64_t *id = std::get_if<int64_t>(&cell);
  return id == nullptr ? std::nullopt : std::optional<int64_t>(*id);
}

// A directory's own names are unknown, and so is every name elsewhere that led
// to a forgotten inode. The rows stay, and so do the directory's stubs.
void ForgetNames(SqlDb &db, const absl::btree_set<int64_t> &mutated) {
  for (const SqlRow &row : SqlRowsOf(db, "dentries")) {
    std::optional<int64_t> inode = IdIn(row["inode"]);
    if (mutated.contains(row.Int("parent")) ||
        (inode.has_value() && mutated.contains(*inode))) {
      row["state"] = std::string("unknown");
      row["inode"] = std::monostate{};
      row["d_ino"] = std::monostate{};
      row["d_type"] = std::monostate{};
    }
  }
}

// A mutation's inode forgotten: attributes, xattrs, symlink target, and a
// directory's listing.
void ForgetMutated(SqlDb &db, const absl::btree_set<int64_t> &mutated) {
  for (const SqlRow &row : SqlRowsOf(db, "inodes")) {
    if (mutated.contains(row.Int("id"))) {
      row["attrs_valid"] = int64_t{0};
      row["xattrs_complete"] = int64_t{0};
    }
  }
  for (const SqlRow &row : SqlRowsOf(db, "directories")) {
    if (mutated.contains(row.Int("inode"))) {
      row["epoch"] = row.Int("epoch") + row.Int("children_complete");
      row["children_complete"] = int64_t{0};
    }
  }
  ForgetNames(db, mutated);
  auto forgotten = [&](const SqlRow &row) {
    return mutated.contains(row.Int("inode"));
  };
  SqlEraseIf(db, "xattrs", forgotten);
  SqlEraseIf(db, "symlinks", forgotten);
}

// An access time's or a store's inode: its attributes unknown, nothing else.
void ForgetAttributes(SqlDb &db, const absl::btree_set<int64_t> &others) {
  for (const SqlRow &row : SqlRowsOf(db, "inodes")) {
    if (others.contains(row.Int("id"))) {
      row["attrs_valid"] = int64_t{0};
    }
  }
}

// A store's inode with a row: its security.capability unknown, the only xattr
// that is (a punched hole removes it).
void ForgetCapability(SqlDb &db, const absl::btree_set<int64_t> &stored) {
  absl::btree_set<int64_t> missing;
  for (int64_t id : stored) {
    if (HasRow(db, "inodes", "id", id)) {
      missing.insert(id);
    }
  }
  for (const SqlRow &row : SqlRowsOf(db, "xattrs")) {
    if (missing.contains(row.Int("inode")) &&
        Is(row["name"], kCapabilityXattr)) {
      missing.erase(row.Int("inode"));
      row["state"] = std::string("unknown");
      row["value"] = std::monostate{};
      row["recorded"] = int64_t{0};
    }
  }
  for (int64_t id : missing) {
    AddRow(db, "xattrs",
           {{"inode", id},
            {"name", std::string(kCapabilityXattr)},
            {"state", std::string("unknown")},
            {"recorded", int64_t{0}}});
  }
}

// What the cache knows of the rows in memory afterwards: the oldest seq of a
// mutation's row and of an access time's that a sync point may clear.
SqlCells DrivingFlags(SqlDb &db, int64_t clock) {
  int64_t oldest_mutation = 0;
  int64_t oldest_atime = 0;
  for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
    bool clearable = row.Int("needs") < kNeedsStays && row.Int("seq") > 0;
    if (clearable && Is(row["reason"], "mutation")) {
      Older(oldest_mutation, row.Int("seq"));
    } else if (clearable && Is(row["reason"], "atime")) {
      Older(oldest_atime, row.Int("seq"));
    }
  }
  return {clock, int64_t{oldest_mutation != 0}, oldest_mutation,
          int64_t{oldest_atime != 0}, oldest_atime};
}

// RecoverDirty(dead_open): the dead-open block if asked, then each row left
// forgets what it stands for; the rows themselves stay. It returns how many
// rows were left, and the flags. (The durability, sync if and only if
// dead_open, is not in the database: no check here sees it.)
SqlOutcome Recovered(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool dead_open = std::get<int64_t>(args[0]) != 0;
  int64_t clock = LargestSeq(out.after);
  if (dead_open) {
    DeadOpenBlock(out.after, ++clock);
  }
  LeftRows left = LeftOf(out.after);
  int64_t count = SqlCount(out.after, "dirty", [](const SqlRow &row) {
    return row.Int("carried") == 0;
  });
  if (count > 0) {
    ForgetMutated(out.after, left.mutated);
    ForgetAttributes(out.after, left.others);
    ForgetCapability(out.after, left.stored);
  }
  out.rows = {{count}, DrivingFlags(out.after, clock)};
  return out;
}

// ListHeld: the holds, by inode, each with whether it is a written one's.
SqlOutcome HoldsByInode(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_map<int64_t, int64_t> written;
  for (const SqlRow &row : SqlRowsOf(out.after, "held_inodes")) {
    written[row.Int("inode")] = row.Int("written");
  }
  for (const auto &[id, flag] : written) {
    out.rows.push_back({id, flag});
  }
  return out;
}

// ListHeldMutationRows: the holds that are not a written one's and have a
// dirty row of a mutation, by inode.
SqlOutcome HeldWithAMutation(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> mutated;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (Is(row["reason"], "mutation")) {
      mutated.insert(row.Int("inode"));
    }
  }
  absl::btree_set<int64_t> held;
  for (const SqlRow &row : SqlRowsOf(out.after, "held_inodes")) {
    if (row.Int("written") == 0 && mutated.contains(row.Int("inode"))) {
      held.insert(row.Int("inode"));
    }
  }
  for (int64_t id : held) {
    out.rows.push_back({id});
  }
  return out;
}

// Whether `db` has an inode with the id.
bool HasInode(SqlDb &db, int64_t id) {
  return SqlCount(db, "inodes",
                  [&](const SqlRow &row) { return row.Int("id") == id; }) > 0;
}

// Whether the inode's set of xattrs is complete (xattrs_complete).
bool IsComplete(SqlDb &db, int64_t id) {
  return SqlCount(db, "inodes", [&](const SqlRow &row) {
           return row.Int("id") == id && row.Int("xattrs_complete") == 1;
         }) > 0;
}

// ListXattrs (metadata_cache.h): NotFound if there is no row for the inode;
// nullopt (a row of NULL) if the set is not complete or any name in it is
// unknown, a listing must not omit a name that may exist; else the names of
// the present xattrs, sorted (none: no row).
SqlOutcome ListedXattrs(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  if (!HasInode(out.after, id)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  bool unknown = SqlCount(out.after, "xattrs", [&](const SqlRow &row) {
                   return row.Int("inode") == id && Is(row["state"], "unknown");
                 }) > 0;
  if (!IsComplete(out.after, id) || unknown) {
    out.rows = {{SqlCell{}}};
    return out;
  }
  std::vector<std::string> names;
  for (const SqlRow &row : SqlRowsOf(out.after, "xattrs")) {
    if (row.Int("inode") == id && Is(row["state"], "present")) {
      names.push_back(std::get<std::string>(row["name"]));
    }
  }
  std::ranges::sort(names);
  for (std::string &name : names) {
    out.rows.push_back({std::move(name)});
  }
  return out;
}

// XattrsRecordedWhole (metadata_cache.h): whether the inode's set is
// recorded whole: complete, and no name unknown but the capability xattr
// that RecordXattrSet left unknown as the record's own (recorded). False if
// there is no row for the inode. It changes nothing.
SqlOutcome SetRecordedWhole(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  bool unnoted =
      SqlCount(out.after, "xattrs", [&](const SqlRow &row) {
        bool recorded_capability =
            Is(row["name"], kCapabilityXattr) && row.Int("recorded") == 1;
        return row.Int("inode") == id && Is(row["state"], "unknown") &&
               !recorded_capability;
      }) > 0;
  out.rows = {{int64_t{IsComplete(out.after, id) && !unnoted}}};
  return out;
}

// Two connection numbers (the minors of two mounts' devices), and one that is
// no number of a uint32.
constexpr int64_t kFirstConnection = 2;
constexpr int64_t kSecondConnection = 3;
constexpr int64_t kNoConnection = (int64_t{1} << 32) + 2;

// ListHeldMounts: the connections of the held_mounts rows, in order; and
// InvalidArgument if a row holds no connection number (one that is no
// uint32), which mount it stands for being then unknown.
SqlOutcome HeldConnections(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  std::vector<int64_t> connections;
  for (const SqlRow &row : SqlRowsOf(out.after, "held_mounts")) {
    int64_t connection = row.Int("connection");
    if (connection < 0 ||
        connection > int64_t{std::numeric_limits<uint32_t>::max()}) {
      return SqlOutcome{.code = absl::StatusCode::kInvalidArgument,
                        .after = db};
    }
    connections.push_back(connection);
  }
  std::ranges::sort(connections);
  for (int64_t connection : connections) {
    out.rows.push_back({connection});
  }
  return out;
}

// AddHeldMount: the connection is among the rows, once, however often it is
// added.
SqlOutcome WithHeldMount(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool held = SqlCount(out.after, "held_mounts", [&](const SqlRow &row) {
                return row.Int("connection") == Number(args[0]);
              }) > 0;
  if (!held) {
    out.after.at("held_mounts").rows.push_back({args[0]});
  }
  return out;
}

// The notes of hidden names (dcfs/hidden_name_notes.h). An entry that needs the
// object opens them first, which makes the key.
constexpr char kKeyByte = 7;

absl::StatusOr<HiddenNameNotes> OpenNotes(Context &ctx)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return HiddenNameNotes::Open(ctx.cache,
                               []() -> absl::StatusOr<HiddenNameKey> {
                                 HiddenNameKey key;
                                 key.bytes.fill(kKeyByte);
                                 return key;
                               });
}

// The key that is there stays; what is none is an error.
SqlOutcome WithAKey(const SqlDb &db) {
  constexpr size_t kLength = sizeof(HiddenNameKey::bytes);
  SqlOutcome out{.after = db};
  std::vector<SqlRow> keys = SqlRowsOf(out.after, "hidden_name_key");
  if (keys.empty()) {
    out.after.at("hidden_name_key").rows = {
        {int64_t{1}, std::string(kLength, kKeyByte)}};
  } else if (Text(keys.front()["key"]).size() != kLength) {
    out.code = absl::StatusCode::kInvalidArgument;
  }
  return out;
}

FileHandle HandleOf(const SqlCell &type, const SqlCell &bytes) {
  const std::string &text = Text(bytes);
  return FileHandle{.handle_type = static_cast<int>(Number(type)),
                    .bytes = {text.begin(), text.end()}};
}

SqlCell BytesOf(const FileHandle &handle) {
  return std::string(handle.bytes.begin(), handle.bytes.end());
}

bool IsOfHandle(const SqlRow &row, std::span<const SqlCell> args) {
  return row["handle_type"] == args[0] && row["handle"] == args[1];
}

// Note: there is a row of the directory, the boot and the connection, once,
// after the others if it is new.
SqlOutcome WithNote(const SqlDb &db, std::span<const SqlCell> args) {
  constexpr size_t kConnection = 3;  // the argument with it
  SqlOutcome out = WithAKey(db);
  if (out.code != absl::StatusCode::kOk) return out;
  SqlCell boot = absl::StrCat(Number(args[2]));
  int64_t last = 0;
  bool there = false;
  for (const SqlRow &row : SqlRowsOf(out.after, "noted_directories")) {
    last = std::max(last, row.Int("seq"));
    there = there || (IsOfHandle(row, args) && row["boot_id"] == boot &&
                      row["connection"] == args[kConnection]);
  }
  if (!there) {
    out.after.at("noted_directories")
        .rows.push_back({last + 1, args[0], args[1], boot, args[kConnection]});
  }
  return out;
}

// Forget: no row of the directory, of whichever run.
SqlOutcome WithoutNotesOf(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out = WithAKey(db);
  if (out.code != absl::StatusCode::kOk) return out;
  SqlEraseIf(out.after, "noted_directories",
             [&](const SqlRow &row) { return IsOfHandle(row, args); });
  return out;
}

// Directories: every row, by its number.
SqlOutcome EveryNote(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out = WithAKey(db);
  if (out.code != absl::StatusCode::kOk) return out;
  absl::btree_map<int64_t, SqlCells> by_number;
  for (const SqlRow &row : SqlRowsOf(out.after, "noted_directories")) {
    by_number[row.Int("seq")] = {row["handle_type"], row["handle"],
                                 row["boot_id"], row["connection"]};
  }
  for (const auto &[seq, cells] : by_number) out.rows.push_back(cells);
  return out;
}

// The inode number of the object that is noted, which no row has.
constexpr int64_t kLateIno = 3;

// NoteLate: one row of the object, whose `changed` never goes back to 0.
SqlOutcome WithLateObject(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "late_objects")) {
    if (!IsOfHandle(row, args)) continue;
    if (Number(args[2]) == 1) row["changed"] = int64_t{1};
    return out;
  }
  out.after.at("late_objects")
      .rows.push_back({args[0], args[1], kLateIno, args[2], "3"});
  return out;
}

// Late: every row, by the inode number; two of one number in either order.
SqlOutcome EveryLateObject(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out = WithAKey(db);
  if (out.code != absl::StatusCode::kOk) return out;
  for (const SqlRow &row : SqlRowsOf(out.after, "late_objects")) {
    out.rows.push_back(
        {row["ino"], row["handle_type"], row["handle"], row["changed"]});
  }
  std::ranges::sort(out.rows);
  return out;
}

// ForgetSettledObjects: only the rows of the boot stay.
SqlOutcome WithLateObjectsOfBoot(const SqlDb &db,
                                 std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  SqlEraseIf(out.after, "late_objects", [&](const SqlRow &row) {
    return row["boot_id"] != SqlCell(absl::StrCat(Number(args[0])));
  });
  return out;
}

// The value the writes of an xattr give it, the second of its values.
constexpr std::string_view kNewValue = "y";

// The xattr `name` of the inode set to `state` (with `value` and `recorded`):
// its row replaced, or made.
void PutXattrRow(SqlDb &db, int64_t id, const std::string &name,
                 std::string_view state, const SqlCell &value) {
  bool found = false;
  for (const SqlRow &row : SqlRowsOf(db, "xattrs")) {
    if (row.Int("inode") == id && Is(row["name"], name)) {
      found = true;
      row["state"] = std::string(state);
      row["value"] = value;
      row["recorded"] = int64_t{0};
    }
  }
  if (!found) {
    db.at("xattrs").rows.push_back(
        {id, name, std::string(state), value, int64_t{0}});
  }
}

// The specification of a write of one xattr (CachedSetXattr and its kin):
// NotFound if the inode has no row, else the name's row is as `state` and
// `value` say, and nothing else changes (not whether the set is complete).
SqlSpec WritesOneXattr(std::string_view state,
                       std::optional<std::string> written) {
  return [state, value = std::move(written)](const SqlDb &db,
                                             std::span<const SqlCell> args) {
    SqlOutcome out{.after = db};
    if (!HasInode(out.after, Number(args[0]))) {
      return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
    }
    PutXattrRow(out.after, Number(args[0]), Text(args[1]), state,
                value.has_value() ? SqlCell(*value) : SqlCell{});
    return out;
  };
}

// MarkXattrsUnknown: NotFound if no row; else every xattr of the inode goes
// and the set is not complete.
SqlOutcome XattrsForgotten(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  if (!HasInode(out.after, id)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  SqlEraseIf(out.after, "xattrs",
             [&](const SqlRow &row) { return row.Int("inode") == id; });
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") == id) {
      row["xattrs_complete"] = int64_t{0};
    }
  }
  return out;
}

// ReplaceXattrs: NotFound if no row; else the inode's xattrs are exactly the
// names (the letters), each present with the value, and the set is complete.
SqlOutcome XattrsReplaced(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out = XattrsForgotten(db, args);
  if (out.code != absl::StatusCode::kOk) {
    return out;
  }
  int64_t id = Number(args[0]);
  for (char name : Text(args[1])) {
    PutXattrRow(out.after, id, std::string(1, name), "present",
                SqlCell(std::string(kNewValue)));
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") == id) {
      row["xattrs_complete"] = int64_t{1};
    }
  }
  return out;
}

// FillXattr of a name with no value: the name is recorded absent, and a row
// that says what a complete set says anyway (absent) is not kept.
SqlSpec FillsAbsentXattr() {
  return [](const SqlDb &db, std::span<const SqlCell> args) {
    SqlOutcome out = WritesOneXattr("absent", std::nullopt)(db, args);
    if (out.code != absl::StatusCode::kOk) {
      return out;
    }
    int64_t id = Number(args[0]);
    if (IsComplete(out.after, id)) {
      SqlEraseIf(out.after, "xattrs", [&](const SqlRow &row) {
        return row.Int("inode") == id && Is(row["name"], Text(args[1])) &&
               Is(row["state"], "absent");
      });
    }
    out.rows = {{int64_t{1}}};
    return out;
  };
}

// RowOfBackingObject for a probe that every row of its number matches (an
// unknown generation, no stored handle, no stored birth time): any one row
// with that backing inode number, or none; every row with that number and no
// other is what the statement finds.
SqlOutcome SomeRowOfTheNumber(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::vector<int64_t> ids;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("backing_ino") == Number(args[0])) {
      ids.push_back(row.Int("id"));
    }
  }
  if (ids.empty()) {
    return out;
  }
  out.rows = {{ids.front()}};
  for (int64_t id : ids) {
    out.alternatives.push_back(SqlAnswer{.rows = {{id}}, .after = db});
  }
  return out;
}

// The mutants listed in `mutants` are equivalent for the one reason.
std::vector<SqlEquivalent> Listed(
    std::initializer_list<std::string_view> mutants, std::string_view reason) {
  std::vector<SqlEquivalent> listed;
  listed.reserve(mutants.size());
  for (std::string_view mutant : mutants) {
    listed.push_back({.mutant = mutant, .reason = reason});
  }
  return listed;
}

std::vector<SqlEquivalent> Joined(
    std::initializer_list<std::vector<SqlEquivalent>> parts) {
  std::vector<SqlEquivalent> all;
  for (const std::vector<SqlEquivalent> &part : parts) {
    all.insert(all.end(), part.begin(), part.end());
  }
  return all;
}

constexpr std::string_view kInRowOrder =
    "the partial index on these names lists a directory's in the order they "
    "were made";

// GetListingState, for a listing of `of`.
SqlEntry ListingStateEntry(ListingOf of) {
  bool names = of == ListingOf::kNames;
  return SqlEntry{
      .name = names ? "GetListingState (names)" : "GetListingState",
      .tables = {"directories", "dentries"},
      .statements = {names ? kSqlGetListingState : kSqlGetObjectListingState},
      .arguments = "ib",
      .function = [of](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(
            ListingState state,
            GetListingState(ctx, Number(args[0]), Number(args[1]), of));
        return std::vector<SqlCells>{
            {int64_t{state.complete}, state.first_unknown.has_value()
                                          ? SqlCell{*state.first_unknown}
                                          : SqlCell{}}};
      },
      .spec =
          [of](const SqlDb &db, std::span<const SqlCell> args) {
            return TheListingState(db, args, of);
          },
      .vary = {"dentries.inode", "dentries.d_ino"},
      .equivalent =
          Joined({Listed({"SELECT children_complete, (SELECT rowid : "
                          "drop ORDER BY term rowid"},
                         kInRowOrder),
                  names ? std::vector<SqlEquivalent>{}
                        : Listed({"SELECT children_complete, (SELECT rowid : "
                                  "drop ORDER BY term rowid #2"},
                                 kInRowOrder),
                  names ? std::vector<SqlEquivalent>{}
                        : Listed({"SELECT children_complete, (SELECT rowid : "
                                  "drop conjunct after AND (d_ino ...)"},
                                 "the first listed name counts, too")})};
}

// ListUnknownRows, for a listing of `of`.
SqlEntry UnknownRowsEntry(ListingOf of) {
  bool names = of == ListingOf::kNames;
  return SqlEntry{
      .name = names ? "ListUnknownRows (names)" : "ListUnknownRows",
      .tables = {"dentries"},
      .statements = names ? std::vector<std::string_view>{kSqlUnknownRows}
                          : std::vector<std::string_view>{kSqlUnknownRows,
                                                          kSqlListedRows},
      .arguments = "ibb",
      .function = [of](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                         ListUnknownRows(ctx, Number(args[0]), Number(args[1]),
                                         Number(args[2]), of));
        std::vector<SqlCells> rows;
        rows.reserve(unknown.size());
        for (UnknownRow &row : unknown) {
          rows.push_back({row.cursor, std::move(row.name)});
        }
        return rows;
      },
      .spec = UnknownRowsAfter(of),
      // (Of a present name, which has one: dentries' CHECK.)
      .vary = {"dentries.inode", "dentries.d_ino"},
      .equivalent = Joined(
          {Listed({"SELECT rowid, name FROM dentries WHERE p: "
                   "drop ORDER BY term rowid"},
                  kInRowOrder),
           names ? std::vector<SqlEquivalent>{}
                 : Joined({Listed({"SELECT rowid, name, d_ino, d_type FROM "
                                   "d: drop ORDER BY term rowid"},
                                  kInRowOrder),
                           Listed({"SELECT rowid, name, d_ino, d_type FROM "
                                   "d: selects inode for d_ino",
                                   "SELECT rowid, name, d_ino, d_type FROM "
                                   "d: selects d_type for d_ino",
                                   "SELECT rowid, name, d_ino, d_type FROM "
                                   "d: selects d_ino for d_type"},
                                  "only ListEntries gives these two")})})};
}

std::vector<SqlEntry> MakeEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "IsDirComplete",
      .tables = {"directories", "dentries"},
      .statements = {kSqlGetListingState},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool complete, IsDirComplete(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{complete}}};
      },
      .spec = WhetherDirComplete,
      .equivalent = {
          {.mutant = "SELECT children_complete, (SELECT rowid : "
                     "> -> >= after rowid",
           .reason = "the cursor is 0, and no row has that number"},
          {.mutant = "SELECT children_complete, (SELECT rowid : "
                     "drop ORDER BY term rowid",
           .reason =
               "only whether there is an unknown name counts here, not which"},
          {.mutant = "SELECT children_complete, (SELECT rowid : "
                     "reverse ORDER BY term rowid",
           .reason = "only whether there is an unknown name counts here, not "
                     "which"}}});
  for (ListingOf of : {ListingOf::kNames, ListingOf::kObjects}) {
    entries.push_back(ListingStateEntry(of));
  }
  entries.push_back(SqlEntry{
      .name = "NextWithUnknownNames",
      .tables = {"dentries"},
      .statements = {kSqlNextWithUnknownNames},
      .arguments = "b",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::optional<InodeId> next,
                         NextWithUnknownNames(ctx, Number(args[0])));
        if (!next.has_value()) return std::vector<SqlCells>{};
        return std::vector<SqlCells>{{*next}};
      },
      .spec = NextWithUnknown,
      // (Of a present name, which has one: dentries' CHECK.)
      .vary = {"dentries.inode"},
      .equivalent = {{.mutant = "SELECT parent FROM dentries WHERE state : "
                                "drop conjunct after AND (d_ino ...)",
                      .reason = "the other half has the listed names, too"}}});
  for (ListingOf of : {ListingOf::kNames, ListingOf::kObjects}) {
    entries.push_back(UnknownRowsEntry(of));
  }
  entries.push_back(SqlEntry{
      .name = "DeleteInode",
      .tables = {"inodes", "dentries", "subvolumes", "directories", "symlinks",
                 "xattrs", "held_inodes", "dirty", "cache_state"},
      .statements = {kSqlDeleteInode, kSqlRequireInode},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(DeleteInode(ctx, Number(args[0])));
        return std::vector<SqlCells>{};
      },
      .spec = WithoutInode,
      // A present value joins xattrs.state by a CHECK.
      .vary = {"xattrs.value"},
      .equivalent = {
          {.mutant = "drop trigger dentries_unrefused",
           .reason = "its WHEN wants a name going to present or absent; this "
                     "only sets unknown"},
          {.mutant = "drop ON DELETE CASCADE of subvolumes",
           .reason = "the trigger dentries_refused_deleted removes the stubs "
                     "of the names that go with the inode, and no stub is "
                     "left without a name (SqlPossible)"},
          {.mutant = "drop trigger dentries_refused_deleted",
           .reason = "the stub rows of the names that go are the ones the "
                     "inode's own cascade removes, and counts once either "
                     "way"}}});
  entries.push_back(SqlEntry{
      .name = "PruneDentriesNotIn",
      .tables = {"dentries", "subvolumes", "cache_state"},
      .statements = {kSqlSelectDentryNamesInParent, kSqlDeleteDentry},
      .arguments = "ik",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        std::vector<std::string> keep;
        for (char c : Text(args[1])) {
          keep.emplace_back(1, c);
        }
        RETURN_IF_ERROR(PruneDentriesNotIn(ctx, Number(args[0]), keep));
        return std::vector<SqlCells>{};
      },
      .spec = WithoutNamesNotKept,
      // Six rows: two inodes, each with a refused name and its stub, which
      // is what shows the stub's delete is of its own parent's.
      .rows_max = kRowsForTwoStubs,
      // A present name joins its inode by a CHECK.
      .vary = {"dentries.inode"}});
  entries.push_back(SqlEntry{
      .name = "ListNotShownOutside",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "directories", "dirty"},
      .statements = {kSqlDirectoriesIn, kSqlListNamesOfInodes},
      .arguments = "k",
      .function = RunListNotShownOutside,
      .spec = NotShownOutside,
      // (backing_ino: a number that is no id.)
      .values = {{"inodes.backing_ino", {kSqlDerivedKey}},
                 {"dentries.state",
                  {std::string("present"), std::string("unknown")}},
                 {"dirty.reason",
                  {std::string("mutation"), std::string("atime")}}},
      // Only a present name has an inode, by a CHECK.
      .vary = {"dentries.state", "inodes.backing_ino"},
      .second = SqlScopeShape{.id_values = {kRootInode, kDirectoryBelowRoot},
                              .rows_max = kRowsForAMarkedDirectory,
                              .attribute_tuples = kNoneAndADirectorys},
      .more_scopes = {SqlScopeShape{
          .id_values = {kRootInode, kDirectoryBelowRoot, kObjectInIt},
          .row_tables = {"inodes", "dentries", "directories"},
          .rows_max = kRowsForADepthOfTwo,
          .attribute_tuples = kNoneAndADirectorys}},
      .equivalent =
          {{.mutant = "SELECT d.inode, d.name FROM dentries AS : drop conjunct "
                      "after AND (d.state ...)",
            .reason = "a name with an inode is present (the CHECK of dentries "
                      "joins the two)"},
           {.mutant = "SELECT i.id, i.mode, i.nlink, d.parent F: drop ORDER BY "
                      "term i.id",
            .reason = "table inodes is read in the order of its key"}},
      .names = {"a"},
      .ids = {kRootInode, kDirectoryBelowRoot}});
  entries.push_back(SqlEntry{
      .name = "ForgetSides",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "directories", "xattrs",
                 "cache_state"},
      .statements = {kSqlForgetSide, kSqlRequireInode, kSqlDeleteAllXattrs,
                     kSqlSetXattrsComplete, kSqlDeleteDentriesOfParent,
                     kSqlMarkIncomplete},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ForgetSides(ctx, {{Number(args[0])}}));
        return std::vector<SqlCells>{};
      },
      .spec = WithoutItsSide,
      .rows_max = kRowsForAListingAndAnXattr,
      .row_tables = {"inodes", "directories", "xattrs"},
      // A present xattr has a value, by a CHECK.
      .vary = {"xattrs.value"},
      // Two inodes with a refused name and its stub each: the trigger deletes
      // the stub of its own name alone.
      .second =
          SqlScopeShape{.row_tables = {"inodes", "dentries", "subvolumes"},
                        .rows_max = kRowsForTwoStubs,
                        .attribute_tuples = kNoneAndADirectorys,
                        .names = 1}});
  entries.push_back(SqlEntry{
      .name = "KnownOutside",
      .group = SqlGroup::kNames,
      .tables = {"inodes"},
      .statements = {kSqlKnownOutside},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool known, KnownOutside(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{known}}};
      },
      .spec = WhetherKnownOutside});
  entries.push_back(
      SqlEntry{.name = "ModeIfNotKnownOutside",
               .group = SqlGroup::kNames,
               .tables = {"inodes"},
               .statements = {kSqlModeIfNotKnownOutside},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(std::optional<mode_t> mode,
                                  ModeIfNotKnownOutside(ctx, Number(args[0])));
                 if (!mode.has_value()) return std::vector<SqlCells>{};
                 return std::vector<SqlCells>{{int64_t{*mode}}};
               },
               .spec = ModeNotKnownOutside,
               .tuples = {DirectoryNotKnownOutside()}});
  entries.push_back(SqlEntry{
      .name = "CountNamesOf",
      .group = SqlGroup::kNames,
      .tables = {"dentries"},
      .statements = {kSqlCountNamesOf},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(int64_t names, CountNamesOf(ctx, Number(args[0])));
        return std::vector<SqlCells>{{names}};
      },
      .spec = NamesCounted,
      // Only a present name has an inode, by a CHECK.
      .vary = {"dentries.state"}});
  entries.push_back(
      SqlEntry{.name = "CountInodes",
               .group = SqlGroup::kNames,
               .tables = {"inodes"},
               .statements = {kSqlCountInodes},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(int64_t rows, CountInodes(ctx));
                 return std::vector<SqlCells>{{rows}};
               },
               .spec = InodesCounted});
  entries.push_back(
      SqlEntry{.name = "ForgetValues",
               .group = SqlGroup::kNames,
               .tables = {"inodes"},
               .statements = {kSqlForgetValues},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ForgetValues(ctx, Number(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = WithoutItsValues});
  entries.push_back(
      SqlEntry{.name = "ListInodes",
               .group = SqlGroup::kNames,
               .tables = {"inodes"},
               .statements = {kSqlListInodes},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 std::vector<SqlCells> rows;
                 RETURN_IF_ERROR(ListInodes(ctx, [&](InodeId id) {
                   rows.push_back({id});
                   return absl::OkStatus();
                 }));
                 return rows;
               },
               .spec = InodesListed,
               .vary = {"inodes.backing_ino"},
               .equivalent = {{.mutant = "SELECT id FROM inodes ORDER BY "
                                         "backing_i: drop ORDER BY term "
                                         "backing_ino",
                               .reason = "SQLite reads the ids from the index "
                                         "of (backing_ino, backing_gen), the "
                                         "smallest, and so in its order"}}});
  entries.push_back(
      SqlEntry{.name = "HasRowBelowRoot",
               .group = SqlGroup::kNames,
               .tables = {"inodes"},
               .statements = {kSqlHasRowBelowRoot},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(bool any, HasRowBelowRoot(ctx));
                 return std::vector<SqlCells>{{int64_t{any}}};
               },
               .spec = AnyRowBelowRoot,
               .ids = {kRootInode, kDirectoryBelowRoot}});
  entries.push_back(
      SqlEntry{.name = "HasDoubtedRow",
               .group = SqlGroup::kNames,
               .tables = {"dirty"},
               .statements = {kSqlHasDoubtedRow},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(bool any, HasDoubtedRow(ctx));
                 return std::vector<SqlCells>{{int64_t{any}}};
               },
               .spec = AnyDoubtedRow});
  entries.push_back(SqlEntry{
      .name = "PresentName",
      .tables = {"dentries"},
      .statements = {kSqlPresentDentryByInode},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::optional<NamedIn> named,
                         PresentName(ctx, Number(args[0])));
        if (!named.has_value()) {
          return std::vector<SqlCells>{};
        }
        return std::vector<SqlCells>{{named->parent, std::move(named->name)}};
      },
      .spec = OnePresentName,
      .equivalent = {{.mutant = "SELECT parent, name FROM dentries WHERE : "
                                "drop conjunct after AND (state ...)",
                      .reason = "a name with an inode is present (the CHECK "
                                "of dentries joins the two)"}}});
  return entries;
}

// RecoverDirty, in its own group: what a start makes of the rows a crash
// left (the specification is Recovered).
SqlEntry MakeRecoverDirtyEntry() {
  return SqlEntry{
      .name = "RecoverDirty",
      .group = SqlGroup::kRecover,
      .tables = {"dirty", "inodes", "held_inodes", "cache_state", "dentries",
                 "directories", "xattrs", "symlinks"},
      .statements = {kSqlMaxDirtySeq, kSqlDeadOpenHold, kSqlDeadOpenMark,
                     kSqlSetCleanShutdown, kSqlDeadOpenOpensHolds,
                     kSqlCountDirtyToRecover, kSqlRecoverResetDirectories,
                     kSqlRecoverResetDentries, kSqlRecoverResetDentriesUnknown,
                     kSqlRecoverInvalidateInodes,
                     kSqlRecoverInvalidateInodesAtime,
                     kSqlRecoverForgetStoredXattr, kSqlRecoverResetXattrs,
                     kSqlRecoverResetSymlinks, kSqlOldestDirty},
      // Whether a dead connection lives (dead_open).
      .arguments = "d",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ctx.dirty.seq = 0;  // the clock starts at the table's largest seq
        ASSIGN_OR_RETURN(int64_t count,
                         RecoverDirty(ctx, std::get<int64_t>(args[0]) != 0));
        const DirtyState &dirty = ctx.dirty;
        return std::vector<SqlCells>{
            {count},
            {static_cast<int64_t>(dirty.seq), int64_t{dirty.any},
             static_cast<int64_t>(dirty.any_seq), int64_t{dirty.atime},
             static_cast<int64_t>(dirty.atime_seq)}};
      },
      .spec = Recovered,
      .large_scope =
          "a recovery is thirteen statements over eight tables: the dirty "
          "rows alone take every column, and the rows of every table the "
          "statements reach take the columns each names (the rows left, "
          "the names, the xattrs, the symlinks, the directories); a mutant "
          "of one needs the row of another beside it. 585,386 databases in "
          "eight scopes",
      // A directory and a child of it, both left, stand in no scope (that
      // takes five rows): the two forgettings commute, as both make names
      // unknown. Eight
      // scopes (a mutant is found if one finds it; it is run only through those
      // whose function prepares its text, the cheap ones first). The dirty rows
      // alone, every column: the clock, the flags, which rows a sync point may
      // clear.
      .first = SqlScopeShape{.ids = 2,
                             .row_tables = {"dirty"},
                             .rows_max = kRowsOfTwoDirtyRows,
                             .arguments = "f"},
      // A name, refused, unknown or not.
      .second =
          SqlScopeShape{.ids = 2,
                        .row_tables = {"inodes", "dirty", "dentries"},
                        .rows_max = kRowsOfARecovery,
                        .fixed = {"dirty.seq", "dirty.needs", "inodes.mode"},
                        .arguments = "f",
                        .name_values = {"a"}},
      .more_scopes =
          {// The recovery's, with no dead connection: the xattrs and the
           // symlink targets, both kinds of dirty row left and carried, and
           // four rows at most, which a carried row beside a left one takes
           // (the left row makes the recovery run). The names are a and the
           // one xattr the store's statement binds.
           SqlScopeShape{
               .ids = 2,
               .row_tables = {"inodes", "dirty", "xattrs", "symlinks"},
               .rows_max = kRowsOfARecovery,
               .fixed = {"dirty.seq", "dirty.needs", "inodes.mode"},
               .arguments = "f",
               .name_values = {"a", kCapabilityXattr}},
           // The same for the listings and the names.
           SqlScopeShape{
               .ids = 2,
               .row_tables = {"inodes", "dirty", "directories", "dentries"},
               .rows_max = kRowsOfARecovery,
               .fixed = {"dirty.seq", "dirty.needs", "inodes.mode"},
               .arguments = "f",
               .name_values = {"a", kCapabilityXattr}},
           // The dead-open block (a dead connection lives: no row is carried,
           // StartRun uncarries them first): the tables it reads and writes,
           // a mutation's rows of regular files or not, with and without an
           // inode. The durability of its commit (sync if and only if
           // dead_open) is not seen here: the database is in memory, and the
           // scope runs the function inside a durable transaction, which a
           // durable one may nest in. metadata_cache_test's
           // ARecoveryCommitsDurablyOnlyWithDeadOpenRows holds it.
           SqlScopeShape{
               .ids = 2,
               .row_tables = {"inodes", "dirty", "held_inodes"},
               .rows_max = kRowsOfADeadOpen,
               .fixed = {"dirty.carried", "dirty.seq", "inodes.attrs_valid",
                         "inodes.xattrs_complete"},
               .arguments = "t",
               .durable = true},
           // A dead connection, and what the recovery then forgets of the
           // rows the dead-open block has just made: the inode of a held
           // file (its attributes, its xattrs, the names that lead to it),
           // which the order of the block and the recovery is for (a dead
           // mount's writer removes security.capability on the backing
           // alone).
           SqlScopeShape{.ids = 2,
                         .row_tables = {"inodes", "dirty", "held_inodes",
                                        "xattrs", "dentries"},
                         .rows_max = kRowsOfARecovery,
                         .fixed = {"dirty.carried", "dirty.seq", "dirty.needs",
                                   "held_inodes.copied", "held_inodes.written"},
                         .arguments = "t",
                         .name_values = {kCapabilityXattr},
                         .durable = true},
           // The same with the clock, the needs and the two flags of what is
           // known of the file all free: the rows the mark raises (needs 0 and
           // 1 to 2; 2 and 3 stay), the seq it takes (past the table's
           // largest), and what the recovery forgets of a row left at each
           // needs.
           SqlScopeShape{
               .ids = 2,
               .row_tables = {"inodes", "dirty", "held_inodes", "xattrs"},
               .rows_max = kRowsOfARecovery,
               .fixed = {"dirty.carried", "held_inodes.copied",
                         "held_inodes.written", "inodes.mode"},
               .arguments = "t",
               .name_values = {kCapabilityXattr},
               .durable = true},
           // What the recovery forgets of each kind of row at each needs:
           // the dirty row's needs free (and its flags), with the clock
           // and the carrying held, over the listings, the names and the
           // symlink targets. (The scopes that free the needs have no
           // such rows.) A directory whose sync failed (needs 3) has its
           // listing forgotten like any other. rows_max stays four:
           // a name of a left inode in another directory needs them all.
           SqlScopeShape{.ids = 2,
                         .row_tables = {"inodes", "dirty", "directories",
                                        "dentries", "symlinks"},
                         .rows_max = kRowsOfARecovery,
                         .fixed = {"dirty.carried", "dirty.seq", "inodes.mode"},
                         .arguments = "f",
                         .name_values = {"a"}}},
      .equivalent = {
          {.mutant = "INSERT INTO dirty (inode, reason, seq, n: < -> <= after "
                     "needs",
           .reason = "at needs 2 the mark gives 2 either way"},
          {.mutant = "UPDATE cache_state SET clean_shutdown = : drop conjunct "
                     "after WHERE (id ...)",
           .reason = "cache_state has the one row (CHECK id = 1)"},
          {.mutant = "UPDATE inodes SET attrs_valid = 0 WHERE : drop conjunct "
                     "after WHERE (reason ...)",
           .reason = "the statement before forgets a mutation's inode too"},
          {.mutant = "drop trigger subvolumes_dropped",
           .reason = "it follows dentries_unrefused, which fires on none of "
                     "RecoverDirty's names"},
          {.mutant = "drop trigger dentries_unrefused",
           .reason = "RecoverDirty only makes names unknown, and the trigger "
                     "fires when one becomes present or absent"}}};
}

// The entries of the dirty group: the dirty set and what a start recovers.
std::vector<SqlEntry> MakeDirtyEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "ListRowsToRecover",
      .group = SqlGroup::kDirty,
      .tables = {"dirty", "directories"},
      .statements = {kSqlSelectRowsToRecover},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(RowsToRecover found, ListRowsToRecover(ctx));
        std::vector<SqlCells> rows;
        rows.reserve(found.mutated.size() + found.listed.size() +
                     found.accessed.size());
        for (InodeId id : found.mutated) {
          rows.push_back({std::string("mutated"), id});
        }
        for (InodeId id : found.listed) {
          rows.push_back({std::string("listed"), id});
        }
        for (InodeId id : found.accessed) {
          rows.push_back({std::string("accessed"), id});
        }
        return rows;
      },
      .spec = RowsToRecoverOf,
      .equivalent = {
          {.mutant = "SELECT d.inode, CASE d.reason WHEN 'muta: drop ORDER BY "
                     "term d.inode",
           .reason = "dirty's inode is its rowid, the order a scan has"}}});
  entries.push_back(SqlEntry{
      .name = "ListNamesToForget",
      .group = SqlGroup::kDirty,
      .tables = {"dentries", "dirty", "held_inodes"},
      .statements = {kSqlNamesToForget},
      // Whether a dead connection lives (dead_open).
      .arguments = "d",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(
            NamesByDirectory names,
            ListNamesToForget(ctx, std::get<int64_t>(args[0]) != 0));
        return RowsOf(names);
      },
      .spec = NamesToForget,
      // (A name without an inode is not present: dentries' CHECK.)
      .vary = {"dentries.state"},
      // The order alone, which needs more rows than the first scope.
      .second = SqlScopeShape{.row_tables = {"inodes", "dirty", "dentries"},
                              .rows_max = kRowsToShowAnOrder,
                              .attribute_tuples = 1,
                              .fixed = {"dirty.carried"},
                              .arguments = "f"}});
  entries.push_back(SqlEntry{
      .name = "CarryDirty",
      .group = SqlGroup::kDirty,
      .tables = {"dirty"},
      .statements = {kSqlMaxDirtySeq, kSqlCarryDirty, kSqlOldestDirty,
                     kSqlCountDirty},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ctx.dirty.seq = 0;  // the clock starts at the table's largest seq
        ASSIGN_OR_RETURN(int64_t carried, CarryDirty(ctx));
        const DirtyState &dirty = ctx.dirty;
        return std::vector<SqlCells>{
            {carried},
            {static_cast<int64_t>(dirty.seq), int64_t{dirty.any},
             static_cast<int64_t>(dirty.any_seq), int64_t{dirty.atime},
             static_cast<int64_t>(dirty.atime_seq)}};
      },
      .spec = AllCarried,
      .equivalent = {
          {.mutant = "UPDATE dirty SET carried = 1 WHERE carri: drop conjunct "
                     "after WHERE (carried ...)",
           .reason = "a row already carried stays carried"}}});
  entries.push_back(SqlEntry{
      .name = "UncarryDirty",
      .group = SqlGroup::kDirty,
      .tables = {"dirty"},
      .statements = {kSqlUncarryDirty},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(UncarryDirty(ctx));
        return std::vector<SqlCells>{};
      },
      .spec = NoneCarried,
      .equivalent = {
          {.mutant = "UPDATE dirty SET carried = 0 WHERE carri: drop conjunct "
                     "after WHERE (carried ...)",
           .reason = "a row not carried stays not carried"}}});
  entries.push_back(SqlEntry{
      .name = "ForgetEveryOwner",
      .group = SqlGroup::kDirty,
      .tables = {"inodes", "xattrs", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlForgetAllAttributes, kSqlForgetAllRefused,
                     kSqlForgetAllXattrValues},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ForgetEveryOwner(ctx));
        return std::vector<SqlCells>{};
      },
      .spec = NoOwnerKnown,
      // A present xattr has a value, and a present name an inode, by a CHECK.
      .vary = {"xattrs.value", "dentries.inode"},
      .equivalent = {
          {.mutant = "drop trigger dentries_unrefused",
           .reason = "its WHEN wants a name going to present or absent; this "
                     "only sets unknown"},
          {.mutant = "drop trigger subvolumes_dropped",
           .reason = "no stub row is deleted here, so the counter is not "
                     "touched"}}});
  entries.push_back(SqlEntry{
      .name = "ForgetEverySide",
      .group = SqlGroup::kDirty,
      .tables = {"inodes", "xattrs", "directories", "dentries", "subvolumes",
                 "cache_state"},
      .statements = {kSqlForgetAllSides, kSqlForgetAllXattrs,
                     kSqlForgetAllListings, kSqlForgetAllNames},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ForgetEverySide(ctx));
        return std::vector<SqlCells>{};
      },
      .spec = NothingKnown,
      // A present xattr has a value, and a present name an inode, by a CHECK.
      .vary = {"xattrs.value", "dentries.inode"},
      .equivalent = {
          {.mutant = "drop trigger dentries_unrefused",
           .reason = "its WHEN wants a name going to present or absent; this "
                     "only sets unknown"},
          {.mutant = "drop trigger subvolumes_dropped",
           .reason = "no stub row is deleted here, so the counter is not "
                     "touched"}}});
  entries.push_back(
      SqlEntry{.name = "ForgetEveryFilesAttrs",
               .group = SqlGroup::kDirty,
               .tables = {"inodes"},
               .statements = {kSqlForgetFilesAttributes},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ForgetEveryFilesAttrs(ctx));
                 return std::vector<SqlCells>{};
               },
               .spec = NoFileKnown});
  entries.push_back(
      SqlEntry{.name = "DoubtUnlinkedRows",
               .group = SqlGroup::kDirty,
               .tables = {"inodes"},
               .statements = {kSqlDoubtUnlinked},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(DoubtUnlinkedRows(ctx));
                 return std::vector<SqlCells>{};
               },
               .spec = UnlinkedDoubted});
  entries.push_back(SqlEntry{
      .name = "FindOldestDirty",
      .group = SqlGroup::kDirty,
      .tables = {"dirty"},
      .statements = {kSqlOldestDirty},
      // The bound of both reasons (they are two queries of one text), and the
      // inodes kept: each by none or one of the three sets that keep one
      // (OldestSeq adds them up).
      .arguments = "bw",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        absl::flat_hash_set<int64_t> open;
        absl::flat_hash_set<int64_t> unmarked;
        ctx.dead_held.clear();
        OldestArguments given = OldestArgumentsOf(args);
        for (const Keeper &keeper : KeepersOf(given.kept)) {
          SetOf(keeper.set, ctx.dead_held, open, unmarked).insert(keeper.id);
        }
        ctx.open_for_write = &open;
        ctx.unmarked_holds = &unmarked;
        absl::StatusOr<OldestDirty> found = FindOldestDirty(
            ctx, {.mutation = static_cast<uint64_t>(given.mutation_bound),
                  .atime = static_cast<uint64_t>(given.atime_bound)});
        ctx.open_for_write = nullptr;
        ctx.unmarked_holds = nullptr;
        RETURN_IF_ERROR(found.status());
        return std::vector<SqlCells>{{static_cast<int64_t>(found->mutation),
                                      static_cast<int64_t>(found->atime)}};
      },
      .spec = OldestClearable,
      .large_scope =
          "the bound of both reasons with the kept inodes (each by none or "
          "one of three sets), and the two bounds with them, are arguments "
          "of their own, and each mutant of a comparison with a bound "
          "(> to >=) needs a row at the bound, with the other bound and "
          "the kept set around it; 459,984 databases, about 100 seconds",
      // The two bounds, which RecountUntried gives different ones, and the
      // kept inodes: a swap of the reasons' bounds shows here.
      .second = SqlScopeShape{.ids = 2,
                              .row_tables = {"dirty"},
                              .rows_max = kRowsOfTwoDirtyRows,
                              .arguments = "bbw"}});
  entries.push_back(SqlEntry{
      .name = "CoveredNew",
      .group = SqlGroup::kCoveredNew,
      .tables = {"inodes", "dirty", "dentries"},
      .statements = {kSqlListCoveredNew, kSqlClearCoveredNew},
      // The stretch's two bounds, and the snapshot's seq.
      .arguments = "iib",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        DirtyStretch stretch = {.after = Number(args[0]),
                                .last = Number(args[1])};
        uint64_t before = static_cast<uint64_t>(Number(args[2]));
        ASSIGN_OR_RETURN(std::vector<InodeId> covered,
                         ListCoveredNew(ctx, stretch, before));
        RETURN_IF_ERROR(ClearCoveredNew(ctx, stretch, before, covered));
        std::vector<SqlCells> rows;
        rows.reserve(covered.size());
        for (InodeId id : covered) {
          rows.push_back({id});
        }
        return rows;
      },
      .spec = CoveredNewGoes,
      // Not taken: a second name in one parent (the statement only asks
      // whether a holder exists), and the states 'unknown' and 'refused':
      // a CHECK leaves them no inode, which the statement joins on, so
      // 'absent' stands for all three. Nor two holders that each have a
      // dirty row besides the object's (8 rows; the third scope stops at
      // 7): the statement asks of each holder alone, so one without a row
      // stands for one whose row does not qualify.
      .values = {{"dentries.state",
                  {std::string("present"), std::string("absent")}}},
      .large_scope =
          "a holder's row, the object's row and the stretch's two bounds "
          "and the snapshot's seq, each in every place to the others: 499,260 "
          "databases in three scopes",
      // Exhaustive by classes of positions, each standing for all its
      // members: the statement only compares, so only the order of the
      // object, after and last, and of a seq and the snapshot, equality
      // included, matters, never the values. Scope one holds the rows still
      // (a mutation's row, seq 0, needs 0: the object new, its holder old)
      // and puts after and last in every place to the ids (below all, each,
      // above all): every pair of ways, an empty stretch and after = last
      // among them. A NULL, a holder without a row and rows of another
      // directory are classes of their own in every database.
      .first =
          SqlScopeShape{.ids = 2,
                        .row_tables = {"inodes", "dirty", "dentries"},
                        .rows_max = kRowsOfAHolder,
                        .attribute_tuples = 1,
                        .fixed = {"dirty.reason", "dirty.seq", "dirty.needs"},
                        .arguments = "ppb",
                        .name_values = {"a"}},
      // What the rows say, and the bounds as the ids only: an object and a
      // directory that holds it, each row with every reason, seq and needs
      // (the statement compares the holder's reason with 'mutation', its seq
      // with the snapshot's and its needs with 3, the object's seq and needs
      // likewise; every value is kept, for a break at needs 2 is not one at
      // 1), the snapshot's seq in every place to them.
      .second = SqlScopeShape{.ids = 2,
                              .row_tables = {"inodes", "dirty", "dentries"},
                              .rows_max = kRowsOfAHolder,
                              .attribute_tuples = 1,
                              .name_values = {"a"}},
      .more_scopes =
          {// An object and two directories that may hold it, in a stretch of
           // every id (after 0, last above all): some one of them is enough,
           // whatever the other's row is (a name of the object in each
           // parent, one that covers it and one that does not), and two
           // objects in the answer, for its order. The needs hold still (what
           // a holder's needs does is the scope above's, for the statement
           // reads each holder alike).
           SqlScopeShape{.ids = kIdsForTwoHolders,
                         .row_tables = {"inodes", "dirty", "dentries"},
                         .rows_max = kRowsOfTwoHolders,
                         .attribute_tuples = 1,
                         .fixed = {"dirty.needs"},
                         .arguments = "fqb",
                         .name_values = {"a"}}},
      .equivalent = {
          {.mutant = "SELECT inode FROM dirty WHERE inode > ?1: drop conjunct "
                     "after AND (n.state ...)",
           .reason = "the schema's CHECK (state = 'present') = (inode IS NOT "
                     "NULL): a name of the object has an inode only if it is "
                     "present"},
          {.mutant = "DELETE FROM dirty WHERE inode > ?1 AND i: drop conjunct "
                     "after AND (n.state ...)",
           .reason = "the schema's CHECK (state = 'present') = (inode IS NOT "
                     "NULL): a name of the object has an inode only if it is "
                     "present"},
          {.mutant = "SELECT inode FROM dirty WHERE inode > ?1: drop ORDER BY "
                     "term inode",
           .reason =
               "with today's plan: dirty's inode is its rowid, and the "
               "scan has its order; the ORDER BY stays in the statement"}}});
  entries.push_back(SqlEntry{
      .name = "ListHeld",
      .group = SqlGroup::kDirty,
      .tables = {"held_inodes"},
      .statements = {kSqlListHeld},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<HeldRow> held, ListHeld(ctx));
        std::vector<SqlCells> rows;
        rows.reserve(held.size());
        for (const HeldRow &hold : held) {
          rows.push_back({hold.id, int64_t{hold.written}});
        }
        return rows;
      },
      .spec = HoldsByInode,
      .equivalent = {
          {.mutant = "SELECT inode, written FROM held_inodes O: drop ORDER BY "
                     "term inode",
           .reason =
               "held_inodes' inode is its rowid, the order a scan has"}}});
  entries.push_back(SqlEntry{
      .name = "ListHeldMutationRows",
      .group = SqlGroup::kDirty,
      .tables = {"held_inodes", "dirty"},
      .statements = {kSqlHeldMutationRows},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<InodeId> ids, ListHeldMutationRows(ctx));
        std::vector<SqlCells> rows;
        rows.reserve(ids.size());
        for (InodeId id : ids) {
          rows.push_back({id});
        }
        return rows;
      },
      .spec = HeldWithAMutation,
      // Two inodes in the answer: each has its row of inodes, held_inodes and
      // dirty.
      .rows_max = kRowsOfTwoHeldMutations,
      .equivalent = {
          {.mutant = "SELECT h.inode FROM held_inodes AS h JOI: drop ORDER BY "
                     "term h.inode",
           .reason = "the inode is the rowid of both tables, and the join "
                     "walks one of them in that order"}}});
  entries.push_back(MakeRecoverDirtyEntry());
  return entries;
}

// The entries of the xattrs group: the reads of a file's xattrs.
std::vector<SqlEntry> MakeXattrEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "ListXattrs",
      .group = SqlGroup::kXattrs,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlXattrsComplete, kSqlAnyXattrUnknown,
                     kSqlListPresentXattrs},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::optional<std::vector<std::string>> names,
                         ListXattrs(ctx, Number(args[0])));
        std::vector<SqlCells> rows;
        if (!names.has_value()) {
          return std::vector<SqlCells>{{SqlCell{}}};
        }
        for (std::string &name : *names) {
          rows.push_back({std::move(name)});
        }
        return rows;
      },
      .spec = ListedXattrs,
      // A present name has a value, by a CHECK.
      .vary = {"xattrs.value"},
      .equivalent = {{.mutant = "SELECT name FROM xattrs WHERE inode = ? : "
                                "drop ORDER BY term name",
                      .reason = "the plan reads the primary key (inode, name), "
                                "which lists an inode's names in order: the "
                                "ORDER BY is the contract, not what sorts"}}});
  entries.push_back(SqlEntry{
      .name = "XattrsRecordedWhole",
      .group = SqlGroup::kXattrs,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlXattrsRecordedWhole},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool whole, XattrsRecordedWhole(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{whole}}};
      },
      .spec = SetRecordedWhole,
      // A present name has a value, by a CHECK.
      .vary = {"xattrs.value"},
      // One name is the capability xattr, which the statement tells
      // from the others.
      .names = {kCapabilityXattr, "user.b"}});
  return entries;
}

// The entries of the held mounts group: the connections of earlier runs.
std::vector<SqlEntry> MakeHeldMountEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "ListHeldMounts",
      .group = SqlGroup::kHeldMounts,
      .tables = {"held_mounts"},
      .statements = {kSqlListHeldMounts},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<uint32_t> connections,
                         ListHeldMounts(ctx.db));
        std::vector<SqlCells> rows;
        rows.reserve(connections.size());
        for (uint32_t connection : connections) {
          rows.push_back({int64_t{connection}});
        }
        return rows;
      },
      .spec = HeldConnections,
      .equivalent =
          {{.mutant = "SELECT connection FROM held_mounts ORDER: drop ORDER BY "
                      "term connection",
            .reason = "the connection is the table's rowid, which the plan "
                      "walks in order"}},
      // Rows with two connections that are numbers, and one that is not.
      .ids = {kFirstConnection, kSecondConnection, kNoConnection}});
  entries.push_back(
      SqlEntry{.name = "AddHeldMount",
               .group = SqlGroup::kHeldMounts,
               .tables = {"held_mounts"},
               .statements = {kSqlAddHeldMount},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(AddHeldMount(
                     ctx.db, static_cast<uint32_t>(Number(args[0]))));
                 return std::vector<SqlCells>{};
               },
               .spec = WithHeldMount,
               // Both connections are numbers of a uint32.
               .ids = {kFirstConnection, kSecondConnection}});
  return entries;
}

// The entries of the notes of hidden names, in the held mounts group.
std::vector<SqlEntry> MakeHiddenNameEntries() {
  constexpr std::string_view kOneKey =
      "hidden_name_key has one row, whose id is 1 (its CHECK)";
  std::vector<SqlEquivalent> one_key = {
      {.mutant = "SELECT key FROM hidden_name_key WHERE id: drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneKey}};
  std::vector<SqlEquivalent> ordered = one_key;
  ordered.push_back(
      {.mutant = "SELECT handle_type, handle, boot_id, con: drop ORDER BY "
                 "term seq",
       .reason = "seq is the table's rowid, which the plan walks in order"});
  constexpr int kTwoRows = 2;
  SqlScopeShape durable = {
      .id_values = {1, 2}, .rows_max = kTwoRows, .durable = true};
  std::vector<SqlEntry> entries;
  entries.push_back(
      SqlEntry{.name = "HiddenNameNotes::Note",
               .group = SqlGroup::kHeldMounts,
               .tables = {"noted_directories"},
               .statements = {kSqlGetHiddenNameKey, kSqlSetHiddenNameKey,
                              kSqlNoteDirectory},
               .arguments = "inbb",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 AssertMayWaitForDisk();
                 ASSIGN_OR_RETURN(HiddenNameNotes notes, OpenNotes(ctx));
                 RETURN_IF_ERROR(notes.Note(
                     {.directory = HandleOf(args[0], args[1]),
                      .boot_id = absl::StrCat(Number(args[2])),
                      .connection = static_cast<uint32_t>(Number(args[3]))},
                     sqlite3::Durability::kNormal));
                 return std::vector<SqlCells>{};
               },
               .spec = WithNote,
               .first = durable,
               .equivalent = one_key,
               .ids = {1, 2}});
  entries.push_back(
      SqlEntry{.name = "HiddenNameNotes::Forget",
               .group = SqlGroup::kHeldMounts,
               .tables = {"noted_directories"},
               .statements = {kSqlGetHiddenNameKey, kSqlSetHiddenNameKey,
                              kSqlForgetNotedDirectory},
               .arguments = "in",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 AssertMayWaitForDisk();
                 ASSIGN_OR_RETURN(HiddenNameNotes notes, OpenNotes(ctx));
                 RETURN_IF_ERROR(notes.Forget(HandleOf(args[0], args[1])));
                 return std::vector<SqlCells>{};
               },
               .spec = WithoutNotesOf,
               .first = durable,
               .equivalent = one_key,
               .ids = {1, 2}});
  entries.push_back(SqlEntry{
      .name = "HiddenNameNotes::Directories",
      .group = SqlGroup::kHeldMounts,
      .tables = {"noted_directories"},
      .statements = {kSqlGetHiddenNameKey, kSqlSetHiddenNameKey,
                     kSqlListNotedDirectories},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        AssertMayWaitForDisk();
        ASSIGN_OR_RETURN(HiddenNameNotes notes, OpenNotes(ctx));
        ASSIGN_OR_RETURN(std::vector<NotedDirectory> all, notes.Directories());
        std::vector<SqlCells> rows;
        rows.reserve(all.size());
        for (const NotedDirectory &noted : all) {
          rows.push_back({int64_t{noted.directory.handle_type},
                          BytesOf(noted.directory), noted.boot_id,
                          int64_t{noted.connection}});
        }
        return rows;
      },
      .spec = EveryNote,
      .first = durable,
      .equivalent = ordered});
  entries.push_back(SqlEntry{
      .name = "HiddenNameNotes::NoteLate",
      .group = SqlGroup::kHeldMounts,
      .tables = {"late_objects"},
      .statements = {kSqlNoteLateObject},
      .arguments = "ind",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        LateObject late = {.object = HandleOf(args[0], args[1]),
                           .ino = kLateIno,
                           .changed = Number(args[2]) == 1};
        RETURN_IF_ERROR(HiddenNameNotes::NoteLate(ctx.db, {{late}}, "3"));
        return std::vector<SqlCells>{};
      },
      .spec = WithLateObject,
      .first = durable,
      .ids = {1, 2}});
  entries.push_back(SqlEntry{
      .name = "HiddenNameNotes::Late",
      .group = SqlGroup::kHeldMounts,
      .tables = {"late_objects"},
      .statements = {kSqlGetHiddenNameKey, kSqlSetHiddenNameKey,
                     kSqlListLateObjects},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        AssertMayWaitForDisk();
        ASSIGN_OR_RETURN(HiddenNameNotes notes, OpenNotes(ctx));
        ASSIGN_OR_RETURN(std::vector<LateObject> all, notes.Late());
        std::vector<SqlCells> rows;
        rows.reserve(all.size());
        for (const LateObject &late : all) {
          rows.push_back({static_cast<int64_t>(late.ino),
                          int64_t{late.object.handle_type},
                          BytesOf(late.object), int64_t{late.changed}});
        }
        return rows;
      },
      .spec = EveryLateObject,
      .first = durable,
      .equivalent = one_key});
  entries.push_back(
      SqlEntry{.name = "ForgetSettledObjects",
               .group = SqlGroup::kHeldMounts,
               .tables = {"late_objects"},
               .statements = {kSqlForgetLateObjects},
               .arguments = "b",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ForgetSettledObjects(
                     ctx.db, absl::StrCat(Number(args[0]))));
                 return std::vector<SqlCells>{};
               },
               .spec = WithLateObjectsOfBoot,
               .rows_max = kTwoRows,
               .ids = {1, 2}});
  return entries;
}

// The entries of the xattr writes group.
std::vector<SqlEntry> MakeXattrWriteEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(
      SqlEntry{.name = "CachedSetXattr",
               .group = SqlGroup::kXattrWrites,
               .tables = {"inodes", "xattrs"},
               .statements = {kSqlRequireInode, kSqlPutXattr},
               .arguments = "in",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(CachedSetXattr(ctx, Number(args[0]),
                                                Text(args[1]), kNewValue));
                 return std::vector<SqlCells>{};
               },
               .spec = WritesOneXattr("present", std::string(kNewValue))});
  entries.push_back(SqlEntry{
      .name = "CachedRemoveXattr",
      .group = SqlGroup::kXattrWrites,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlRequireInode, kSqlPutXattr},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(CachedRemoveXattr(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{};
      },
      .spec = WritesOneXattr("absent", std::nullopt)});
  entries.push_back(SqlEntry{
      .name = "ForgetXattr",
      .group = SqlGroup::kXattrWrites,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlRequireInode, kSqlPutXattr},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ForgetXattr(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{};
      },
      .spec = WritesOneXattr("unknown", std::nullopt)});
  entries.push_back(
      SqlEntry{.name = "MarkXattrsUnknown",
               .group = SqlGroup::kXattrWrites,
               .tables = {"inodes", "xattrs"},
               .statements = {kSqlRequireInode, kSqlDeleteAllXattrs,
                              kSqlSetXattrsComplete},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(MarkXattrsUnknown(ctx, Number(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = XattrsForgotten,
               // A present name has a value, by a CHECK.
               .vary = {"xattrs.state", "xattrs.value"}});
  entries.push_back(SqlEntry{
      .name = "ReplaceXattrs",
      .group = SqlGroup::kXattrWrites,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlRequireInode, kSqlDeleteAllXattrs, kSqlPutXattr,
                     kSqlSetXattrsComplete},
      .arguments = "ik",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        std::vector<std::pair<std::string, std::string>> xattrs;
        for (char name : Text(args[1])) {
          xattrs.emplace_back(std::string(1, name), std::string(kNewValue));
        }
        RETURN_IF_ERROR(ReplaceXattrs(ctx, Number(args[0]), xattrs));
        return std::vector<SqlCells>{};
      },
      .spec = XattrsReplaced,
      // A present name has a value, by a CHECK.
      .vary = {"xattrs.state", "xattrs.value"},
      .equivalent = {
          {.mutant =
               "INSERT INTO xattrs (inode, name, state, : drop SET term state",
           .reason = "every row of the inode is deleted first and the "
                     "names of the call are distinct, so no insert meets "
                     "a row"},
          {.mutant =
               "INSERT INTO xattrs (inode, name, state, : drop SET term value",
           .reason = "every row of the inode is deleted first and the "
                     "names of the call are distinct, so no insert meets "
                     "a row"},
          {.mutant = "INSERT INTO xattrs (inode, name, state, : drop SET term "
                     "recorded",
           .reason = "every row of the inode is deleted first and the "
                     "names of the call are distinct, so no insert meets "
                     "a row"},
          {.mutant = "INSERT INTO xattrs (inode, name, state, : drop ON "
                     "CONFLICT clause",
           .reason = "every row of the inode is deleted first and the "
                     "names of the call are distinct, so no insert meets "
                     "a row"}}});
  entries.push_back(SqlEntry{
      .name = "FillXattr",
      .group = SqlGroup::kXattrWrites,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlRequireInode, kSqlPutXattr},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool filled,
                         FillXattr(ctx, BeginFill(ctx), Number(args[0]),
                                   Text(args[1]), kNewValue));
        return std::vector<SqlCells>{{int64_t{filled}}};
      },
      .spec =
          [](const SqlDb &db, std::span<const SqlCell> args) {
            SqlOutcome out =
                WritesOneXattr("present", std::string(kNewValue))(db, args);
            if (out.code == absl::StatusCode::kOk) {
              out.rows = {{int64_t{1}}};
            }
            return out;
          }});
  entries.push_back(SqlEntry{
      .name = "FillXattrAbsent",
      .group = SqlGroup::kXattrWrites,
      .tables = {"inodes", "xattrs"},
      .statements = {kSqlRequireInode, kSqlPutXattr,
                     kSqlDropImpliedAbsentXattr},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool filled,
                         FillXattr(ctx, BeginFill(ctx), Number(args[0]),
                                   Text(args[1]), std::nullopt));
        return std::vector<SqlCells>{{int64_t{filled}}};
      },
      .spec = FillsAbsentXattr(),
      .equivalent = {{.mutant =
                          "DELETE FROM xattrs WHERE inode = ?1 AND : drop "
                          "conjunct after AND (state ...)",
                      .reason = "the row was written absent just before"}}});
  return entries;
}

// The columns the C++ decision reads (generation, handle, birth time) are not
// what this probe varies: matching_rows_test has them.
constexpr std::string_view kLeftToTable =
    "the C++ decision reads this column; matching_rows_test varies it";

// The entries of the identity group: the rows of a backing inode number.
std::vector<SqlEntry> MakeIdentityEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(
      SqlEntry{.name = "RowOfBackingObject",
               .group = SqlGroup::kIdentity,
               .tables = {"inodes"},
               .statements = {kSqlFindMatchingInodes},
               .arguments = "o",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 // A handle, an unknown generation and no birth time: whatever
                 // the rows of the number say, they are the object (the table
                 // of dcfs/testonly/matching_rows_test.cc has the decision).
                 struct statx stx{};
                 stx.stx_ino = static_cast<uint64_t>(Number(args[0]));
                 FileHandle handle{.handle_type = 1, .bytes = {'x'}};
                 ASSIGN_OR_RETURN(std::optional<InodeId> row,
                                  RowOfBackingObject(ctx, handle, 0, stx));
                 if (!row.has_value()) {
                   return std::vector<SqlCells>{};
                 }
                 return std::vector<SqlCells>{{int64_t{*row}}};
               },
               .spec = SomeRowOfTheNumber,
               .equivalent = {
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects backing_gen for fuse_gen",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects handle_type for fuse_gen",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects backing_ino for backing_gen",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects fuse_gen for backing_gen",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects fuse_gen for handle_type",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects ctime_ns for btime_s",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects btime_ns for btime_s",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects btime_s for btime_ns",
                    .reason = kLeftToTable},
                   {.mutant = "SELECT id, fuse_gen, backing_gen, handle: "
                              "selects xattrs_complete for btime_ns",
                    .reason = kLeftToTable},
               }});
  return entries;
}

// --- The names of a directory ------------------------------------------------

// Whether the directory's listing is complete, as CachedLookup and its kin
// read it: no row is not complete; a flag that is neither 0 nor 1 is damaged.
// `damaged` is set for it.
bool ListingComplete(SqlDb &db, int64_t dir, bool &damaged) {
  int64_t flag = 0;
  for (const SqlRow &row : SqlRowsOf(db, "directories")) {
    if (row.Int("inode") == dir) {
      flag = row.Int("children_complete");
    }
  }
  damaged = flag != 0 && flag != 1;
  return flag == 1;
}

// The id of the stub of the name (parent, name): 0 if it has none.
int64_t StubOf(SqlDb &db, const SqlRow &name) {
  int64_t stub = 0;
  for (const SqlRow &s : SqlRowsOf(db, "subvolumes")) {
    if (s["parent"] == name["parent"] && s["name"] == name["name"]) {
      stub = Number(s["id"]);
    }
  }
  return stub;
}

// CachedLookup: what is cached for the name: a present name is found, with
// its inode; an absent one is negative; a refused one is refused, with its
// stub; an unknown one unknown. No row for the name: the listing's
// completeness decides (complete: negative, else unknown).
SqlOutcome WhatIsCachedForName(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  using Kind = LookupResult::Kind;
  auto answer = [&](Kind kind, int64_t id) {
    out.rows = {{static_cast<int64_t>(kind), id}};
  };
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (row.Int("parent") != Number(args[0]) || row["name"] != args[1]) {
      continue;
    }
    const std::string &state = Text(row["state"]);
    if (state == "present") {
      answer(Kind::kFound, Number(row["inode"]));
    } else if (state == "refused") {
      answer(Kind::kRefused, StubOf(out.after, row));
    } else {
      answer(state == "absent" ? Kind::kNegative : Kind::kUnknown, 0);
    }
    return out;
  }
  bool damaged = false;
  bool complete = ListingComplete(out.after, Number(args[0]), damaged);
  if (damaged) {
    out.code = absl::StatusCode::kInvalidArgument;
    return out;
  }
  answer(complete ? Kind::kNegative : Kind::kUnknown, 0);
  return out;
}

// CachedParentOf: the root is its own parent; no row for the directory is
// NotFound; the one present name that leads to it gives its parent; none
// gives nothing (unknown); more than one is a cache that disagrees with
// itself, which the function refuses.
SqlOutcome ParentOfDirectory(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t dir = Number(args[0]);
  if (dir == kRootInode) {
    out.rows = {{int64_t{kRootInode}}};
    return out;
  }
  if (!HasInode(out.after, dir)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  std::vector<SqlCells> parents;
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "present") && Number(row["inode"]) == dir) {
      parents.push_back({row["parent"]});
    }
  }
  if (parents.size() > 1) {
    out.code = absl::StatusCode::kInternal;
  } else {
    out.rows = std::move(parents);
  }
  return out;
}

// What a write of a name's state does, as the schema has it: the name's row is
// the state (and the inode, if present; and what its directory says of it, if
// that is given), made or replaced in place; a name that
// was refused or unknown and is now present or absent loses its stub, which
// the counter counts.
void PutName(SqlDb &db, const SqlCell &parent, const SqlCell &name,
             std::string_view state, const SqlCell &inode,
             const SqlCell &d_ino = SqlCell{},
             const SqlCell &d_type = SqlCell{}) {
  bool found = false;
  for (const SqlRow &row : SqlRowsOf(db, "dentries")) {
    if (row["parent"] != parent || row["name"] != name) {
      continue;
    }
    found = true;
    bool was_stubbed =
        Is(row["state"], "refused") || Is(row["state"], "unknown");
    if (was_stubbed && (state == "present" || state == "absent")) {
      CountDropped(db, SqlEraseIf(db, "subvolumes", [&](const SqlRow &stub) {
                     return stub["parent"] == parent && stub["name"] == name;
                   }));
    }
    row["state"] = std::string(state);
    row["inode"] = inode;
    row["d_ino"] = d_ino;
    row["d_type"] = d_type;
  }
  if (!found) {
    db.at("dentries")
        .rows.push_back(
            {parent, name, std::string(state), inode, d_ino, d_type});
  }
}

// A write that makes the names `names` (the letters of args[1], or the one
// name of it) of the directory the state: NotFound if the directory has no
// row (and, for a present name, the inode it leads to has none).
SqlSpec PutsNames(std::string_view state, bool a_set, bool with_inode) {
  return [state, a_set, with_inode](const SqlDb &db,
                                    std::span<const SqlCell> args) {
    SqlOutcome out{.after = db};
    bool missing = !HasInode(out.after, Number(args[0])) ||
                   (with_inode && !HasInode(out.after, Number(args[2])));
    if (missing) {
      return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
    }
    std::vector<std::string> names;
    if (a_set) {
      for (char c : Text(args[1])) {
        names.emplace_back(1, c);
      }
    } else {
      names.push_back(Text(args[1]));
    }
    for (const std::string &name : names) {
      PutName(out.after, args[0], SqlCell(name), state,
              with_inode ? args[2] : SqlCell{});
    }
    return out;
  };
}

// SetListed: the name is unknown, with what its directory says of it, whatever
// it was. A directory with no row is refused by the foreign key.
SqlOutcome ListsName(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return {.code = absl::StatusCode::kFailedPrecondition, .after = db};
  }
  PutName(out.after, args[0], args[1], "unknown", SqlCell{}, args[2],
          int64_t{S_IFDIR});
  return out;
}

// EnsureDentry: the name is unknown if it had no row; else nothing changes. A
// directory with no row is refused by the foreign key.
SqlOutcome EnsuresName(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return {.code = absl::StatusCode::kFailedPrecondition, .after = db};
  }
  bool named =
      absl::c_any_of(SqlRowsOf(out.after, "dentries"), [&](const SqlRow &row) {
        return row["parent"] == args[0] && row["name"] == args[1];
      });
  if (!named) PutName(out.after, args[0], args[1], "unknown", SqlCell{});
  return out;
}

// MoveDentryToTheEnd: the name's row, if there is one, has the number after the
// last. What tells is ListUnknownRows, whose cursors are the rows' numbers.
SqlOutcome MovesNameToTheEnd(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<SqlCells> moved;
  int64_t rowid = 0;  // The rows are in the order they were made.
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    ++rowid;
    if (row["parent"] != args[0] || !MustBeProbed(row, ListingOf::kNames)) {
      continue;
    }
    if (row["name"] == args[1]) {
      moved = SqlCells{int64_t{0}, row["name"]};
    } else {
      out.rows.push_back({rowid, row["name"]});
    }
  }
  if (moved.has_value()) out.rows.push_back({rowid + 1, (*moved)[1]});
  return out;
}

// MarkDirComplete: NotFound if no row; else the directory's record says
// `complete`, made if there was none, and a write of "incomplete" is a
// generation on (the epoch of a record that was there).
SqlSpec MarksDirectory(bool complete) {
  return [complete](const SqlDb &db, std::span<const SqlCell> args) {
    SqlOutcome out{.after = db};
    if (!HasInode(out.after, Number(args[0]))) {
      return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
    }
    bool found = false;
    for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
      if (row.Int("inode") == Number(args[0])) {
        found = true;
        row["children_complete"] = int64_t{complete};
        row["epoch"] = row.Int("epoch") + (complete ? 0 : 1);
      }
    }
    if (!found) {
      out.after.at("directories")
          .rows.push_back({args[0], int64_t{complete}, int64_t{0}});
    }
    return out;
  };
}

// ForgetNegativeDentries: NotFound if no row; else the absent and the refused
// names of the directory are unknown (the stubs stay), and its listing is
// incomplete, a generation on, if it has a record.
SqlOutcome WithoutNegativeNames(const SqlDb &db,
                                std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t dir = Number(args[0]);
  if (!HasInode(out.after, dir)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (row.Int("parent") == dir &&
        (Is(row["state"], "absent") || Is(row["state"], "refused"))) {
      row["state"] = std::string("unknown");
    }
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("inode") == dir) {
      row["children_complete"] = int64_t{0};
      row["epoch"] = row.Int("epoch") + 1;
    }
  }
  return out;
}

// ForgetPositiveDentries: NotFound if no row; else the names of the directory
// that were there are unknown, and so are the listed ones, with no word of what
// the directory said of them.
SqlOutcome WithoutPositiveNames(const SqlDb &db,
                                std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (row["parent"] != args[0]) continue;
    row["d_ino"] = SqlCell{};
    row["d_type"] = SqlCell{};
    if (!Is(row["state"], "present")) continue;
    row["state"] = std::string("unknown");
    row["inode"] = SqlCell{};
  }
  return out;
}

// The trigger that deletes the stub of a name that is given a present or
// absent state: for a write that sets none of those.
std::vector<SqlEquivalent> UnrefusingNeverFires(std::string_view why) {
  return Listed({"drop trigger dentries_unrefused"}, why);
}

// The counter of the stub rows that go: for a write that deletes none.
std::vector<SqlEquivalent> StubCounterNeverFires(std::string_view why) {
  return Listed({"drop trigger subvolumes_dropped"}, why);
}

constexpr std::string_view kWritesUnknown =
    "the trigger wants a name going to present or absent; this writes unknown";
constexpr std::string_view kNoStubGoes =
    "no stub row is deleted here, so the counter is not touched";
// With a state that is not present, the name's inode is NULL, which a column
// not named takes too.
constexpr std::string_view kInodeIsNull =
    "the inode of this name is NULL, which an inode column that is left out "
    "of the insert holds too";
std::vector<SqlEntry> MakeNameEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "CachedLookup",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "directories"},
      .statements = {kSqlLookup, kSqlChildrenComplete},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(LookupResult found,
                         CachedLookup(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{
            {static_cast<int64_t>(found.kind), int64_t{found.id}}};
      },
      .spec = WhatIsCachedForName,
      // Six rows: a stub of the name's own directory and of its name in
      // another, which is what shows the join's two conjuncts.
      .rows_max = kRowsForTwoStubs,
      .every_argument = true});
  entries.push_back(SqlEntry{
      .name = "CachedParentOf",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries"},
      .statements = {kSqlParentOf},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::optional<InodeId> parent,
                         CachedParentOf(ctx, Number(args[0])));
        if (!parent.has_value()) {
          return std::vector<SqlCells>{};
        }
        return std::vector<SqlCells>{{int64_t{*parent}}};
      },
      .spec = ParentOfDirectory,
      .equivalent = {{.mutant = "SELECT d.parent FROM inodes i LEFT JOIN : "
                                "drop conjunct after AND (d.state ...)",
                      .reason = "a dentry that leads to an inode is present, "
                                "by the schema's CHECK"}}});
  entries.push_back(SqlEntry{
      .name = "LinkDentry",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlRequireInode, kSqlPutDentry},
      .arguments = "ini",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(
            LinkDentry(ctx, Number(args[0]), Text(args[1]), Number(args[2])));
        return std::vector<SqlCells>{};
      },
      .spec = PutsNames("present", false, true),
      .rows_max = kRowsForTwoStubs,
      .equivalent =
          Listed({"CREATE TRIGGER dentries_unrefused AFTER : state 'absent' -> "
                  "'present'"},
                 "this writes present, which the list still has")});
  entries.push_back(SqlEntry{
      .name = "SetNegative",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlRequireInode, kSqlPutDentry},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(SetNegative(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{};
      },
      .spec = PutsNames("absent", false, false),
      .rows_max = kRowsForTwoStubs,
      .equivalent = Joined(
          {Listed({"INSERT INTO dentries (parent, name, stat: inode -> parent"},
                  kInodeIsNull),
           Listed({"CREATE TRIGGER dentries_unrefused AFTER : state 'present' "
                   "-> 'absent'"},
                  "this writes absent, which the list still has")})});
  entries.push_back(SqlEntry{
      .name = "MarkUnknown",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlRequireInode, kSqlPutDentry},
      .arguments = "ik",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        std::vector<std::string> names;
        for (char c : Text(args[1])) {
          names.emplace_back(1, c);
        }
        RETURN_IF_ERROR(MarkUnknown(ctx, Number(args[0]), names));
        return std::vector<SqlCells>{};
      },
      .spec = PutsNames("unknown", true, false),
      .equivalent = Joined(
          {Listed({"INSERT INTO dentries (parent, name, stat: inode -> parent"},
                  kInodeIsNull),
           UnrefusingNeverFires(kWritesUnknown),
           StubCounterNeverFires(kNoStubGoes)})});
  entries.push_back(SqlEntry{
      .name = "SetListed",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlPutDentry},
      .arguments = "inb",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(SetListed(
            ctx, Number(args[0]), Text(args[1]),
            {.ino = static_cast<uint64_t>(Number(args[2])), .type = S_IFDIR}));
        return std::vector<SqlCells>{};
      },
      .spec = ListsName,
      .equivalent = Joined(
          {Listed({"INSERT INTO dentries (parent, name, stat: inode -> parent"},
                  kInodeIsNull),
           UnrefusingNeverFires(kWritesUnknown),
           StubCounterNeverFires(kNoStubGoes)})});
  entries.push_back(SqlEntry{
      .name = "EnsureDentry",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries"},
      .statements = {kSqlEnsureDentry},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(EnsureDentry(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{};
      },
      .spec = EnsuresName,
      // A present name, which must stay so, has an inode (the CHECK).
      .vary = {"dentries.inode"}});
  entries.push_back(SqlEntry{
      .name = "IsNameLeftUnknown",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries"},
      .statements = {kSqlIsNameLeftUnknown},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(
            bool left, IsNameLeftUnknown(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{{int64_t{left}}};
      },
      .spec = WhetherNameIsLeftUnknown,
      .vary = {"dentries.inode", "dentries.d_ino"}});
  entries.push_back(SqlEntry{
      .name = "MoveDentryToTheEnd",
      .group = SqlGroup::kNames,
      .tables = {"dentries"},
      .statements = {kSqlMoveDentryToTheEnd, kSqlUnknownRows},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(
            MoveDentryToTheEnd(ctx, Number(args[0]), Text(args[1])));
        ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                         ListUnknownRows(ctx, Number(args[0]), 0,
                                         std::numeric_limits<int64_t>::max(),
                                         ListingOf::kNames));
        std::vector<SqlCells> rows;
        rows.reserve(unknown.size());
        for (UnknownRow &row : unknown) {
          rows.push_back({row.cursor, std::move(row.name)});
        }
        return rows;
      },
      .spec = MovesNameToTheEnd,
      .vary = {"dentries.inode"},
      // ListUnknownRows only shows the numbers: its own entry is for it.
      .equivalent = {
          {.mutant = "SELECT rowid, name FROM dentries WHERE p: > -> >= after "
                     "rowid",
           .reason = "the cursor is 0, and no row has that number"},
          {.mutant = "SELECT rowid, name FROM dentries WHERE p: drop ORDER BY "
                     "term rowid",
           .reason = "the partial index on unknown names lists a directory's "
                     "names in the order of their numbers"},
          {.mutant = "SELECT rowid, name FROM dentries WHERE p: LIMIT one less",
           .reason = "the limit is more than there are rows"}}});
  for (bool complete : {true, false}) {
    entries.push_back(SqlEntry{
        .name = complete ? "MarkDirComplete" : "MarkDirIncomplete",
        .group = SqlGroup::kNames,
        .tables = {"inodes", "directories"},
        .statements = {kSqlRequireInode, kSqlMarkDirComplete},
        .arguments = "i",
        .function = [complete](Context &ctx, std::span<const SqlCell> args)
            -> absl::StatusOr<std::vector<SqlCells>> {
          RETURN_IF_ERROR(MarkDirComplete(ctx, Number(args[0]), complete));
          return std::vector<SqlCells>{};
        },
        .spec = MarksDirectory(complete),
        .equivalent = complete
                          ? Listed({"INSERT INTO directories (inode, children: "
                                    "children_complete 0 -> 2",
                                    "INSERT INTO directories (inode, children: "
                                    "drop SET term epoch"},
                                   "writing complete adds 0 to the epoch: "
                                   "MarkDirIncomplete shows these")
                          : std::vector<SqlEquivalent>{}});
  }
  entries.push_back(
      SqlEntry{.name = "ForgetNegativeDentries",
               .group = SqlGroup::kNames,
               .tables = {"inodes", "dentries", "directories", "subvolumes"},
               .statements = {kSqlRequireInode, kSqlNegativeDentriesToUnknown,
                              kSqlMarkIncomplete},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ForgetNegativeDentries(ctx, Number(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = WithoutNegativeNames,
               .equivalent = Joined({UnrefusingNeverFires(kWritesUnknown),
                                     StubCounterNeverFires(kNoStubGoes)})});
  entries.push_back(
      SqlEntry{.name = "ForgetPositiveDentries",
               .group = SqlGroup::kNames,
               .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
               .statements = {kSqlRequireInode, kSqlPositiveDentriesToUnknown},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ForgetPositiveDentries(ctx, Number(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = WithoutPositiveNames,
               .equivalent = Joined({UnrefusingNeverFires(kWritesUnknown),
                                     StubCounterNeverFires(kNoStubGoes)})});
  return entries;
}

// The seconds and the nanoseconds of the time, or two NULLs.
void AppendTime(SqlCells &row, std::optional<absl::Time> time) {
  if (!time.has_value()) {
    row.insert(row.end(), 2, SqlCell{});
    return;
  }
  struct timespec ts = absl::ToTimespec(*time);
  row.emplace_back(int64_t{ts.tv_sec});
  row.emplace_back(int64_t{ts.tv_nsec});
}

// A copy's mode to blksize, then its four times, as the columns have them.
void AppendStat(SqlCells &row, const CachedAttr &attr) {
  row.insert(row.end(),
             {int64_t{attr.st.st_mode}, static_cast<int64_t>(attr.st.st_nlink),
              int64_t{attr.st.st_uid}, int64_t{attr.st.st_gid},
              static_cast<int64_t>(attr.st.st_rdev), int64_t{attr.st.st_size},
              int64_t{attr.st.st_blocks}, int64_t{attr.st.st_blksize}});
  std::optional<StatxTimeSet> times = attr.times;
  AppendTime(row,
             times.has_value() ? std::optional(times->atime) : std::nullopt);
  AppendTime(row,
             times.has_value() ? std::optional(times->mtime) : std::nullopt);
  AppendTime(row,
             times.has_value() ? std::optional(times->ctime) : std::nullopt);
  AppendTime(row, attr.btime);
}

// The mutants of FindOldestDirty's statement, which a mark that fails rows
// runs to recount, and whose result sets flags of the run in memory alone.
std::vector<SqlEquivalent> OldestDirtyIgnored() {
  static const absl::NoDestructor<std::vector<std::string>> kNames([] {
    constexpr std::string_view kPrefix =
        "SELECT inode, seq FROM dirty WHERE reaso: ";
    std::vector<std::string> names;
    for (std::string_view change :
         {"drop conjunct after AND (needs ...)", "= -> != after reason",
          "< -> <= after needs", "> -> >= after seq", "drop ORDER BY term seq",
          "reverse ORDER BY term seq", "selects carried for seq",
          "LIMIT one less"}) {
      names.push_back(absl::StrCat(kPrefix, change));
    }
    return names;
  }());
  std::vector<SqlEquivalent> listed;
  for (const std::string &name : *kNames) {
    listed.push_back(
        {.mutant = name,
         .reason = "the oldest row it finds sets flags of the run in memory, "
                   "which this entry does not compare (FindOldestDirty has "
                   "the statement)"});
  }
  return listed;
}

// --- The marks: the dirty rows and the holds ---------------------------------

constexpr int64_t kEio = 5;       // the errno of a failed write (EIO)
constexpr int64_t kFirstSeq = 1;  // the seq a fresh run stamps its first row
constexpr int64_t kNeedsFailed = 3;
constexpr int64_t kNeedsWritten = 2;
constexpr int64_t kNeedsChanged = 1;
constexpr int64_t kFirstMarkedId = 2;

// A row of the dirty set, as the table lists its columns: inode, reason, seq,
// carried, needs, untold.
SqlCells NewDirtyRow(int64_t id, std::string_view reason, int64_t needs,
                     int64_t untold) {
  // (No row of its inode has gone.)
  return {id,       std::string(reason), kFirstSeq, int64_t{0}, needs, untold,
          SqlCell{}};
}

// MarkAtimeRow: a row of an access time's, with the next seq, unless there is
// one: whose reason and seq stay, and whose needs rise from 0 (a new object's
// directory covers it as it was made, not a read since) to 1.
SqlOutcome MarkedAtimeDirty(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<SqlRow> row =
      RowOf(out.after, "dirty", "inode", Number(args[0]));
  if (!row.has_value()) {
    out.after.at("dirty").rows.push_back(
        NewDirtyRow(Number(args[0]), "atime", kNeedsChanged, 0));
  } else if (row->Int("needs") == 0) {
    (*row)["needs"] = kNeedsChanged;
  }
  return out;
}

// MarkUnseenStore: an unseen store's row, a write may have grown it (needs at
// least 2): a mutation's stays one, an unseen store's stays as it is; an access
// time's becomes one, keeping its seq.
SqlOutcome MarkedUnseenStore(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<SqlRow> row =
      RowOf(out.after, "dirty", "inode", Number(args[0]));
  if (!row.has_value()) {
    out.after.at("dirty").rows.push_back(
        NewDirtyRow(Number(args[0]), "store", kNeedsWritten, 0));
    return out;
  }
  if (row->Int("needs") < kNeedsWritten) {
    (*row)["needs"] = kNeedsWritten;
  }
  if (Is((*row)["reason"], "atime")) {
    (*row)["reason"] = std::string("store");
  }
  return out;
}

// The ids of a set argument, as decimal with commas.
std::vector<int64_t> IdsOf(const SqlCell &set) {
  std::vector<int64_t> ids;
  for (std::string_view id :
       absl::StrSplit(Text(set), ',', absl::SkipEmpty())) {
    int64_t value = 0;
    if (absl::SimpleAtoi(id, &value)) {
      ids.push_back(value);
    }
  }
  return ids;
}

// A row of a mutation made for each of `ids`: new, with the next seq (one for
// all) and `needs`; or the row that was there, a mutation's now, no more
// carried, needing at least `needs`.
void MutationRows(SqlDb &db, const std::vector<int64_t> &ids, int64_t needs) {
  for (int64_t id : ids) {
    std::optional<SqlRow> row = RowOf(db, "dirty", "inode", id);
    if (!row.has_value()) {
      db.at("dirty").rows.push_back(NewDirtyRow(id, "mutation", needs, 0));
      continue;
    }
    (*row)["reason"] = std::string("mutation");
    (*row)["carried"] = int64_t{0};
    (*row)["needs"] = std::max(row->Int("needs"), needs);
  }
}

// MarkDirty: each id, a mutation's row needing at least `needs`.
SqlOutcome MarkedDirty(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  MutationRows(out.after, IdsOf(args[0]), Number(args[1]));
  return out;
}

// MarkSyncFailed: the file's row, a mutation's, failed (needs 3), with the
// errno nobody has been told of; made if there is none.
SqlOutcome MarkedSyncFailed(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<SqlRow> row =
      RowOf(out.after, "dirty", "inode", Number(args[0]));
  if (!row.has_value()) {
    out.after.at("dirty").rows.push_back(
        NewDirtyRow(Number(args[0]), "mutation", kNeedsFailed, kEio));
    return out;
  }
  (*row)["reason"] = std::string("mutation");
  (*row)["needs"] = kNeedsFailed;
  (*row)["untold"] = kEio;
  return out;
}

// The mode of the inode, or none.
std::optional<int64_t> ModeOf(SqlDb &db, int64_t id) {
  for (const SqlRow &row : SqlRowsOf(db, "inodes")) {
    if (row.Int("id") == id) {
      if (const int64_t *mode = std::get_if<int64_t>(&row["mode"])) {
        return *mode;
      }
    }
  }
  return std::nullopt;
}

// MarkDirectoriesFailed: every mutation's row of a directory is failed.
SqlOutcome DirectoriesFailed(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    std::optional<int64_t> mode = ModeOf(out.after, row.Int("inode"));
    bool directory = mode.has_value() && (*mode & S_IFMT) == S_IFDIR;
    if (directory && Is(row["reason"], "mutation")) {
      row["needs"] = kNeedsFailed;
    }
  }
  return out;
}

// CountDirtyRows: how many rows the dirty set has.
SqlOutcome DirtyRowCount(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  out.rows = {
      {SqlCount(out.after, "dirty", [](const SqlRow &) { return true; })}};
  return out;
}

// IsCarried: whether the inode has a row that is carried.
SqlOutcome HasACarriedRow(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool has =
      SqlCount(out.after, "dirty", [&](const SqlRow &row) {
        return row["inode"] == args[0] && row["carried"] == SqlCell(int64_t{1});
      }) > 0;
  out.rows = {{int64_t{has}}};
  return out;
}

// HasMutationMark: whether the inode has a row that is a mutation's.
SqlOutcome HasAMutationRow(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  bool has = SqlCount(out.after, "dirty", [&](const SqlRow &row) {
               return row.Int("inode") == Number(args[0]) &&
                      Is(row["reason"], "mutation");
             }) > 0;
  out.rows = {{int64_t{has}}};
  return out;
}

// TellWriteError of a failed write nobody was told of: told once, and the
// row's untold errno is cleared.
SqlOutcome TheFailedWriteIsTold(const SqlDb &db,
                                std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  out.rows = {{kEio}};
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (row.Int("inode") == Number(args[0])) {
      row["untold"] = int64_t{0};
    }
  }
  return out;
}

// The dirty row that an inode row of another generation than `fuse_gen` left
// goes.
void DropDirtyOfAnother(SqlDb &db, int64_t id, int64_t fuse_gen) {
  SqlEraseIf(db, "dirty", [&](const SqlRow &row) {
    return row.Int("inode") == id && row["fuse_gen"] != SqlCell{} &&
           row["fuse_gen"] != SqlCell{fuse_gen};
  });
}

// StartClean, of a nodeid that this run has marked.
SqlOutcome WithoutAnothersDirtyRow(const SqlDb &db,
                                   std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  DropDirtyOfAnother(out.after, Number(args[0]), Number(args[1]));
  return out;
}

// The columns of a held inode's copy of the attributes, and an inode's.
constexpr std::array<std::string_view, 16> kCopiedColumns = {
    "mode",    "nlink",    "uid",     "gid",      "rdev",    "size",
    "blocks",  "blksize",  "atime_s", "atime_ns", "mtime_s", "mtime_ns",
    "ctime_s", "ctime_ns", "btime_s", "btime_ns"};

// A hold of the inode: a row with `copied`, `written` and no copy, or the row
// that was there with `written` changed; none for an inode with no row.
SqlCells BareHold(SqlDb &db, int64_t id, int64_t written) {
  SqlCells row(db.at("held_inodes").columns.size());
  row[0] = id;
  row[1] = int64_t{0};
  row[2] = written;
  return row;
}

SqlOutcome MarkedWrittenHold(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return out;
  }
  std::optional<SqlRow> row =
      RowOf(out.after, "held_inodes", "inode", Number(args[0]));
  if (!row.has_value()) {
    out.after.at("held_inodes")
        .rows.push_back(BareHold(out.after, Number(args[0]), 1));
  } else {
    (*row)["copied"] = int64_t{0};
    (*row)["written"] = int64_t{1};
  }
  return out;
}

// MarkHeld: an open's hold: the row with no copy, unless there is one, whose
// copy stays and whose written hold becomes an open's.
SqlOutcome MarkedOpenHold(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return out;
  }
  std::optional<SqlRow> row =
      RowOf(out.after, "held_inodes", "inode", Number(args[0]));
  if (!row.has_value()) {
    out.after.at("held_inodes")
        .rows.push_back(BareHold(out.after, Number(args[0]), 0));
  } else {
    (*row)["written"] = int64_t{0};
  }
  return out;
}

// HoldInode: the inode's row is held, with a copy of its attributes (copied if
// they are current), of the kind it was; and its attributes are unknown.
SqlOutcome HeldWithCopy(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  int64_t written = 0;
  if (std::optional<SqlRow> held =
          RowOf(out.after, "held_inodes", "inode", id)) {
    written = held->Int("written");
  }
  for (const SqlRow &inode : SqlRowsOf(out.after, "inodes")) {
    if (inode.Int("id") != id) {
      continue;
    }
    SqlEraseIf(out.after, "held_inodes",
               [&](const SqlRow &row) { return row.Int("inode") == id; });
    SqlCells copy = BareHold(out.after, id, written);
    copy[1] = inode["attrs_valid"];
    std::span<const std::string> columns = out.after.at("held_inodes").columns;
    for (std::string_view column : kCopiedColumns) {
      auto at = std::ranges::find(columns, column);
      copy[static_cast<size_t>(at - columns.begin())] = inode[column];
    }
    out.after.at("held_inodes").rows.push_back(std::move(copy));
    inode["attrs_valid"] = int64_t{0};
  }
  return out;
}

// A held row that says it has a copy has the copy's attributes.
bool HoldsHaveTheirCopies(const SqlDb &db) {
  const SqlTable &held = db.at("held_inodes");
  size_t copied = static_cast<size_t>(
      std::ranges::find(held.columns, "copied") - held.columns.begin());
  size_t mode = static_cast<size_t>(std::ranges::find(held.columns, "mode") -
                                    held.columns.begin());
  return std::ranges::all_of(held.rows, [&](const SqlCells &row) {
    return row[copied] != SqlCell(int64_t{1}) ||
           !std::holds_alternative<std::monostate>(row[mode]);
  });
}

// HeldCopy: nothing if the inode has no hold; else whether there is a copy,
// and if there is, the inode's identity and the attributes of the copy, the
// times as nanoseconds since the epoch.
SqlOutcome TheHeldCopy(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  std::optional<SqlRow> held = RowOf(out.after, "held_inodes", "inode", id);
  if (!held.has_value()) {
    return out;
  }
  out.rows = {{held->Int("copied")}};
  if (held->Int("copied") == 0) {
    return out;
  }
  for (const SqlRow &inode : SqlRowsOf(out.after, "inodes")) {
    if (inode.Int("id") == id) {
      out.rows.front().insert(
          out.rows.front().end(),
          {inode["fuse_gen"], inode["backing_ino"], inode["backing_gen"]});
    }
  }
  for (std::string_view column : kCopiedColumns) {
    out.rows.front().push_back((*held)[column]);
  }
  return out;
}

// A function of the marks that writes through one inode: `call` it.
SqlFunction CallOnInode(
    absl::AnyInvocable<absl::Status(Context &, InodeId) const> write) {
  return [call = std::move(write)](Context &ctx, std::span<const SqlCell> args)
             -> absl::StatusOr<std::vector<SqlCells>> {
    ctx.dirty.seq = 0;  // the first row of a run takes the seq 1
    RETURN_IF_ERROR(call(ctx, Number(args[0])));
    return std::vector<SqlCells>{};
  };
}

std::vector<SqlEntry> MakeMarkEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{.name = "MarkAtimeRow",
                             .group = SqlGroup::kMarks,
                             .tables = {"dirty"},
                             .statements = {kSqlMarkAtimeDirty},
                             .arguments = "i",
                             .function = CallOnInode(MarkAtimeRow),
                             .spec = MarkedAtimeDirty});
  entries.push_back(SqlEntry{
      .name = "MarkUnseenStore",
      .group = SqlGroup::kMarks,
      .tables = {"dirty"},
      .statements = {kSqlMarkUnseenStore},
      .arguments = "i",
      .function = CallOnInode(MarkUnseenStore),
      .spec = MarkedUnseenStore,
      .equivalent = {{.mutant = "INSERT INTO dirty (inode, reason, seq, n: < "
                                "-> <= after needs",
                      .reason = "a row at needs 2 is set to 2"},
                     {.mutant = "INSERT INTO dirty (inode, reason, seq, n: < "
                                "-> <= after needs #2",
                      .reason = "a row at needs 2 is set to 2, and keeps its "
                                "reason"}}});
  entries.push_back(
      SqlEntry{.name = "MarkDirty",
               .group = SqlGroup::kMarks,
               .tables = {"dirty"},
               .statements = {kSqlInsertDirty},
               .arguments = "mb",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 std::vector<int64_t> ids = IdsOf(args[0]);
                 ctx.dirty.seq = 0;
                 RETURN_IF_ERROR(MarkDirty(
                     ctx, ids, static_cast<DirtyNeeds>(Number(args[1]))));
                 return std::vector<SqlCells>{};
               },
               .spec = MarkedDirty,
               // One id with all its rows, and two ids with one row: the
               // set's two ids share a seq, and a row of one is not a row of
               // the other.
               .second = SqlScopeShape{.ids = 2, .rows_max = 1},
               .equivalent = {{.mutant = "INSERT INTO dirty (inode, reason, "
                                         "seq, n: < -> <= after needs",
                               .reason = "a row at the needs asked is set to "
                                         "them"}},
               .ids = {kFirstMarkedId}});
  entries.push_back(
      SqlEntry{.name = "MarkSyncFailed",
               .group = SqlGroup::kMarks,
               .tables = {"dirty"},
               .statements = {kSqlMarkSyncFailed},
               .arguments = "i",
               .function = CallOnInode([](Context &ctx, InodeId id) {
                 return MarkSyncFailed(ctx, id, static_cast<int>(kEio));
               }),
               .spec = MarkedSyncFailed});
  entries.push_back(SqlEntry{
      .name = "MarkDirectoriesFailed",
      .group = SqlGroup::kMarks,
      .tables = {"inodes", "dirty"},
      .statements = {kSqlMarkDirectoriesFailed, kSqlOldestDirty},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(MarkDirectoriesFailed(ctx));
        return std::vector<SqlCells>{};
      },
      .spec = DirectoriesFailed,
      .equivalent =
          Joined({Listed({"UPDATE dirty SET needs = 3 WHERE needs <: drop "
                          "conjunct after WHERE (needs ...)",
                          "UPDATE dirty SET needs = 3 WHERE needs <: < -> "
                          "<= after needs"},
                         "a row that is failed already is set to 3 again"),
                  OldestDirtyIgnored()})});
  entries.push_back(
      SqlEntry{.name = "CountDirtyRows",
               .group = SqlGroup::kMarks,
               .tables = {"dirty"},
               .statements = {kSqlCountDirty},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(int64_t count, CountDirtyRows(ctx));
                 return std::vector<SqlCells>{{count}};
               },
               .spec = DirtyRowCount});
  entries.push_back(
      SqlEntry{.name = "IsCarried",
               .group = SqlGroup::kMarks,
               .tables = {"dirty"},
               .statements = {kSqlIsCarried},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(bool has, IsCarried(ctx, Number(args[0])));
                 return std::vector<SqlCells>{{int64_t{has}}};
               },
               .spec = HasACarriedRow});
  entries.push_back(SqlEntry{
      .name = "HasMutationMark",
      .group = SqlGroup::kMarks,
      .tables = {"dirty"},
      .statements = {kSqlIsInodeMutationDirty},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool has, HasMutationMark(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{has}}};
      },
      .spec = HasAMutationRow});
  entries.push_back(
      SqlEntry{.name = "TellWriteError",
               .group = SqlGroup::kMarks,
               .tables = {"dirty"},
               .statements = {kSqlFailureTold},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 // An fsync of the file was told of a failed write, and an open
                 // made before it asks.
                 NoteWriteError(ctx, Number(args[0]), static_cast<int>(kEio));
                 uint64_t seen = 0;
                 return std::vector<SqlCells>{
                     {int64_t{TellWriteError(ctx, Number(args[0]), seen)}}};
               },
               .spec = TheFailedWriteIsTold,
               .equivalent = {{.mutant = "UPDATE dirty SET untold = 0 WHERE "
                                         "inode : drop conjunct after AND "
                                         "(untold ...)",
                               .reason = "a row with no untold errno is set "
                                         "to the 0 it has"}}});
  entries.push_back(SqlEntry{
      .name = "StartClean",
      .group = SqlGroup::kMarks,
      .tables = {"dirty"},
      .statements = {kSqlDropDirtyOfAnother},
      .arguments = "ib",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        int64_t id = Number(args[0]);
        ctx.dirty.unrecorded_failures.insert(id);
        RETURN_IF_ERROR(StartClean(ctx, AnswerMark(ctx.answers, id), id,
                                   static_cast<uint32_t>(Number(args[1]))));
        return std::vector<SqlCells>{};
      },
      .spec = WithoutAnothersDirtyRow});
  entries.push_back(SqlEntry{.name = "MarkWrittenHeld",
                             .group = SqlGroup::kMarks,
                             .tables = {"inodes", "held_inodes"},
                             .statements = {kSqlMarkWrittenHeld},
                             .arguments = "i",
                             .function = CallOnInode(MarkWrittenHeld),
                             .spec = MarkedWrittenHold,
                             .vary = {"inodes.backing_ino"}});
  entries.push_back(
      SqlEntry{.name = "MarkHeld",
               .group = SqlGroup::kMarks,
               .tables = {"inodes", "held_inodes"},
               .statements = {kSqlMarkHeld},
               .arguments = "i",
               .function = CallOnInode(
                   [](Context &ctx, InodeId id) { return MarkHeld(ctx, id); }),
               .spec = MarkedOpenHold,
               .vary = {"inodes.backing_ino"}});
  entries.push_back(SqlEntry{.name = "HoldInode",
                             .group = SqlGroup::kMarks,
                             .tables = {"inodes", "held_inodes"},
                             .statements = {kSqlHoldInode, kSqlInvalidateAttr},
                             .arguments = "i",
                             .function = CallOnInode(HoldInode),
                             .spec = HeldWithCopy,
                             .large_scope =
                                 "two tables, each with its own rows "
                                 "(inodes with all their attribute "
                                 "columns that the hold copies, and "
                                 "held_inodes), and the hold's two "
                                 "statements: the copy of each of the "
                                 "columns is told only by a row that "
                                 "has it and one that has not; 177,241 "
                                 "databases, about 40 seconds",
                             .vary = {"inodes.backing_ino"}});
  entries.push_back(SqlEntry{
      .name = "HeldCopy",
      .group = SqlGroup::kMarks,
      .tables = {"inodes", "held_inodes"},
      .statements = {kSqlHeldCopy},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::optional<CachedAttr> copy,
                         HeldCopy(ctx, Number(args[0])));
        if (!copy.has_value()) {
          return std::vector<SqlCells>{};
        }
        SqlCells row = {int64_t{copy->valid}};
        if (!copy->valid) {
          return std::vector<SqlCells>{row};
        }
        row.insert(row.end(), {int64_t{copy->fuse_gen},
                               static_cast<int64_t>(copy->backing_ino),
                               static_cast<int64_t>(copy->backing_gen)});
        AppendStat(row, *copy);
        return std::vector<SqlCells>{row};
      },
      .spec = TheHeldCopy,
      // A hold with a copy holds one: the attributes of an inode that was
      // current, which are not unknown.
      .precondition = HoldsHaveTheirCopies,
      .every_argument = true});
  return entries;
}

// --- The stubs of the refused names -----------------------------------------

// GetSubvolume: the stub row of the id that was inserted last, or NotFound.
SqlOutcome TheStubOfId(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  SqlCells last;
  for (const SqlRow &row : SqlRowsOf(out.after, "subvolumes")) {
    if (row.Int("id") != Number(args[0])) {
      continue;
    }
    last = {row["parent"], row["name"], row["id"], row["fuse_gen"]};
    for (std::string_view column : kCopiedColumns) {
      last.push_back(row[column]);
    }
  }
  if (last.empty()) {
    out.code = absl::StatusCode::kNotFound;
    return out;
  }
  out.rows = {last};
  return out;
}

constexpr int kRowsForTwoStubsOnOneInode = 3;

// ListDir stops a listing after this many entries, which no database of a
// scope has: a listing a mutant makes endless is cut short there, and its
// entries then differ from the specification.
constexpr size_t kEntriesAtMost = 8;

// The scopes of ListDir. The attributes: a directory, a name and its inode,
// the first three attribute tuples, a batch of one row.
constexpr int kRowsForAListedName = 3;
constexpr size_t kTuplesOfAListing = 3;
// The join of a stub with its name, by the name: one directory (its inode),
// two names, a refused one with its stub and another stub (the name of an
// unknown one); and the order, which a refused name before a present one
// shows (the inode, the two names and the refused one's stub, four rows).
constexpr int kRowsForTwoStubsOfADirectory = 5;
// The join by the directory: two directories (their inodes), one name, a
// refused name and its stub in one and an unknown name with a stub in the
// other.
constexpr int kRowsForTwoDirectoriesWithAStub = 6;
// Both are about joins and order, so the attributes are one tuple (and the
// none), the names present, refused or unknown, and no attribute valid.
constexpr size_t kTuplesOfAJoin = 2;

// What the scopes about joins leave out: a name that is absent, and
// attributes that are valid.
absl::btree_map<std::string_view, SqlCells> JoinValues() {
  return {{"dentries.state", {"present", "refused", "unknown"}},
          {"inodes.attrs_valid", {int64_t{0}}}};
}

// An inode that says its attributes are valid has them: a mode.
bool ValidAttributesAreThere(const SqlDb &db) {
  const SqlTable &inodes = db.at("inodes");
  size_t valid =
      static_cast<size_t>(std::ranges::find(inodes.columns, "attrs_valid") -
                          inodes.columns.begin());
  size_t mode = static_cast<size_t>(std::ranges::find(inodes.columns, "mode") -
                                    inodes.columns.begin());
  return std::ranges::all_of(inodes.rows, [&](const SqlCells &row) {
    return row[valid] != SqlCell(int64_t{1}) ||
           !std::holds_alternative<std::monostate>(row[mode]);
  });
}

// The stub of a refused name, if it has one (the rules say it does).
std::optional<SqlCell> StubOfName(SqlDb &db, const SqlRow &name) {
  for (const SqlRow &stub : SqlRowsOf(db, "subvolumes")) {
    if (stub.Int("parent") == name.Int("parent") &&
        stub["name"] == name["name"]) {
      return stub["id"];
    }
  }
  return std::nullopt;
}

// What a listing says of an inode whose attributes are valid: that they are,
// its identity and the attributes; else only that they are not.
SqlCells ListedAttributes(SqlDb &db, int64_t id) {
  for (const SqlRow &inode : SqlRowsOf(db, "inodes")) {
    if (inode.Int("id") != id || inode.Int("attrs_valid") != 1) {
      continue;
    }
    SqlCells cells = {int64_t{1}, inode["fuse_gen"], inode["backing_ino"],
                      inode["backing_gen"]};
    for (std::string_view column : kCopiedColumns) {
      cells.push_back(inode[column]);
    }
    return cells;
  }
  return {int64_t{0}};
}

// A listed name's, in the place of the attributes: that it has none, and the
// number and the type that its directory says (0 if it does not say one).
SqlCells WhatItsDirectorySays(const SqlRow &name) {
  SqlCell type = name["d_type"];
  if (type == SqlCell()) type = int64_t{0};
  return {int64_t{0}, name["d_ino"], type};
}

// ListDir: the present names of the directory after the cursor, and the
// refused ones as their stubs, in the order the dentries were made (a rowid);
// each with the cursor to resume after it, and the attributes of its inode
// when they are valid. ListEntries of kNames gives the listed ones too, with
// what the directory says of them. The size of a batch changes nothing.
SqlOutcome TheListing(const SqlDb &db, std::span<const SqlCell> args,
                      ListingOf of) {
  SqlOutcome out{.after = db};
  int64_t rowid = 0;
  for (const SqlRow &name : SqlRowsOf(out.after, "dentries")) {
    ++rowid;
    if (name.Int("parent") != Number(args[0]) || rowid <= Number(args[1])) {
      continue;
    }
    SqlCells entry = {name["name"], SqlCell{}, rowid};
    SqlCells attributes = {int64_t{0}};
    if (Is(name["state"], "refused")) {
      std::optional<SqlCell> stub = StubOfName(out.after, name);
      if (!stub.has_value()) {
        continue;
      }
      entry[1] = *stub;
    } else if (Is(name["state"], "present")) {
      entry[1] = name["inode"];
      attributes = ListedAttributes(out.after, name.Int("inode"));
    } else if (of == ListingOf::kNames && name["d_ino"] != SqlCell()) {
      entry[1] = int64_t{0};
      attributes = WhatItsDirectorySays(name);
    } else {
      continue;
    }
    entry.insert(entry.end(), attributes.begin(), attributes.end());
    out.rows.push_back(std::move(entry));
  }
  return out;
}

// --- SetRefused ---------------------------------------------------------

// The statx of a subvolume's root that SetRefused is given: its attributes
// (each its own number), three times and a birth time.
constexpr uint32_t kRootMode = 16832;  // a directory, 0700
constexpr uint32_t kRootNlink = 5;
constexpr uint32_t kRootUid = 1000;
constexpr uint32_t kRootGid = 1001;
constexpr uint32_t kRootRdevMajor = 3;
constexpr uint32_t kRootRdevMinor = 5;
constexpr int64_t kRootRdev = (int64_t{kRootRdevMajor} << 8) | kRootRdevMinor;
constexpr uint64_t kRootSize = 100;
constexpr uint64_t kRootBlocks = 7;
constexpr uint32_t kRootBlksize = 4096;
// The seconds of the times, and their nanoseconds, in the order atime, mtime,
// ctime, btime; and a nanosecond field of a second or more, no time.
constexpr std::array<int64_t, 4> kRootSeconds = {1000, 2000, 3000, 4000};
constexpr std::array<int64_t, 4> kRootNanos = {1, 2, 3, 4};
constexpr uint32_t kNoTimeNanos = 1'000'000'001;

// The three roots: with every time, with the times and no birth time, and
// with times that are none (a birth time still).
constexpr int64_t kRootWithoutBirth = 1;
constexpr int64_t kRootNoTimes = 2;

struct statx RootStatx(int64_t kind) {
  struct statx stx = {};
  stx.stx_mode = static_cast<uint16_t>(kRootMode);
  stx.stx_nlink = kRootNlink;
  stx.stx_uid = kRootUid;
  stx.stx_gid = kRootGid;
  stx.stx_rdev_major = kRootRdevMajor;
  stx.stx_rdev_minor = kRootRdevMinor;
  stx.stx_size = kRootSize;
  stx.stx_blocks = kRootBlocks;
  stx.stx_blksize = kRootBlksize;
  std::array<struct statx_timestamp *, kRootSeconds.size()> times = {
      &stx.stx_atime, &stx.stx_mtime, &stx.stx_ctime, &stx.stx_btime};
  for (size_t t = 0; t < times.size(); ++t) {
    times.at(t)->tv_sec = kRootSeconds.at(t);
    times.at(t)->tv_nsec = static_cast<uint32_t>(kRootNanos.at(t));
  }
  if (kind == kRootNoTimes) {
    stx.stx_mtime.tv_nsec = kNoTimeNanos;
  }
  if (kind != kRootWithoutBirth) {
    stx.stx_mask = STATX_BTIME;
  }
  return stx;
}

// The boundaries: two subvolumes' (the stub ids, as the database may hold one
// of them, and their generations), and a placeholder.
constexpr int64_t kBoundaryA = -3;
constexpr int64_t kBoundaryB = -5;
constexpr uint32_t kGenerationA = 7;
constexpr uint32_t kGenerationB = 9;
// The boundaries as the arguments give them.
constexpr int64_t kBoundaryOfA = 0;
constexpr int64_t kBoundaryOfB = 1;
constexpr int64_t kBoundaryOfAPlaceholder = 2;
// The argument of the root, and of the boundary; the columns of a stub's row.
constexpr size_t kRootArgument = 2;
constexpr size_t kBoundaryArgument = 3;
constexpr size_t kStubIdColumn = 2;
constexpr size_t kStubGenerationColumn = 3;
constexpr uint32_t kPlaceholderSeedFirst = 5;
constexpr uint32_t kPlaceholderSeedSecond = 8;
constexpr int kRowsForADirectoryANameAndAStub = 3;

// The generator a placeholder's generation is drawn from: one the
// specification has too, not the harness's, which every run advances.
std::mt19937_64 PlaceholderGenerator() {
  std::seed_seq seed{kPlaceholderSeedFirst, kPlaceholderSeedSecond};
  return std::mt19937_64(seed);
}

BoundaryIdentity BoundaryOf(int64_t kind) {
  if (kind == kBoundaryOfA) {
    return SubvolumeIdentity{.nodeid = static_cast<uint64_t>(kBoundaryA),
                             .generation = kGenerationA};
  }
  if (kind == kBoundaryOfB) {
    return SubvolumeIdentity{.nodeid = static_cast<uint64_t>(kBoundaryB),
                             .generation = kGenerationB};
  }
  return Placeholder{};
}

// The stub row of the name, if there is one.
SqlCells *absl_nullable StubRowOf(SqlDb &db, const SqlCell &parent,
                                  const SqlCell &name) {
  SqlTable &stubs = db.at("subvolumes");
  for (SqlCells &row : stubs.rows) {
    if (row[0] == parent && row[1] == name) {
      return &row;
    }
  }
  return nullptr;
}

// The attributes a stub takes from a root: the root's, and for a root whose
// times are none the times of the stub that was there with this id (kept), or
// the epoch.
SqlCells RootColumns(int64_t kind, const SqlCells *absl_nullable kept) {
  constexpr size_t kFirstTime = 8;  // after mode to blksize in the columns
  SqlCells columns = {int64_t{kRootMode},
                      int64_t{kRootNlink},
                      int64_t{kRootUid},
                      int64_t{kRootGid},
                      kRootRdev,
                      int64_t{kRootSize},
                      int64_t{kRootBlocks},
                      int64_t{kRootBlksize}};
  for (size_t t = 0; t < kRootSeconds.size(); ++t) {
    bool birth = t + 1 == kRootSeconds.size();
    bool given = birth ? kind != kRootWithoutBirth : kind != kRootNoTimes;
    if (given) {
      columns.emplace_back(kRootSeconds[t]);
      columns.emplace_back(kRootNanos[t]);
    } else if (!birth) {
      // The columns of the row that was there: the same place in its row.
      constexpr size_t kStubFirstTime = 4 + kFirstTime;
      size_t at = kStubFirstTime + (2 * t);
      columns.push_back(kept != nullptr ? (*kept)[at] : SqlCell{int64_t{0}});
      columns.push_back(kept != nullptr ? (*kept)[at + 1]
                                        : SqlCell{int64_t{0}});
    } else {
      columns.emplace_back();
      columns.emplace_back();
    }
  }
  return columns;
}

// SetRefused: NotFound if the directory has no row; else the name is refused,
// made or replaced in place, and its stub is the boundary's (a placeholder
// keeps the id and generation of the placeholder that was there, or takes the
// next of the counter and a generation of the generator the function is
// given); the stub's attributes are the root's. The answer is the stub's id.
SqlOutcome TheRefusal(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  SqlCell name = SqlCell(Text(args[1]));
  PutName(out.after, args[0], name, "refused", SqlCell{});
  SqlCells *absl_nullable there = StubRowOf(out.after, args[0], name);
  int64_t id = kBoundaryA;
  int64_t generation = kGenerationA;
  if (Number(args[kBoundaryArgument]) == kBoundaryOfB) {
    id = kBoundaryB;
    generation = kGenerationB;
  } else if (Number(args[kBoundaryArgument]) == kBoundaryOfAPlaceholder) {
    if (there != nullptr &&
        Number((*there)[kStubIdColumn]) >= kFirstPlaceholderStub) {
      id = Number((*there)[kStubIdColumn]);
      generation = Number((*there)[kStubGenerationColumn]);
    } else {
      SqlRow state = SqlRowsOf(out.after, "cache_state").front();
      id = state["last_placeholder_id"] == SqlCell{}
               ? kFirstPlaceholderStub
               : state.Int("last_placeholder_id") + 1;
      state["last_placeholder_id"] = id;
      std::mt19937_64 gen = PlaceholderGenerator();
      generation = absl::Uniform(absl::IntervalClosedClosed, gen, uint32_t{1},
                                 std::numeric_limits<uint32_t>::max());
    }
  }
  bool kept = there != nullptr && Number((*there)[kStubIdColumn]) == id;
  SqlCells columns =
      RootColumns(Number(args[kRootArgument]), kept ? there : nullptr);
  constexpr size_t kIdentityColumns = 4;
  if (there != nullptr) {
    (*there)[kStubIdColumn] = id;
    (*there)[kStubGenerationColumn] = generation;
    std::ranges::copy(columns, there->begin() + kIdentityColumns);
  } else {
    SqlCells row = {args[0], name, id, generation};
    row.insert(row.end(), columns.begin(), columns.end());
    out.after.at("subvolumes").rows.push_back(std::move(row));
  }
  out.rows = {{id}};
  return out;
}

// The columns of the stub that is found, which SetRefused reads for its id
// and its times only: a select of another column for one of the rest, or of
// the birth time's, changes nothing it uses.
std::vector<SqlEquivalent> UnusedColumnsOfTheFoundStub() {
  static const absl::NoDestructor<std::vector<std::string>> kNames([] {
    constexpr std::string_view kPrefix =
        "SELECT parent, name, id, fuse_gen, mode,: selects ";
    std::vector<std::string> names;
    for (std::string_view change :
         {"mode for nlink", "uid for nlink", "nlink for uid", "gid for uid",
          "uid for gid", "rdev for gid", "gid for rdev", "size for rdev",
          "rdev for size", "blocks for size", "size for blocks",
          "blksize for blocks", "blocks for blksize", "atime_s for blksize",
          "ctime_ns for btime_s", "btime_ns for btime_s"}) {
      names.push_back(absl::StrCat(kPrefix, change));
    }
    return names;
  }());
  std::vector<SqlEquivalent> listed;
  for (const std::string &name : *kNames) {
    listed.push_back({.mutant = name,
                      .reason = "the row found is read for its id and its "
                                "times; the other columns are read and "
                                "dropped"});
  }
  return listed;
}

std::vector<SqlEntry> MakeStubEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "GetSubvolume",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "subvolumes"},
      .statements = {kSqlGetSubvolume},
      .arguments = "u",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx, Number(args[0]));
        if (!stub.ok()) {
          return stub.status();
        }
        SqlCells row = {stub->parent, stub->name, stub->id,
                        int64_t{stub->attr.fuse_gen}};
        AppendStat(row, stub->attr);
        return std::vector<SqlCells>{row};
      },
      .spec = TheStubOfId,
      // Two stubs and the inode they hang on: the least that has one nodeid
      // held by two names.
      .rows_max = kRowsForTwoStubsOnOneInode,
      // Two names may hold one nodeid (a subvolume moved behind dcfs's
      // back): the stub the answer is of is the one inserted last.
      .values = {{"subvolumes.id", {kSqlStubKey, kSqlSharedStub}}}});
  for (ListingOf of : {ListingOf::kNames, ListingOf::kObjects}) {
    bool names = of == ListingOf::kNames;
    entries.push_back(SqlEntry{
        .name = names ? "ListEntries (names)" : "ListDir",
        .group = SqlGroup::kNames,
        .tables = {"inodes", "dentries", "subvolumes"},
        .statements =
            names ? std::vector<std::string_view>{kSqlListDir, kSqlListedRows}
                  : std::vector<std::string_view>{kSqlListDir},
        // The directory, the cursor, and the rows of a batch (the answer is
        // the same for each).
        .arguments = "ibl",
        .function = [of](Context &ctx, std::span<const SqlCell> args)
            -> absl::StatusOr<std::vector<SqlCells>> {
          std::vector<SqlCells> listed;
          RETURN_IF_ERROR(ListEntries(
              ctx, Number(args[0]), Number(args[1]), of,
              [&](std::string_view name, InodeId child, int64_t next_cursor,
                  const CachedAttr *absl_nullable attr,
                  const ListedAs *absl_nullable as) -> absl::StatusOr<bool> {
                SqlCells entry = {std::string(name), child, next_cursor,
                                  int64_t{attr != nullptr}};
                if (attr != nullptr) {
                  entry.insert(entry.end(),
                               {int64_t{attr->fuse_gen},
                                static_cast<int64_t>(attr->backing_ino),
                                static_cast<int64_t>(attr->backing_gen)});
                  AppendStat(entry, *attr);
                }
                if (as != nullptr) {
                  entry.insert(entry.end(), {static_cast<int64_t>(as->ino),
                                             int64_t{as->type}});
                }
                listed.push_back(std::move(entry));
                return listed.size() < kEntriesAtMost;
              },
              Number(args[2])));
          return listed;
        },
        .spec =
            [of](const SqlDb &db, std::span<const SqlCell> args) {
              return TheListing(db, args, of);
            },
        .rows_max = kRowsForAListedName,
        // (ListDir's own entry is for the attributes.)
        .attribute_tuples = names ? kTuplesOfAJoin : kTuplesOfAListing,
        .limits = {1},
        .second = SqlScopeShape{.ids = 1,
                                .rows_max = kRowsForTwoStubsOfADirectory,
                                .attribute_tuples = kTuplesOfAJoin,
                                .values = JoinValues()},
        .more_scopes = {SqlScopeShape{
            .ids = 2,
            .rows_max = kRowsForTwoDirectoriesWithAStub,
            .attribute_tuples = kTuplesOfAJoin,
            .names = 1,
            .values = JoinValues()}},
        .equivalent =
            names
                ? std::vector<
                      SqlEquivalent>{{.mutant = "SELECT rowid, name, d_ino, "
                                                "d_type FROM d: "
                                                "drop ORDER BY term rowid",
                                      .reason = kInRowOrder},
                                     {.mutant = "SELECT d.rowid, d.name, "
                                                "d.inode, i.attrs: "
                                                "selects btime_ns for btime_s",
                                      .reason =
                                          "ListDir's own entry, which has more "
                                          "attributes, tells the two"}}
                : std::vector<SqlEquivalent>{},
        .precondition = ValidAttributesAreThere});
  }
  entries.push_back(SqlEntry{
      .name = "SetRefused",
      .group = SqlGroup::kNames,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state"},
      .statements = {kSqlRequireInode, kSqlPutDentry, kSqlFindSubvolume,
                     kSqlPutSubvolume, kSqlGetLastPlaceholderId,
                     kSqlSetLastPlaceholderId},
      // The directory, the name, the root (one of three) and the boundary (a
      // subvolume or another, or a placeholder). The counter of the
      // placeholders is NULL in every database (cache_state is one fixed
      // row), so "the next of the counter" is tested here only from none:
      // a counter that has run, two placeholders of one cache with
      // consecutive ids, is MetadataCacheTest.EachPlaceholderHasANodeidOfItsOwn
      // (dcfs/metadata_cache_test.cc).
      .arguments = "inbb",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        // A root whose times are none is logged each time: not a line for
        // each of the runs.
        absl::ScopedStderrThreshold quiet(absl::LogSeverityAtLeast::kError);
        std::mt19937_64 gen = PlaceholderGenerator();
        absl::BitGenRef harness = ctx.rng;
        ctx.rng = gen;
        absl::Cleanup restore = [&] { ctx.rng = harness; };
        ASSIGN_OR_RETURN(InodeId id,
                         SetRefused(ctx, Number(args[0]), Text(args[1]),
                                    RootStatx(Number(args[2])),
                                    BoundaryOf(Number(args[3]))));
        return std::vector<SqlCells>{{id}};
      },
      .spec = TheRefusal,
      // A directory, a name and a stub: three rows; the attributes of the
      // stub's row are the root's or one tuple's.
      .rows_max = kRowsForADirectoryANameAndAStub,
      .attribute_tuples = kTuplesOfAJoin,
      .values = {{"subvolumes.id", {kSqlStubKey, kBoundaryA}}},
      .equivalent = Joined(
          {Listed({"INSERT INTO dentries (parent, name, stat: inode -> parent"},
                  kInodeIsNull),
           UnrefusingNeverFires(
               "the trigger wants a name going to present or absent; this "
               "writes refused"),
           StubCounterNeverFires(
               "the stub is written in place, none is deleted, so the "
               "counter is not touched"),
           Listed({"SELECT last_placeholder_id FROM cache_st: drop conjunct "
                   "after WHERE (id ...)",
                   "UPDATE cache_state SET last_placeholder_: drop conjunct "
                   "after WHERE (id ...)"},
                  "cache_state has the one row, whose id is 1"),
           UnusedColumnsOfTheFoundStub()})});
  return entries;
}

// --- The rows of an inode ----------------------------------------------

// SetSymlink: NotFound if the inode has no row; else its target is the one
// given, in the row it has or in a new one.
SqlOutcome SymlinkSet(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, Number(args[0]))) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "symlinks")) {
    if (row.Int("inode") == Number(args[0])) {
      row["target"] = args[1];
      return out;
    }
  }
  out.after.at("symlinks").rows.push_back({args[0], args[1]});
  return out;
}

// The marker of a dropped stamp, DropAtimeStamp's atime_s.
constexpr int64_t kDropMarker = std::numeric_limits<int64_t>::min();
// The indexes in SqlAttributeTuples() of a directory's tuple, a file's and a
// symlink's.
constexpr std::array<size_t, 3> kStampedKinds = {1, 2, 4};

constexpr size_t kDirectoryTuple = 1;
constexpr std::array<std::string_view, 8> kTimeColumns = {
    "atime_s", "atime_ns", "mtime_s", "mtime_ns",
    "ctime_s", "ctime_ns", "btime_s", "btime_ns"};

// The tuples of the rows the atime-only statements are about: those that
// hold the marker, a directory's, a file's and a symlink's, as a drop leaves
// them (the stamp the marker, the nanoseconds 0); and a directory's that
// holds no times (a statx whose times were not times: BindAttrs).
std::vector<SqlTuple> StampedTuples() {
  std::vector<SqlTuple> tuples;
  SqlTuple timeless = SqlAttributeTuples().at(kDirectoryTuple);
  for (std::string_view column : kTimeColumns) {
    timeless[column] = SqlCell{};
  }
  tuples.push_back(std::move(timeless));
  for (size_t kind : kStampedKinds) {
    SqlTuple tuple = SqlAttributeTuples().at(kind);
    tuple["atime_s"] = kDropMarker;
    tuple["atime_ns"] = int64_t{0};
    tuples.push_back(std::move(tuple));
  }
  return tuples;
}

// Whether the row is a directory's or a symlink's whose attributes are
// unknown and whose mode is known (the rows of the atime-only statements).
bool IsUnknownDirOrLink(const SqlRow &row, int64_t id) {
  if (row.Int("id") != id || row.Int("attrs_valid") != 0 ||
      std::holds_alternative<std::monostate>(row["mode"])) {
    return false;
  }
  int64_t type = row.Int("mode") & S_IFMT;
  return type == S_IFDIR || type == S_IFLNK;
}

// DropAtimeStamp: a row of a directory or symlink whose attributes are
// unknown, and that has an atime, has the marker for it and no nanoseconds;
// any other row, and a missing one, stay.
SqlOutcome AtimeDropped(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (IsUnknownDirOrLink(row, Number(args[0])) &&
        !std::holds_alternative<std::monostate>(row["atime_s"])) {
      row["atime_s"] = kDropMarker;
      row["atime_ns"] = int64_t{0};
    }
  }
  return out;
}

// RestoreAtimeStamp: a row of such a kind that holds the marker takes the
// stamp; any other stays.
SqlOutcome AtimeRestored(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (IsUnknownDirOrLink(row, Number(args[0])) &&
        !std::holds_alternative<std::monostate>(row["atime_s"]) &&
        row.Int("atime_s") == kDropMarker) {
      row["atime_s"] = args[1];
      row["atime_ns"] = args[2];
    }
  }
  return out;
}

// --- TouchAtime ---

constexpr int64_t kDaySeconds = 86'400;
constexpr int64_t kFineDays = 5;
// What ctx.fine_now says: a time that no row and no `now` has.
constexpr int64_t kFineSeconds = (kFineDays * kDaySeconds) + 7;
constexpr int64_t kFineNanoseconds = 9;
// The policies, as the bound argument takes them (AtimePolicy's order).
constexpr int64_t kStrictPolicy = 1;
constexpr int64_t kNeverPolicy = 2;
// The arguments of TouchAtime's entry: id, policy, the days of `now`, and its
// nanoseconds.
constexpr size_t kPolicyArgument = 1;
constexpr size_t kNowDaysArgument = 2;
constexpr size_t kNowNanosecondsArgument = 3;

struct TimePair {
  constexpr TimePair(int64_t s, int64_t ns) : seconds(s), nanoseconds(ns) {}
  int64_t seconds;
  int64_t nanoseconds;
  bool operator==(const TimePair &) const = default;
};

bool NotAfter(const TimePair &a, const TimePair &b) {
  return a.seconds < b.seconds ||
         (a.seconds == b.seconds && a.nanoseconds <= b.nanoseconds);
}

// A directory's tuple with the times given, which the global tuples all have
// with the atime before the mtime and the ctime.
struct Times {
  TimePair atime;
  TimePair mtime;
  TimePair ctime;
};

// The times that tell a due access time from one that is not, and which of
// the two others it is after: the atime after both (not due, a day or more
// before the later `now`), before the ctime only, before the mtime only, and
// the atime and ctime a nanosecond apart, and the atime after the mtime or
// the ctime by their nanoseconds alone (a nanosecond column read for a
// seconds column tells).
constexpr std::array<Times, 6> kTouchedTimes = {
    Times{.atime = {kDaySeconds, 1}, .mtime = {100, 2}, .ctime = {100, 3}},
    Times{.atime = {200, 0}, .mtime = {100, 0}, .ctime = {300, 0}},
    Times{.atime = {200, 0}, .mtime = {300, 0}, .ctime = {100, 0}},
    Times{.atime = {200, 4}, .mtime = {100, 0}, .ctime = {200, 5}},
    Times{.atime = {200, 4}, .mtime = {200, 1}, .ctime = {150, 0}},
    Times{.atime = {200, 4}, .mtime = {100, 0}, .ctime = {200, 1}}};

std::vector<SqlTuple> TouchedTuples() {
  std::vector<SqlTuple> tuples;
  for (const Times &times : kTouchedTimes) {
    SqlTuple tuple = SqlAttributeTuples().at(kDirectoryTuple);
    tuple["atime_s"] = times.atime.seconds;
    tuple["atime_ns"] = times.atime.nanoseconds;
    tuple["mtime_s"] = times.mtime.seconds;
    tuple["mtime_ns"] = times.mtime.nanoseconds;
    tuple["ctime_s"] = times.ctime.seconds;
    tuple["ctime_ns"] = times.ctime.nanoseconds;
    tuples.push_back(std::move(tuple));
  }
  return tuples;
}

// A row whose attributes are current has its times.
bool CurrentRowsHaveTimes(const SqlDb &db) {
  const SqlTable &inodes = db.at("inodes");
  auto at = [&](std::string_view column) {
    return static_cast<size_t>(std::ranges::find(inodes.columns, column) -
                               inodes.columns.begin());
  };
  size_t valid = at("attrs_valid");
  return std::ranges::all_of(inodes.rows, [&](const SqlCells &row) {
    return row[valid] != SqlCell(int64_t{1}) ||
           std::ranges::none_of(kTimeColumns, [&](std::string_view column) {
             return column != "btime_s" && column != "btime_ns" &&
                    std::holds_alternative<std::monostate>(row[at(column)]);
           });
  });
}

// TouchAtime (metadata_cache.h): NotFound if there is no row; kNotDue under
// noatime; kUnknownAttrs for a row whose attributes are not current; else the
// stamp is `now` (the fine clock's if the ctime is after it), and the atime is
// set to it, and kMoved, if it is due (strictatime; or an atime not after the
// mtime or the ctime) or a day old or more, and not the stamp already.
SqlOutcome AtimeTouched(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  TimePair now{Number(args[kNowDaysArgument]) * kDaySeconds,
               Number(args[kNowNanosecondsArgument])};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != Number(args[0])) {
      continue;
    }
    if (Number(args[kPolicyArgument]) == kNeverPolicy) {
      out.rows = {{int64_t{0}}};
      return out;
    }
    if (row.Int("attrs_valid") != 1) {
      out.rows = {{int64_t{2}}};
      return out;
    }
    TimePair atime{row.Int("atime_s"), row.Int("atime_ns")};
    TimePair mtime{row.Int("mtime_s"), row.Int("mtime_ns")};
    TimePair ctime{row.Int("ctime_s"), row.Int("ctime_ns")};
    TimePair stamp =
        NotAfter(ctime, now) ? now : TimePair{kFineSeconds, kFineNanoseconds};
    bool due = Number(args[kPolicyArgument]) == kStrictPolicy ||
               NotAfter(atime, mtime) || NotAfter(atime, ctime);
    bool old = stamp.seconds - atime.seconds >= kDaySeconds;
    if ((!due && !old) || atime == stamp) {
      out.rows = {{int64_t{0}}};
      return out;
    }
    row["atime_s"] = stamp.seconds;
    row["atime_ns"] = stamp.nanoseconds;
    out.rows = {{int64_t{1}}};
    return out;
  }
  return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
}

// TouchAtime at the policy and the time the arguments give, with the fine
// clock a fixed one for the run.
absl::StatusOr<std::vector<SqlCells>> RunTouchAtime(
    Context &ctx, std::span<const SqlCell> args) {
  AssertMayWaitForDisk();
  AtimePolicy policy = ctx.atime;
  absl::AnyInvocable<ClockReading() const> fine = std::move(ctx.fine_now);
  absl::Cleanup restore = [&] {
    ctx.atime = policy;
    ctx.fine_now = std::move(fine);
  };
  ctx.atime = static_cast<AtimePolicy>(Number(args[kPolicyArgument]));
  ctx.fine_now = [] {
    return ClockReading(absl::FromUnixSeconds(kFineSeconds) +
                        absl::Nanoseconds(kFineNanoseconds));
  };
  struct timespec now{.tv_sec = Number(args[kNowDaysArgument]) * kDaySeconds,
                      .tv_nsec = Number(args[kNowNanosecondsArgument])};
  ASSIGN_OR_RETURN(
      AtimeTouch touch,
      TouchAtime(ctx, Number(args[0]), now,
                 DiskRef<absl::StatusOr<bool>()>([] { return true; })));
  return std::vector<SqlCells>{{static_cast<int64_t>(touch)}};
}

// CachedReadlink: NotFound if there is no target; else the target, and the
// seconds of the atime it keeps for TouchAtime, if the attributes are current
// and the atime is after the mtime and the ctime.
SqlOutcome TargetRead(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.code = absl::StatusCode::kNotFound, .after = db};
  for (const SqlRow &link : SqlRowsOf(out.after, "symlinks")) {
    if (link.Int("inode") != Number(args[0])) continue;
    out.code = absl::StatusCode::kOk;
    out.rows = {{link["target"], std::monostate{}}};
  }
  if (out.rows.empty()) return out;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != Number(args[0]) || row.Int("attrs_valid") != 1) {
      continue;
    }
    TimePair atime{row.Int("atime_s"), row.Int("atime_ns")};
    TimePair mtime{row.Int("mtime_s"), row.Int("mtime_ns")};
    TimePair ctime{row.Int("ctime_s"), row.Int("ctime_ns")};
    if (!NotAfter(atime, mtime) && !NotAfter(atime, ctime)) {
      out.rows[0][1] = atime.seconds;
    }
  }
  return out;
}

absl::StatusOr<std::vector<SqlCells>> RunCachedReadlink(
    Context &ctx, std::span<const SqlCell> args) {
  // Of another count of changes than any: what is found after it is its own.
  ctx.atimes_not_due.Keep({.id = Number(args[0]), .changes = -1}, 0);
  ASSIGN_OR_RETURN(std::string target, CachedReadlink(ctx, Number(args[0])));
  SqlCells row = {std::move(target), std::monostate{}};
  std::optional<int64_t> atime = ctx.atimes_not_due.Find(
      {.id = Number(args[0]), .changes = ctx.db.TotalChanges()});
  if (atime.has_value()) row[1] = *atime;
  return std::vector<SqlCells>{std::move(row)};
}

// --- UpdateAttr ---

// The row's times are the same in every tuple the entry has, and a statx's are
// near them, so that each comparison of the stamp has rows on both sides.
constexpr int64_t kRowAtimeSeconds = 10;
constexpr int64_t kRowAtimeNanoseconds = 1;
// The arguments: id, the type of the statx's mode, the seconds of its atime
// (one less than the row's, the same, one more), its nanoseconds, its birth
// time (not reported, reported, the epoch), and whether its atime is no time.
constexpr size_t kTypeArgument = 1;
constexpr size_t kSecondsArgument = 2;
constexpr size_t kNanosecondsArgument = 3;
constexpr size_t kBirthArgument = 4;
constexpr size_t kNoTimeArgument = 5;
constexpr int64_t kBirthEpoch = 2;
constexpr int64_t kNoTimeSelected = 2;
// The statx's fields that no argument chooses, each unlike any row's.
constexpr int64_t kNewNlink = 61;
constexpr int64_t kNewUid = 62;
constexpr int64_t kNewGid = 63;
constexpr int64_t kNewRdevMajor = 5;
constexpr int64_t kNewRdevMinor = 6;
constexpr int64_t kNewRdev = (kNewRdevMajor << 8) | kNewRdevMinor;
constexpr int64_t kNewSize = 66;
constexpr int64_t kNewBlocks = 67;
constexpr int64_t kNewBlksize = 68;
constexpr TimePair kNewMtime{71, 72};
constexpr TimePair kNewCtime{73, 74};
constexpr TimePair kNewBtime{22, 23};
// The birth time the rows hold that is known (and no reply's).
constexpr TimePair kOldBtime{81, 82};
// The modes of the three types, and the type of a mode.
constexpr std::array<int64_t, 3> kNewModes = {040700, 0100600, 0120700};
constexpr std::array<int64_t, 3> kRowModes = {040755, 0100644, 0120777};

// The rows an UpdateAttr finds: each type of mode, with its birth time
// unknown or known, and a directory with no times (a reply whose times were
// not times left it so).
std::vector<SqlTuple> AttrTuples() {
  std::vector<SqlTuple> tuples;
  auto add = [&](int64_t mode, bool btime, bool times) {
    SqlTuple tuple = SqlAttributeTuples().at(kDirectoryTuple);
    tuple["mode"] = mode;
    tuple["atime_s"] = kRowAtimeSeconds;
    tuple["atime_ns"] = kRowAtimeNanoseconds;
    tuple["btime_s"] = btime ? SqlCell{kOldBtime.seconds} : SqlCell{};
    tuple["btime_ns"] = btime ? SqlCell{kOldBtime.nanoseconds} : SqlCell{};
    if (!times) {
      for (std::string_view column : kTimeColumns) {
        tuple[column] = SqlCell{};
      }
    }
    tuples.push_back(std::move(tuple));
  };
  add(kRowModes.at(0), false, true);
  add(kRowModes.at(0), true, true);
  add(kRowModes.at(0), true, false);
  add(kRowModes.at(1), true, true);
  add(kRowModes.at(2), true, true);
  return tuples;
}

struct statx_timestamp StatxStamp(const TimePair &time) {
  return statx_timestamp{.tv_sec = time.seconds,
                         .tv_nsec = static_cast<uint32_t>(time.nanoseconds),
                         .__reserved = 0};
}

// What a reply is: the type of its mode, the seconds and nanoseconds of its
// atime (as the arguments count them), its birth time (0 not reported, 1 the
// reported kNewBtime, 2 the epoch) and whether its atime is no time (2).
struct ReplyShape {
  int64_t type = 0;
  int64_t seconds = 0;
  int64_t nanoseconds = 0;
  int64_t birth = 0;
  int64_t no_time = 0;
};

ReplyShape ShapeOfArguments(std::span<const SqlCell> args) {
  return ReplyShape{.type = Number(args[kTypeArgument]),
                    .seconds = Number(args[kSecondsArgument]),
                    .nanoseconds = Number(args[kNanosecondsArgument]),
                    .birth = Number(args[kBirthArgument]),
                    .no_time = Number(args[kNoTimeArgument])};
}

// The statx the shape describes, for the backing inode number `ino`.
struct statx AttrStatx(const ReplyShape &shape, uint64_t ino) {
  struct statx stx = {};
  stx.stx_ino = ino;
  stx.stx_mode =
      static_cast<uint16_t>(kNewModes.at(static_cast<size_t>(shape.type)));
  stx.stx_nlink = kNewNlink;
  stx.stx_uid = kNewUid;
  stx.stx_gid = kNewGid;
  stx.stx_rdev_major = kNewRdevMajor;
  stx.stx_rdev_minor = kNewRdevMinor;
  stx.stx_size = kNewSize;
  stx.stx_blocks = kNewBlocks;
  stx.stx_blksize = kNewBlksize;
  stx.stx_atime.tv_sec = kRowAtimeSeconds - 1 + shape.seconds;
  stx.stx_atime.tv_nsec = shape.no_time == kNoTimeSelected
                              ? kNoTimeNanos
                              : static_cast<uint32_t>(shape.nanoseconds);
  stx.stx_mtime = StatxStamp(kNewMtime);
  stx.stx_ctime = StatxStamp(kNewCtime);
  if (shape.birth != 0) {
    stx.stx_mask = STATX_BTIME;
    bool epoch = shape.birth == kBirthEpoch;
    stx.stx_btime = StatxStamp(epoch ? TimePair{0, 0} : kNewBtime);
  }
  return stx;
}

bool IsStampType(int64_t mode) {
  int64_t type = mode & S_IFMT;
  return type == S_IFDIR || type == S_IFLNK;
}

// Whether the row's access time is kept over the reply's: a directory's or
// symlink's, of the type the reply's mode has, and after the reply's, if the
// object is known to be outside every mountpoint name (it has a link count).
bool StampKept(const SqlRow &row, int64_t mode, const TimePair &reply) {
  if (std::holds_alternative<std::monostate>(row["mode"]) ||
      std::holds_alternative<std::monostate>(row["nlink"]) ||
      std::holds_alternative<std::monostate>(row["atime_s"])) {
    return false;
  }
  int64_t held = row.Int("mode");
  return IsStampType(held) && (held & S_IFMT) == (mode & S_IFMT) &&
         !NotAfter(TimePair{row.Int("atime_s"), row.Int("atime_ns")}, reply);
}

// The row records a reply whose times are times: its attributes, current,
// but the atime of a directory or symlink that is later (the birth time only
// if the reply reports one).
void RecordReply(const SqlRow &row, const struct statx &stx) {
  TimePair reply{stx.stx_atime.tv_sec, stx.stx_atime.tv_nsec};
  bool keep = StampKept(row, stx.stx_mode, reply);
  row["attrs_valid"] = int64_t{1};
  row["mode"] = int64_t{stx.stx_mode};
  row["nlink"] = kNewNlink;
  row["uid"] = kNewUid;
  row["gid"] = kNewGid;
  row["rdev"] = kNewRdev;
  row["size"] = kNewSize;
  row["blocks"] = kNewBlocks;
  row["blksize"] = kNewBlksize;
  if (!keep) {
    row["atime_s"] = reply.seconds;
    row["atime_ns"] = reply.nanoseconds;
  }
  row["mtime_s"] = kNewMtime.seconds;
  row["mtime_ns"] = kNewMtime.nanoseconds;
  row["ctime_s"] = kNewCtime.seconds;
  row["ctime_ns"] = kNewCtime.nanoseconds;
  if ((stx.stx_mask & STATX_BTIME) != 0) {
    row["btime_s"] = int64_t{stx.stx_btime.tv_sec};
    row["btime_ns"] = int64_t{stx.stx_btime.tv_nsec};
  }
}

// UpdateAttr (metadata_cache.h): NotFound if there is no row; for a reply
// whose times are no times, the row's attributes unknown and nothing else;
// else the row records the reply.
SqlOutcome AttrUpdated(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  struct statx stx = AttrStatx(ShapeOfArguments(args), 0);
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != Number(args[0])) {
      continue;
    }
    if (stx.stx_atime.tv_nsec == kNoTimeNanos) {
      row["attrs_valid"] = int64_t{0};
    } else {
      RecordReply(row, stx);
    }
    return out;
  }
  return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
}

// --- UpsertInode ---

// Its four arguments: the backing inode number, a variant (the digits of
// the number in base three say, from the least, the probe's generation, its
// handle, its birth time, the type of the reply's mode, its atime's seconds
// and nanoseconds, and whether its atime is no time, ReplyShape's), whether
// a removed record holds the number kSqlSharedNumber, and whether the fill
// may not fill the row (UpsertInode's `snapshot`). UpsertRoot takes the
// first two.
constexpr size_t kInoArgument = 0;
constexpr size_t kVariantArgument = 1;
constexpr size_t kRemovedArgument = 2;
constexpr size_t kOverlappedArgument = 3;
constexpr int64_t kBase = 3;
constexpr int kGenerationPlace = 0;
constexpr int kHandlePlace = 1;
constexpr int kBirthPlace = 2;
constexpr int kTypePlace = 3;
constexpr int kSecondsPlace = 4;
constexpr int kNanosecondsPlace = 5;
constexpr int kNoTimePlace = 6;

int64_t DigitOf(int64_t variant, int place) {
  for (int p = 0; p < place; ++p) {
    variant /= kBase;
  }
  return variant % kBase;
}

// The value of a digit at a place: what a variant adds to its number.
constexpr int64_t ValueOf(int64_t digit, int place) {
  int64_t value = digit;
  for (int p = 0; p < place; ++p) {
    value *= kBase;
  }
  return value;
}

// The ids of the scopes' rows, and their generations (a row's own id plus
// kSqlDerivedOffset): the probe's is unknown, the first row's, the second's.
constexpr int64_t kFirstRowId = 2;
constexpr int64_t kSecondRowId = 3;
constexpr std::array<int64_t, 3> kProbeGenerations = {
    0, kFirstRowId + kSqlDerivedOffset, kSecondRowId + kSqlDerivedOffset};

// The nodeid and the FUSE generation the removed record answers for. No row
// has the nodeid (NoRowOfTheRemoved).
constexpr int64_t kRemovedId = 5;
constexpr uint32_t kRemovedFuseGen = 77;

struct ProbeHandle {
  int type;
  std::string_view bytes;
};
// The probe's handles, and the rows': the same, one of another length, one
// of another type.
constexpr std::array<ProbeHandle, 3> kProbeHandles = {
    ProbeHandle{.type = 2, .bytes = "AB"},
    ProbeHandle{.type = 2, .bytes = "ABC"},
    ProbeHandle{.type = 1, .bytes = "AB"}};

// The reply the variant's digits say; the birth time is the identity's.
ReplyShape ReplyOf(int64_t variant) {
  return ReplyShape{.type = DigitOf(variant, kTypePlace),
                    .seconds = DigitOf(variant, kSecondsPlace),
                    .nanoseconds = DigitOf(variant, kNanosecondsPlace),
                    .birth = DigitOf(variant, kBirthPlace),
                    .no_time = DigitOf(variant, kNoTimePlace)};
}

FileHandle HandleOf(int64_t variant) {
  const ProbeHandle &probe =
      kProbeHandles.at(static_cast<size_t>(DigitOf(variant, kHandlePlace)));
  return FileHandle{.handle_type = probe.type,
                    .bytes = {probe.bytes.begin(), probe.bytes.end()}};
}

int64_t GenerationOf(int64_t variant) {
  return kProbeGenerations.at(
      static_cast<size_t>(DigitOf(variant, kGenerationPlace)));
}

absl::StatusOr<std::vector<SqlCells>> RunUpsertInode(
    Context &ctx, std::span<const SqlCell> args) {
  int64_t variant = Number(args[kVariantArgument]);
  struct statx stx = AttrStatx(
      ReplyOf(variant), static_cast<uint64_t>(Number(args[kInoArgument])));
  // The generator the new row's fuse_gen is drawn from: one the specification
  // has too.
  std::mt19937_64 gen = PlaceholderGenerator();
  absl::BitGenRef harness = ctx.rng;
  ctx.rng = gen;
  RemovedIdentities removed;
  if (Number(args[kRemovedArgument]) != 0) {
    removed.Add(static_cast<uint64_t>(kSqlSharedNumber),
                {.id = kRemovedId, .fuse_gen = kRemovedFuseGen});
    ctx.removed = &removed;
  }
  CacheFill fill = BeginFill(ctx);
  uint64_t floor = ctx.fills.floor;
  if (Number(args[kOverlappedArgument]) != 0) {
    ctx.fills.floor = fill.seq + 1;  // as after a prune: every older fill
  }
  absl::Cleanup restore = [&] {
    ctx.rng = harness;
    ctx.removed = nullptr;
    ctx.fills.floor = floor;
  };
  ctx.dirty.seq = 0;  // the first row of a run takes the seq 1
  ASSIGN_OR_RETURN(UpsertResult result,
                   UpsertInode(ctx, fill, HandleOf(variant), stx,
                               static_cast<uint64_t>(GenerationOf(variant)),
                               StatOnDisk::kNotKnownToDiffer));
  return std::vector<SqlCells>{{result.id, int64_t{result.fuse_gen},
                                int64_t{result.created},
                                int64_t{removed.Reinstated(kRemovedId)}}};
}

// Whether the row's handle is the probe's, or it has none to tell by.
bool HandleAgrees(const SqlRow &row, const FileHandle &probe) {
  if (std::holds_alternative<std::monostate>(row["handle"])) {
    return true;
  }
  return row.Int("handle_type") == probe.handle_type &&
         std::get<std::string>(row["handle"]) ==
             std::string(probe.bytes.begin(), probe.bytes.end());
}

// The birth times agree (BtimesAgree): either is unknown, or they are equal.
bool BirthsAgree(const SqlRow &row, const struct statx &stx) {
  if (std::holds_alternative<std::monostate>(row["btime_s"]) ||
      (stx.stx_mask & STATX_BTIME) == 0) {
    return true;
  }
  return row.Int("btime_s") == stx.stx_btime.tv_sec &&
         row.Int("btime_ns") == stx.stx_btime.tv_nsec;
}

// The row a new object gets: the identity, the handle, and the attributes of
// the reply, which are unknown if its times are no times (its times are then
// NULL, and its birth time is as reported).
SqlCells NewInodeRow(const SqlDb &db, int64_t id, uint64_t fuse_gen,
                     const FileHandle &handle, const struct statx &stx,
                     int64_t generation) {
  const SqlTable &inodes = db.at("inodes");
  SqlCells cells(inodes.columns.size());
  SqlRow row("inodes", inodes.columns, cells);
  row["id"] = id;
  row["backing_ino"] = static_cast<int64_t>(stx.stx_ino);
  row["backing_gen"] = generation;
  row["fuse_gen"] = static_cast<int64_t>(fuse_gen);
  row["handle_type"] = int64_t{handle.handle_type};
  row["handle"] = std::string(handle.bytes.begin(), handle.bytes.end());
  // The columns' defaults, which no statement of the entry names.
  for (std::string_view column : {"xattrs_complete", "removing_only_link"}) {
    cells.at(static_cast<size_t>(std::ranges::find(inodes.columns, column) -
                                 inodes.columns.begin())) = int64_t{0};
  }
  if (stx.stx_atime.tv_nsec != kNoTimeNanos) {
    RecordReply(row, stx);
    return cells;
  }
  row["attrs_valid"] = int64_t{0};
  row["mode"] = int64_t{stx.stx_mode};
  row["nlink"] = kNewNlink;
  row["uid"] = kNewUid;
  row["gid"] = kNewGid;
  row["rdev"] = kNewRdev;
  row["size"] = kNewSize;
  row["blocks"] = kNewBlocks;
  row["blksize"] = kNewBlksize;
  if ((stx.stx_mask & STATX_BTIME) != 0) {
    row["btime_s"] = int64_t{stx.stx_btime.tv_sec};
    row["btime_ns"] = int64_t{stx.stx_btime.tv_nsec};
  }
  return cells;
}

// What the row of a found object takes of the reply: nothing if the fill may
// not fill it, and the link count alone of one whose times are no times.
void TakeAttributes(const SqlRow &row, const struct statx &stx,
                    bool overlapped) {
  if (overlapped) {
    row["attrs_valid"] = int64_t{0};
  } else if (stx.stx_atime.tv_nsec == kNoTimeNanos) {
    row["attrs_valid"] = int64_t{0};
    row["nlink"] = kNewNlink;
  } else {
    RecordReply(row, stx);
  }
}

// UpsertInode (metadata_cache.h): the row of the
// backing inode number whose generation (where both are known), handle
// (where it has one) and birth time (where both are known) are the object's
// takes the handle and the reply (a reply whose times are no times leaves
// the attributes unknown, and the link count as it says), and its fuse_gen
// and id are the answer; of several such, the one with the greater
// generation. If none, every row of the number goes (as DeleteInode has it)
// and a row is made, with the next id, a fuse_gen drawn from the generator,
// and the reply's attributes. A fill that may not fill the row takes the
// handle alone, and leaves the attributes unknown, those of a new row too.
SqlOutcome Upserted(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t variant = Number(args[kVariantArgument]);
  int64_t ino = Number(args[kInoArgument]);
  struct statx stx = AttrStatx(ReplyOf(variant), static_cast<uint64_t>(ino));
  FileHandle handle = HandleOf(variant);
  int64_t generation = GenerationOf(variant);
  std::vector<SqlRow> all = SqlRowsOf(out.after, "inodes");
  // In the order the index of (backing_ino, backing_gen) lists them.
  std::vector<size_t> order(all.size());
  absl::c_iota(order, size_t{0});
  std::ranges::sort(order, [&](size_t a, size_t b) {
    return std::tuple(all[a].Int("backing_gen"), all[a].Int("id")) <
           std::tuple(all[b].Int("backing_gen"), all[b].Int("id"));
  });
  std::optional<size_t> existing;
  std::vector<int64_t> same_number;
  // The root's row, made and taken away when the database is made, is the
  // greatest id there was in an empty one (AUTOINCREMENT's sqlite_sequence).
  int64_t last_id = kRootInode;
  for (size_t at : order) {
    const SqlRow &row = all[at];
    last_id = std::max(last_id, row.Int("id"));
    if (row.Int("backing_ino") != ino) {
      continue;
    }
    same_number.push_back(row.Int("id"));
    int64_t stored = row.Int("backing_gen");
    bool same = stored == generation || stored == 0 || generation == 0;
    if (same && HandleAgrees(row, handle) && BirthsAgree(row, stx)) {
      existing = at;
    }
  }
  if (existing.has_value()) {
    const SqlRow &row = all[*existing];
    row["handle_type"] = int64_t{handle.handle_type};
    row["handle"] = std::string(handle.bytes.begin(), handle.bytes.end());
    TakeAttributes(row, stx, Number(args[kOverlappedArgument]) != 0);
    out.rows = {{row.Int("id"), row.Int("fuse_gen"), int64_t{0}, int64_t{0}}};
    return out;
  }
  for (int64_t id : same_number) {
    RemoveInode(out.after, id);
  }
  if (Number(args[kRemovedArgument]) != 0 && ino == kSqlSharedNumber) {
    // A removed record holds the number: the row made has the record's nodeid
    // and generation, unknown attributes, a written hold and a mutation's
    // dirty row of a written file, and the record is told.
    SqlTable &inodes = out.after.at("inodes");
    inodes.rows.push_back(NewInodeRow(out.after, kRemovedId, kRemovedFuseGen,
                                      handle, stx, generation));
    SqlRow("inodes", inodes.columns, inodes.rows.back())["attrs_valid"] =
        int64_t{0};
    DropDirtyOfAnother(out.after, kRemovedId, kRemovedFuseGen);
    MutationRows(out.after, {kRemovedId}, kNeedsWritten);
    out.after.at("held_inodes")
        .rows.push_back(BareHold(out.after, kRemovedId, /*written=*/1));
    out.rows = {{kRemovedId, int64_t{kRemovedFuseGen}, int64_t{1}, int64_t{1}}};
    return out;
  }
  std::mt19937_64 gen = PlaceholderGenerator();
  uint32_t fuse_gen =
      absl::Uniform(absl::IntervalClosedClosed, gen, uint32_t{1},
                    std::numeric_limits<uint32_t>::max());
  int64_t id = last_id + 1;
  SqlTable &inodes = out.after.at("inodes");
  inodes.rows.push_back(
      NewInodeRow(out.after, id, fuse_gen, handle, stx, generation));
  if (Number(args[kOverlappedArgument]) != 0) {
    SqlRow("inodes", inodes.columns, inodes.rows.back())["attrs_valid"] =
        int64_t{0};
  }
  DropDirtyOfAnother(out.after, id, fuse_gen);
  out.rows = {{id, int64_t{fuse_gen}, int64_t{1}, int64_t{0}}};
  return out;
}

// No row has the removed record's nodeid: it has a record because its row
// went (RemovedFiles).
bool NoRowOfTheRemoved(const SqlDb &db) {
  const SqlTable &inodes = db.at("inodes");
  size_t id = static_cast<size_t>(std::ranges::find(inodes.columns, "id") -
                                  inodes.columns.begin());
  return std::ranges::none_of(inodes.rows, [&](const SqlCells &row) {
    return row[id] == SqlCell{kRemovedId};
  });
}

// A row has a handle type if it has a handle.
bool HandlesAreWhole(const SqlDb &db) {
  const SqlTable &inodes = db.at("inodes");
  auto at = [&](std::string_view column) {
    return static_cast<size_t>(std::ranges::find(inodes.columns, column) -
                               inodes.columns.begin());
  };
  size_t type = at("handle_type");
  size_t handle = at("handle");
  return std::ranges::all_of(inodes.rows, [&](const SqlCells &row) {
    return std::holds_alternative<std::monostate>(row[type]) ==
           std::holds_alternative<std::monostate>(row[handle]);
  });
}

// The variants of the scope that shows which row an object is: each
// generation, handle and birth time of the probe, and one reply.
std::vector<int64_t> IdentityVariants() {
  constexpr int64_t kReplyDigit = 1;  // seconds and nanoseconds of the row's
  std::vector<int64_t> variants;
  variants.reserve(ValueOf(1, kTypePlace) + 1);
  int64_t reply = ValueOf(kReplyDigit, kSecondsPlace) +
                  ValueOf(kReplyDigit, kNanosecondsPlace);
  for (int64_t identity = 0; identity < ValueOf(1, kTypePlace); ++identity) {
    variants.push_back(reply + identity);
  }
  // And a reply whose times are no times (the other statements of the match).
  variants.push_back(ValueOf(kBase - 1, kNoTimePlace));
  return variants;
}

// The variants of the scope that shows what is written: each reply, with the
// probe of the first row's generation and handle, and each birth time; and a
// reply whose times are none.
std::vector<int64_t> ReplyVariants() {
  std::vector<int64_t> variants;
  for (int64_t birth = 0; birth < kBase; ++birth) {
    for (int64_t reply = 0; reply < ValueOf(1, kNoTimePlace - kTypePlace);
         ++reply) {
      variants.push_back(ValueOf(birth, kBirthPlace) +
                         ValueOf(reply, kTypePlace));
    }
    constexpr int64_t kSomeReply = 1;
    variants.push_back(ValueOf(birth, kBirthPlace) +
                       ValueOf(kSomeReply, kSecondsPlace) +
                       ValueOf(kSomeReply, kNanosecondsPlace) +
                       ValueOf(kBase - 1, kNoTimePlace));
  }
  return variants;
}

// The variants of the scope with a removed record: each reply's type and a
// reply whose times are none, of the row's object, and of another (its handle
// is another).
std::vector<int64_t> RemovedVariants() {
  constexpr int64_t kSomeReply = 1;
  std::vector<int64_t> variants;
  for (int64_t handle : {0, 1}) {
    int64_t probe = ValueOf(handle, kHandlePlace) +
                    ValueOf(kSomeReply, kSecondsPlace) +
                    ValueOf(kSomeReply, kNanosecondsPlace);
    for (int64_t type = 0; type < kBase; ++type) {
      variants.push_back(probe + ValueOf(type, kTypePlace));
    }
    variants.push_back(probe + ValueOf(kBase - 1, kNoTimePlace));
  }
  return variants;
}

// The variants of the scope with a fill that may not fill the row: the probe
// of each handle, and a reply whose times are none.
std::vector<int64_t> OverlappedVariants() {
  constexpr int64_t kSomeReply = 1;
  int64_t reply = ValueOf(kSomeReply, kSecondsPlace) +
                  ValueOf(kSomeReply, kNanosecondsPlace);
  std::vector<int64_t> variants;
  variants.reserve(kBase + 1);
  for (int64_t handle = 0; handle < kBase; ++handle) {
    variants.push_back(reply + ValueOf(handle, kHandlePlace));
  }
  variants.push_back(ValueOf(kBase - 1, kNoTimePlace));
  return variants;
}

// The rows that tell a birth time of the row's from the probe's: unknown, the
// reply's, and the epoch.
std::vector<SqlTuple> BirthTuples() {
  std::vector<SqlTuple> tuples;
  for (TimePair birth : {kNewBtime, TimePair{0, 0}}) {
    SqlTuple tuple = SqlAttributeTuples().at(kDirectoryTuple);
    tuple["btime_s"] = birth.seconds;
    tuple["btime_ns"] = birth.nanoseconds;
    tuples.push_back(std::move(tuple));
  }
  return tuples;
}

// The mutants of what hangs off a row that goes (its names, directory record,
// symlink target, xattrs, hold and stubs). The stale rows of the scope have
// none of them. DeleteInode's entry runs the same statement over rows that
// do, and finds seven of the ten; it lists the other three, for the reasons
// given here.
constexpr std::string_view kFoundByDeleteInode =
    "the rows of the scope have no names, record, target, xattrs, hold or "
    "stubs; DeleteInode's entry runs the same statement over rows that do, "
    "and finds it";
constexpr size_t kListedByDeleteInode = 3;
constexpr std::array<std::string_view, 7> kDeletedHangers = {
    "drop trigger inodes_delete_unknowns",
    "drop trigger subvolumes_dropped",
    "drop ON DELETE CASCADE of dentries",
    "drop ON DELETE CASCADE of directories",
    "drop ON DELETE CASCADE of held_inodes",
    "drop ON DELETE CASCADE of symlinks",
    "drop ON DELETE CASCADE of xattrs"};

std::vector<SqlEquivalent> DeletedHangers() {
  std::vector<SqlEquivalent> equivalent;
  equivalent.reserve(kDeletedHangers.size() + kListedByDeleteInode);
  for (std::string_view mutant : kDeletedHangers) {
    equivalent.push_back({.mutant = mutant, .reason = kFoundByDeleteInode});
  }
  // As DeleteInode's entry has them: they change nothing for a deleted
  // inode.
  equivalent.push_back(
      {.mutant = "drop trigger dentries_unrefused",
       .reason = "its WHEN wants a name going to present or absent; the "
                 "delete only sets unknown"});
  equivalent.push_back(
      {.mutant = "drop ON DELETE CASCADE of subvolumes",
       .reason = "the trigger dentries_refused_deleted removes the stubs of "
                 "the names that go with the inode, and no stub is left "
                 "without a name (SqlPossible)"});
  equivalent.push_back(
      {.mutant = "drop trigger dentries_refused_deleted",
       .reason = "the stub rows of the names that go are the ones the "
                 "inode's own cascade removes, and counts once either way"});
  return equivalent;
}

std::vector<SqlEntry> MakeUpsertEntries() {
  std::vector<SqlEntry> entries;
  // The rows' handles are of type 2 (not the fuse_gen's 1, which a select of
  // the wrong column would be taken for), and two lengths: the probe's other
  // type and length are the mismatches.
  absl::btree_map<std::string_view, SqlCells> matching = {
      {"inodes.handle_type", {int64_t{2}}},
      {"inodes.handle", {std::string("AB"), std::string("ABC")}},
      // The scope of the matching has rows that are written over to the same
      // end, whatever they were.
      {"inodes.attrs_valid", {int64_t{0}}},
      // The rows share their number, and the probe's is it or is not.
      {"inodes.backing_ino", {kSqlSharedNumber}}};
  absl::btree_map<std::string_view, SqlCells> writing = {
      {"inodes.handle_type", {int64_t{2}}},
      {"inodes.handle", {std::string("AB"), std::string("ABC")}},
      {"inodes.attrs_valid", {int64_t{0}, int64_t{1}}},
      // The one row has its own number: the probe's is it or is not.
      {"inodes.backing_ino", {kSqlOwnKey}}};
  absl::btree_map<std::string_view, SqlCells> removed = {
      {"inodes.handle_type", {int64_t{2}}},
      {"inodes.handle", {std::string("AB")}},
      {"inodes.attrs_valid", {int64_t{0}}},
      {"inodes.removing_only_link", {int64_t{0}}},
      {"inodes.backing_ino", {kSqlOwnKey, kSqlSharedNumber}},
      // A dirty row that is a mutation's or not, of another seq than a new
      // one's, and that needs less or more than a written file's.
      {"dirty.reason", {std::string("mutation"), std::string("atime")}},
      {"dirty.seq", {int64_t{0}, int64_t{2}}},
      {"dirty.needs", {kNeedsChanged, kNeedsFailed}}};
  // Two rows that share their number, whose attributes are known or not.
  absl::btree_map<std::string_view, SqlCells> overlapped = {
      {"inodes.handle_type", {int64_t{2}}},
      {"inodes.handle", {std::string("AB"), std::string("ABC")}},
      {"inodes.attrs_valid", {int64_t{0}, int64_t{1}}},
      {"inodes.backing_ino", {kSqlSharedNumber}}};
  std::vector<SqlEquivalent> equivalent = DeletedHangers();
  constexpr std::string_view kNoHoldYet =
      "the row the hold is for was inserted just before, and a hold goes with "
      "its inode's row, so there is none to conflict with; MarkWrittenHeld's "
      "entry runs the statement over holds that are there, and finds it";
  for (std::string_view mutant :
       {"INSERT INTO held_inodes (inode, copied, : copied 0 -> 1",
        "INSERT INTO held_inodes (inode, copied, : written 1 -> 0",
        "INSERT INTO held_inodes (inode, copied, : drop SET term copied",
        "INSERT INTO held_inodes (inode, copied, : drop SET term written",
        "INSERT INTO held_inodes (inode, copied, : drop ON CONFLICT clause"}) {
    equivalent.push_back({.mutant = mutant, .reason = kNoHoldYet});
  }
  equivalent.push_back(
      {.mutant = "INSERT INTO inodes (id, backing_ino, bac: attrs_valid 1 -> 0",
       .reason = "ReinstateInode makes the attributes unknown right after, in "
                 "the same transaction"});
  equivalent.push_back(
      {.mutant = "INSERT INTO dirty (inode, reason, seq, n: < -> <= after "
                 "needs",
       .reason = "a row at the needs asked is set to them"});
  constexpr std::string_view kUpdate =
      "UPDATE inodes SET handle_type = ?, handl: ";
  // As UpdateAttr's: the atime CASEs tell nothing where the times are equal.
  std::vector<std::pair<std::string, std::string_view>> by_value = {
      {"drop conjunct after AND (atime_ns ...)",
       "in the atime_s CASE: where the seconds are equal both arms give the "
       "same atime_s"},
      {"> -> >= after atime_s",
       "in the atime_s CASE: with equal seconds both arms give the same "
       "atime_s"},
      {"> -> >= after atime_ns",
       "in the atime_s CASE: the nanoseconds only matter where the seconds "
       "are equal, and there both arms agree"},
      {"> -> >= after atime_ns #2",
       "in the atime_ns CASE: where the nanoseconds are equal too, keeping "
       "the row's and taking the reply's give the same value"}};
  static const absl::NoDestructor<std::vector<std::string>> kTexts([&] {
    std::vector<std::string> texts;
    texts.reserve(by_value.size());
    for (const auto &[change, reason] : by_value) {
      texts.push_back(absl::StrCat(kUpdate, change));
    }
    return texts;
  }());
  equivalent.reserve(equivalent.size() + by_value.size());
  for (size_t at = 0; at < by_value.size(); ++at) {
    equivalent.push_back(
        {.mutant = kTexts->at(at), .reason = by_value.at(at).second});
  }
  entries.push_back(SqlEntry{
      .name = "UpsertInode",
      .group = SqlGroup::kUpsert,
      .tables = {"inodes", "dentries", "subvolumes", "directories", "symlinks",
                 "xattrs", "held_inodes", "dirty", "cache_state"},
      .statements = {kSqlFindMatchingInodes, kSqlUpdateMatchingRow,
                     kSqlUpdateMatchingHandle, kSqlUpdateOverlappedHandle,
                     kSqlInsertNewRow, kSqlDeleteInode, kSqlRequireInode,
                     kSqlInvalidateAttr, kSqlReinstateInode, kSqlInsertDirty,
                     kSqlMarkWrittenHeld},
      .arguments = "olff",
      .function = RunUpsertInode,
      .spec = Upserted,
      .rows_max = 2,
      .attribute_tuples = 1,
      .limits = IdentityVariants(),
      .values = matching,
      .tuples = BirthTuples(),
      .row_tables = {"inodes"},
      .second = SqlScopeShape{.id_values = {kFirstRowId},
                              .row_tables = {"inodes"},
                              .rows_max = 1,
                              .attribute_tuples = 1,
                              .limits = ReplyVariants(),
                              .values = writing,
                              .tuples = AttrTuples()},
      // A removed record holds the shared number: a row of that number or of
      // its own, and a dirty row the removed inode may have kept.
      .more_scopes = {SqlScopeShape{.id_values = {kFirstRowId, kRemovedId},
                                    .row_tables = {"inodes", "dirty"},
                                    .rows_max = 2,
                                    .attribute_tuples = 1,
                                    .limits = RemovedVariants(),
                                    .values = removed,
                                    .arguments = "oltf"},
                      // A fill that may not fill the row.
                      SqlScopeShape{.id_values = {kFirstRowId, kSecondRowId},
                                    .row_tables = {"inodes"},
                                    .rows_max = 2,
                                    .attribute_tuples = 1,
                                    .limits = OverlappedVariants(),
                                    .values = overlapped,
                                    .tuples = BirthTuples(),
                                    .arguments = "olft"}},
      .equivalent = std::move(equivalent),
      .ids = {kFirstRowId, kSecondRowId},
      .precondition = [](const SqlDb &db) {
        return HandlesAreWhole(db) && NoRowOfTheRemoved(db);
      }});
  return entries;
}

// --- UpsertRoot ---

// UpsertRoot, of the backing inode number args[0] and the variant args[1]:
// NotFound if the root has no row. Else every other row of the number goes (as
// DeleteInode has it), and the root's row takes the identity, the handle and
// the reply; of a reply whose times are no times, the mode and the link count
// alone.
SqlOutcome RootUpserted(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  if (!HasInode(out.after, kRootInode)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  int64_t ino = Number(args[kInoArgument]);
  int64_t variant = Number(args[kVariantArgument]);
  std::vector<int64_t> stale;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("backing_ino") == ino && row.Int("id") != kRootInode) {
      stale.push_back(row.Int("id"));
    }
  }
  for (int64_t id : stale) {
    RemoveInode(out.after, id);
  }
  struct statx stx = AttrStatx(ReplyOf(variant), static_cast<uint64_t>(ino));
  FileHandle handle = HandleOf(variant);
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") != kRootInode) {
      continue;
    }
    row["backing_ino"] = ino;
    row["backing_gen"] = GenerationOf(variant);
    row["handle_type"] = int64_t{handle.handle_type};
    row["handle"] = std::string(handle.bytes.begin(), handle.bytes.end());
    if (stx.stx_atime.tv_nsec == kNoTimeNanos) {
      row["attrs_valid"] = int64_t{0};
      row["mode"] = int64_t{stx.stx_mode};
      row["nlink"] = kNewNlink;
    } else {
      RecordReply(row, stx);
    }
  }
  return out;
}

constexpr int kRowsOfTheRootAndTwoOthers = 3;

// The variants of `variants` whose times are times, or those whose are not.
std::vector<int64_t> WithTimes(bool times, std::vector<int64_t> variants) {
  std::erase_if(variants, [&](int64_t variant) {
    return (ReplyOf(variant).no_time != kNoTimeSelected) != times;
  });
  return variants;
}

// UpsertRoot with a reply whose times are times, or with one whose are not:
// each has its own UPDATE.
SqlEntry MakeUpsertRootEntry(bool times) {
  // Of another generation and handle than the first's.
  constexpr int64_t kOther = 1;
  int64_t stale = ValueOf(kOther, kGenerationPlace) +
                  ValueOf(kOther, kHandlePlace) +
                  (times ? ValueOf(kOther, kSecondsPlace)
                         : ValueOf(kNoTimeSelected, kNoTimePlace));
  constexpr std::string_view kSecondsDecide =
      "in the atime_s CASE: where the seconds are equal both arms give the "
      "same atime_s";
  std::vector<SqlEquivalent> atime_cases = Joined(
      {Listed({"UPDATE inodes SET backing_ino = ?, backi: drop conjunct after "
               "AND (atime_ns ...)",
               "UPDATE inodes SET backing_ino = ?, backi: > -> >= after "
               "atime_s",
               "UPDATE inodes SET backing_ino = ?, backi: > -> >= after "
               "atime_ns"},
              kSecondsDecide),
       Listed({"UPDATE inodes SET backing_ino = ?, backi: > -> >= after "
               "atime_ns #2"},
              "in the atime_ns CASE: where the nanoseconds are equal too, "
              "keeping the row's and taking the reply's give the same value")});
  return SqlEntry{
      .name = times ? "UpsertRoot" : "UpsertRootWithNoTimes",
      .group = SqlGroup::kIdentity,
      .tables = {"inodes", "dentries", "subvolumes", "directories", "symlinks",
                 "xattrs", "held_inodes", "cache_state"},
      .statements = {kSqlRequireInode, kSqlFindStaleRootInodes, kSqlDeleteInode,
                     times ? kSqlUpdateRoot : kSqlUpdateRootIdentity},
      .arguments = "ol",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        int64_t variant = Number(args[kVariantArgument]);
        struct statx stx =
            AttrStatx(ReplyOf(variant),
                      static_cast<uint64_t>(Number(args[kInoArgument])));
        RETURN_IF_ERROR(
            UpsertRoot(ctx, BeginFill(ctx), HandleOf(variant), stx,
                       static_cast<uint64_t>(GenerationOf(variant))));
        return std::vector<SqlCells>{};
      },
      .spec = RootUpserted,
      // What is written: the root's row alone, over each reply; then the rows
      // of the number that go, two at most, and those that stay.
      .first = SqlScopeShape{.id_values = {kRootInode},
                             .row_tables = {"inodes"},
                             .rows_max = 1,
                             .attribute_tuples = 1,
                             .limits = WithTimes(times, ReplyVariants()),
                             .values = {{"inodes.handle_type", {int64_t{2}}},
                                        {"inodes.handle", {std::string("A")}},
                                        {"inodes.backing_ino", {kSqlOwnKey}}},
                             .tuples = AttrTuples()},
      .second =
          SqlScopeShape{.id_values = {kRootInode, kFirstRowId, kSecondRowId},
                        .row_tables = {"inodes"},
                        .rows_max = kRowsOfTheRootAndTwoOthers,
                        .attribute_tuples = kNoneAndADirectorys,
                        .limits = {stale}},
      .equivalent = Joined(
          {DeletedHangers(),
           Listed({"drop trigger inodes_deleted_dirty"}, kFoundByDeleteInode),
           times ? atime_cases : std::vector<SqlEquivalent>{}}),
      .precondition = HandlesAreWhole};
}

std::vector<SqlEntry> MakeInodeRowEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "SetSymlink",
      .group = SqlGroup::kInodeRows,
      .tables = {"inodes", "symlinks"},
      .statements = {kSqlRequireInode, kSqlUpsertSymlink},
      .arguments = "in",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(SetSymlink(ctx, Number(args[0]), Text(args[1])));
        return std::vector<SqlCells>{};
      },
      .spec = SymlinkSet});
  entries.push_back(SqlEntry{.name = "CachedReadlink",
                             .group = SqlGroup::kInodeRows,
                             .tables = {"inodes", "symlinks"},
                             .statements = {kSqlReadLink},
                             .arguments = "i",
                             .function = RunCachedReadlink,
                             .spec = TargetRead,
                             .tuples = TouchedTuples(),
                             .precondition = CurrentRowsHaveTimes,
                             // Without the join's condition the first inode's
                             // times are read: the symlink is not always that.
                             .every_argument = true});
  entries.push_back(
      SqlEntry{.name = "DropAtimeStamp",
               .group = SqlGroup::kInodeRows,
               .tables = {"inodes"},
               .statements = {kSqlDropAtimeStamp},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(DropAtimeStamp(ctx, Number(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = AtimeDropped,
               .tuples = StampedTuples()});
  entries.push_back(
      SqlEntry{.name = "RestoreAtimeStamp",
               .group = SqlGroup::kInodeRows,
               .tables = {"inodes"},
               .statements = {kSqlRestoreAtimeStamp},
               .arguments = "ibb",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(
                     RestoreAtimeStamp(ctx, Number(args[0]),
                                       absl::FromUnixSeconds(Number(args[1])) +
                                           absl::Nanoseconds(Number(args[2]))));
                 return std::vector<SqlCells>{};
               },
               .spec = AtimeRestored,
               .tuples = StampedTuples()});
  entries.push_back(SqlEntry{
      .name = "UpdateAttr",
      .group = SqlGroup::kInodeRows,
      .tables = {"inodes"},
      .statements = {kSqlUpdateAttr, kSqlInvalidateAttr},
      .arguments = "ibbbbb",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(UpdateAttr(ctx, Number(args[0]),
                                   AttrStatx(ShapeOfArguments(args), 0)));
        return std::vector<SqlCells>{};
      },
      .spec = AttrUpdated,
      .attribute_tuples = 1,
      .tuples = AttrTuples(),
      .equivalent = {
          {.mutant = "UPDATE inodes SET attrs_valid = 1, mode : drop conjunct "
                     "after AND (atime_ns ...)",
           .reason = "in the atime_s CASE: where the seconds are equal both "
                     "arms give the same atime_s, so the nanoseconds decide "
                     "nothing there (the atime_ns CASE's is found)"},
          {.mutant = "UPDATE inodes SET attrs_valid = 1, mode : > -> >= after "
                     "atime_s",
           .reason = "in the atime_s CASE: with equal seconds both arms give "
                     "the same atime_s (the atime_ns CASE's is found)"},
          {.mutant = "UPDATE inodes SET attrs_valid = 1, mode : > -> >= after "
                     "atime_ns",
           .reason = "in the atime_s CASE: the nanoseconds only matter where "
                     "the seconds are equal, and there both arms agree"},
          {.mutant = "UPDATE inodes SET attrs_valid = 1, mode : > -> >= after "
                     "atime_ns #2",
           .reason = "in the atime_ns CASE: where the nanoseconds are equal "
                     "too, keeping the row's and taking the reply's give "
                     "the same value"}}});
  entries.push_back(SqlEntry{
      .name = "TouchAtime",
      .group = SqlGroup::kInodeRows,
      .tables = {"inodes"},
      .statements = {kSqlSelectTimesForTouchAtime, kSqlUpdateAtime},
      .arguments = "ibbb",
      .function = RunTouchAtime,
      .spec = AtimeTouched,
      .tuples = TouchedTuples(),
      .equivalent = {{.mutant = "UPDATE inodes SET atime_s = ?, atime_ns : "
                                "drop conjunct after AND (attrs_valid ...)",
                      .reason = "the function writes the row it has just read "
                                "as current, and nothing runs between"}},
      .precondition = CurrentRowsHaveTimes});
  return entries;
}

// ---------------------------------------------------------------------------
// What a sync point reads of the dirty table as it goes along it, and the
// removal of the rows it has synced.

constexpr int64_t kBlockDeviceMode = S_IFBLK | 0644;
constexpr int64_t kFailedHolder = -1;  // kFailedDirectory, as the row says it

// StretchPast: the inode of the `most`th row past `after`, and that there are
// rows past it or may be; with fewer rows, every id there is, and that this is
// the rest.
SqlOutcome StretchOfRows(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> past;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (row.Int("inode") > Number(args[0])) {
      past.insert(row.Int("inode"));
    }
  }
  int64_t left = Number(args[1]);
  for (int64_t id : past) {
    if (--left == 0) {
      out.rows = {{id, int64_t{0}}};
      return out;
    }
  }
  out.rows = {{std::numeric_limits<int64_t>::max(), int64_t{1}}};
  return out;
}

// Whether a row that needs `needs`, of a directory or not, is one of `kind`
// (DirtyKind, metadata_cache.h).
bool IsOfKind(DirtyKind kind, int64_t needs, bool directory) {
  switch (kind) {
    case DirtyKind::kChangedDirectories:
      return directory && needs > 0;
    case DirtyKind::kDirectories:
      return directory;
    case DirtyKind::kOthers:
      return !directory && needs < kNeedsStays;
    case DirtyKind::kWritten:
      return needs == kNeedsWritten;
    case DirtyKind::kAll:
      return needs < kNeedsStays;
  }
}

int64_t ReasonNumber(const SqlCell &reason) {
  DirtyReason number = DirtyReason::kStore;
  if (Is(reason, "mutation")) {
    number = DirtyReason::kMutation;
  } else if (Is(reason, "atime")) {
    number = DirtyReason::kAtime;
  }
  return static_cast<int64_t>(number);
}

// NextDirty: the rows of the kind in the stretch (after, last], by inode, each
// with its inode's mode: 0 if the inode is gone or its mode is not known.
SqlOutcome RowsOfKind(DirtyKind kind, const SqlDb &db,
                      std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_map<int64_t, int64_t> modes;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (std::holds_alternative<int64_t>(row["mode"])) {
      modes[row.Int("id")] = row.Int("mode");
    }
  }
  absl::btree_map<int64_t, SqlCells> found;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    int64_t id = row.Int("inode");
    auto known = modes.find(id);
    int64_t mode = known == modes.end() ? 0 : known->second;
    if (id > Number(args[0]) && id <= Number(args[1]) &&
        IsOfKind(kind, row.Int("needs"), (mode & S_IFMT) == S_IFDIR)) {
      found[id] = {id, mode, row.Int("needs"), row.Int("seq"),
                   ReasonNumber(row["reason"])};
    }
  }
  for (auto &[id, cells] : found) {
    out.rows.push_back(std::move(cells));
  }
  return out;
}

// HasNewObject: whether a row of the stretch needs nothing but its create.
SqlOutcome WhetherANewObject(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t found = SqlCount(out.after, "dirty", [&](const SqlRow &row) {
    return row.Int("inode") > Number(args[0]) &&
           row.Int("inode") <= Number(args[1]) && row.Int("needs") == 0;
  });
  out.rows = {{int64_t{found > 0}}};
  return out;
}

// The oldest seq of the mutation rows of the directories; one that failed is
// before any; 0 if there is none.
int64_t OldestMutationOf(SqlDb &db, const absl::btree_set<int64_t> &ids) {
  std::optional<int64_t> oldest;
  for (const SqlRow &row : SqlRowsOf(db, "dirty")) {
    if (!ids.contains(row.Int("inode")) || !Is(row["reason"], "mutation")) {
      continue;
    }
    int64_t seq =
        row.Int("needs") == kNeedsStays ? kFailedHolder : row.Int("seq");
    oldest = oldest.has_value() ? std::min(*oldest, seq) : seq;
  }
  return oldest.has_value() ? *oldest : 0;
}

// HoldersOf: whether a directory holds the object by a present name, and the
// oldest mutation of those that do.
SqlOutcome HoldersAndTheirOldest(const SqlDb &db,
                                 std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> holders;
  for (const SqlRow &name : SqlRowsOf(out.after, "dentries")) {
    if (Is(name["state"], "present") && name.Int("inode") == Number(args[0])) {
      holders.insert(name.Int("parent"));
    }
  }
  out.rows = {
      {int64_t{!holders.empty()}, OldestMutationOf(out.after, holders)}};
  return out;
}

SqlOutcome MutationOfDirectory(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  out.rows = {{OldestMutationOf(out.after, {Number(args[0])})}};
  return out;
}

// ClearCovered: the rows of the objects go, but for the failed ones.
SqlOutcome WithoutTheCovered(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::vector<int64_t> ids = IdsOf(args[0]);
  SqlEraseIf(out.after, "dirty", [&](const SqlRow &row) {
    return absl::c_linear_search(ids, row.Int("inode")) &&
           row.Int("needs") < kNeedsStays;
  });
  return out;
}

// NextDirty for one kind of rows. All five statements begin alike, so the one
// listed mutant has one name in each.
SqlEntry MakeNextDirtyEntry(std::string_view name, DirtyKind kind,
                            std::string_view statement) {
  // The type is a field of the mode, not a bit: a block device's has the
  // directory's bit too.
  SqlTuple device = SqlAttributeTuples().back();
  device["mode"] = kBlockDeviceMode;
  constexpr size_t kNoneADirectoryAndAFile = 3;
  std::vector<SqlEquivalent> equivalent = {
      {.mutant = "SELECT d.inode, COALESCE(i.mode, 0), d.n: drop ORDER BY term "
                 "d.inode",
       .reason = "with today's plan: dirty's inode is its rowid, and the scan "
                 "has its order; the ORDER BY stays in the statement"}};
  bool of_directories =
      kind == DirtyKind::kChangedDirectories || kind == DirtyKind::kDirectories;
  if (of_directories) {
    equivalent.push_back(
        {.mutant = "SELECT d.inode, COALESCE(i.mode, 0), d.n: COALESCE default "
                   "0 -> 1",
         .reason = "a directory's row in the answer has a mode"});
  }
  if (of_directories || kind == DirtyKind::kOthers) {
    equivalent.push_back(
        {.mutant = "SELECT d.inode, COALESCE(i.mode, 0), d.n: COALESCE default "
                   "0 -> 1 #2",
         .reason = "a mode of 1 has no type, as 0 has none: no directory's"});
  }
  return SqlEntry{
      .name = name,
      .group = SqlGroup::kSweep,
      .tables = {"dirty", "inodes"},
      .statements = {statement},
      .arguments = "pp",
      .function = [kind](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(
            std::vector<DirtyRow> found,
            NextDirty(ctx, {.after = Number(args[0]), .last = Number(args[1])},
                      kind));
        std::vector<SqlCells> rows;
        rows.reserve(found.size());
        for (const DirtyRow &row : found) {
          rows.push_back({row.id, int64_t{row.mode},
                          static_cast<int64_t>(row.needs),
                          static_cast<int64_t>(row.seq),
                          static_cast<int64_t>(row.reason)});
        }
        return rows;
      },
      .spec =
          [kind](const SqlDb &db, std::span<const SqlCell> args) {
            return RowsOfKind(kind, db, args);
          },
      // The bounds in every place to the ids, with every needs and mode (the
      // statement selects by these and no others) ...
      .first = SqlScopeShape{.row_tables = {"dirty", "inodes"},
                             .attribute_tuples = kNoneADirectoryAndAFile,
                             .tuples = {device},
                             .fixed = {"dirty.reason", "dirty.seq"}},
      // ... and every row there is, in a stretch of every id.
      .second = SqlScopeShape{.row_tables = {"dirty", "inodes"},
                              .attribute_tuples = kNoneADirectoryAndAFile,
                              .arguments = "fq"},
      .equivalent = std::move(equivalent)};
}

// The entries of the sweep group.
std::vector<SqlEntry> MakeSweepEntries() {
  std::vector<SqlEntry> entries;
  constexpr int kRowsOfAStretch = 3;
  entries.push_back(SqlEntry{
      .name = "StretchPast",
      .group = SqlGroup::kSweep,
      .tables = {"dirty"},
      .statements = {kSqlStretchEnd},
      .arguments = "pl",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(DirtyStretch stretch,
                         StretchPast(ctx, Number(args[0]),
                                     static_cast<int>(Number(args[1]))));
        return std::vector<SqlCells>{
            {stretch.last, int64_t{stretch.is_the_rest}}};
      },
      .spec = StretchOfRows,
      // Fewer rows past the place than asked for, as many, and more.
      .first = SqlScopeShape{.ids = kRowsOfAStretch,
                             .rows_max = kRowsOfAStretch,
                             .limits = {1, 2, kRowsOfAStretch}},
      .equivalent = {{.mutant = "SELECT inode FROM dirty WHERE inode > ? : "
                                "drop ORDER BY term inode",
                      .reason = "with today's plan: dirty's inode is its "
                                "rowid, and the scan has its order; the ORDER "
                                "BY stays in the statement"}}});
  entries.push_back(MakeNextDirtyEntry("NextDirtyChangedDirectories",
                                       DirtyKind::kChangedDirectories,
                                       kSqlDirtyChangedDirectories));
  entries.push_back(MakeNextDirtyEntry(
      "NextDirtyDirectories", DirtyKind::kDirectories, kSqlDirtyDirectories));
  entries.push_back(MakeNextDirtyEntry("NextDirtyOthers", DirtyKind::kOthers,
                                       kSqlDirtyOthers));
  entries.push_back(MakeNextDirtyEntry("NextDirtyWritten", DirtyKind::kWritten,
                                       kSqlDirtyWritten));
  entries.push_back(
      MakeNextDirtyEntry("NextDirtyAll", DirtyKind::kAll, kSqlDirtyAll));
  entries.push_back(
      SqlEntry{.name = "HasNewObject",
               .group = SqlGroup::kSweep,
               .tables = {"dirty"},
               .statements = {kSqlHasNewObject},
               .arguments = "pp",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ASSIGN_OR_RETURN(bool found,
                                  HasNewObject(ctx, {.after = Number(args[0]),
                                                     .last = Number(args[1])}));
                 return std::vector<SqlCells>{{int64_t{found}}};
               },
               .spec = WhetherANewObject});
  entries.push_back(SqlEntry{
      .name = "HoldersOf",
      .group = SqlGroup::kSweep,
      .tables = {"inodes", "dentries", "dirty"},
      .statements = {kSqlHolders},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(Holders holders, HoldersOf(ctx, Number(args[0])));
        return std::vector<SqlCells>{
            {int64_t{holders.known},
             static_cast<int64_t>(holders.dirty_since)}};
      },
      .spec = HoldersAndTheirOldest,
      // 'absent' stands for the states without an inode, as in CoveredNew.
      .values = {{"dentries.state",
                  {std::string("present"), std::string("absent")}}},
      // One directory that may hold the object, with every row it may have.
      .first = SqlScopeShape{.row_tables = {"inodes", "dirty", "dentries"},
                             .rows_max = kRowsOfAHolder,
                             .attribute_tuples = 1,
                             .name_values = {"a"}},
      // Two of them, for the oldest of two rows: one older than the other, as
      // old, or failed, in either's place. The reason holds still: it is read
      // of each row alone, which the scope above shows.
      .second =
          SqlScopeShape{.ids = kIdsForTwoHolders,
                        .row_tables = {"inodes", "dirty", "dentries"},
                        .rows_max = kRowsOfTwoHolders,
                        .attribute_tuples = 1,
                        .values = {{"dirty.seq", {int64_t{1}, int64_t{2}}},
                                   {"dirty.needs", {int64_t{1}, kNeedsStays}}},
                        .fixed = {"dirty.reason"},
                        .name_values = {"a"}},
      .equivalent = {
          {.mutant = "SELECT EXISTS (SELECT 1 FROM dentries WH: drop conjunct "
                     "after AND (state ...)",
           .reason = "a CHECK: a name has an inode only if it is present"},
          {.mutant = "SELECT EXISTS (SELECT 1 FROM dentries WH: drop conjunct "
                     "after AND (n.state ...)",
           .reason = "a CHECK: a name has an inode only if it is present"}}});
  entries.push_back(SqlEntry{
      .name = "DirtySince",
      .group = SqlGroup::kSweep,
      .tables = {"dirty"},
      .statements = {kSqlDirtySince},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(uint64_t seq, DirtySince(ctx, Number(args[0])));
        return std::vector<SqlCells>{{static_cast<int64_t>(seq)}};
      },
      .spec = MutationOfDirectory,
      .equivalent = {{.mutant = "SELECT COALESCE(MIN(CASE needs WHEN 3 TH: MIN "
                                "-> MAX",
                      .reason =
                          "the inode is dirty's key: there is one row, "
                          "and MIN is there for the answer without it"}}});
  entries.push_back(
      SqlEntry{.name = "ClearCovered",
               .group = SqlGroup::kSweep,
               .tables = {"dirty"},
               .statements = {kSqlClearSynced},
               .arguments = "m",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 RETURN_IF_ERROR(ClearCovered(ctx, IdsOf(args[0])));
                 return std::vector<SqlCells>{};
               },
               .spec = WithoutTheCovered});
  return entries;
}

// ---------------------------------------------------------------------------
// Failed writes: their marks at a run's start and at a failed syncfs, and the
// rows a sync point clears.

// ReviseNeeds: after a run that died, a written file's row is failed; over
// another boot what needed more than the object needs the object, and no errno
// is left of it. Another instance of the source has no errno to tell of. The
// answer is the errnos nobody was told of, by inode, and how many they are.
SqlOutcome NeedsRevised(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  LastRun last = static_cast<LastRun>(Number(args[0]));
  bool same_instance = Number(args[1]) != 0;
  absl::btree_map<int64_t, int64_t> untold;
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (last == LastRun::kDied && row.Int("needs") == kNeedsWritten) {
      row["needs"] = kNeedsFailed;
    }
    if (last == LastRun::kAnotherBoot && row.Int("needs") > kNeedsChanged) {
      row["needs"] = kNeedsChanged;
      row["untold"] = int64_t{0};
    }
    if (!same_instance) {
      row["untold"] = int64_t{0};
    }
    if (row.Int("untold") != 0) {
      untold[row.Int("inode")] = row.Int("untold");
    }
  }
  for (const auto &[id, error] : untold) {
    out.rows.push_back({id, error});
  }
  out.rows.push_back({static_cast<int64_t>(untold.size())});
  return out;
}

// MarkWrittenFailed: every row of a written file is failed, whatever its
// reason; and every inode held for writing has a mutation's row that is, made
// now if there was none.
SqlOutcome WrittenFilesFailed(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (row.Int("needs") == kNeedsWritten) {
      row["needs"] = kNeedsFailed;
    }
  }
  for (const SqlRow &hold : SqlRowsOf(out.after, "held_inodes")) {
    if (hold.Int("written") == 0) {
      continue;
    }
    std::optional<SqlRow> row =
        RowOf(out.after, "dirty", "inode", hold.Int("inode"));
    if (row.has_value()) {
      (*row)["reason"] = std::string("mutation");
      (*row)["needs"] = kNeedsFailed;
    } else {
      out.after.at("dirty").rows.push_back(
          NewDirtyRow(hold.Int("inode"), "mutation", kNeedsFailed, 0));
    }
  }
  return out;
}

constexpr int64_t kSeqAtTheClear = 2;  // no row's is later

// ClearDirty, no mutation in flight or since: of the rows the snapshot saw,
// those of the kept inodes stay, stamped past every seq there was; of the
// others, those go that a syncfs is enough for. The answer is how many went.
SqlOutcome SyncedRowsCleared(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::vector<int64_t> kept = IdsOf(args[0]);
  int64_t snapshot = Number(args[1]);
  int64_t cleared = SqlEraseIf(out.after, "dirty", [&](const SqlRow &row) {
    return !absl::c_linear_search(kept, row.Int("inode")) &&
           row.Int("seq") <= snapshot && row.Int("needs") < kNeedsWritten;
  });
  for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
    if (absl::c_linear_search(kept, row.Int("inode")) &&
        row.Int("seq") <= snapshot) {
      row["seq"] = kSeqAtTheClear + 1;
    }
  }
  out.rows = {{cleared}};
  return out;
}

// The entries of the failures group.
std::vector<SqlEntry> MakeFailureEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "ReviseNeeds",
      .group = SqlGroup::kFailures,
      .tables = {"dirty"},
      .statements = {kSqlMarkWrittenFailed, kSqlRebootedNeeds, kSqlForgetUntold,
                     kSqlUntoldFailures, kSqlOldestDirty},
      // How the last run ended ('b': LastRun's three), and whether the source
      // is the same instance.
      .arguments = "bd",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ReviseNeeds(ctx, static_cast<LastRun>(Number(args[0])),
                                    Number(args[1]) != 0));
        std::vector<SqlCells> rows;
        for (int64_t id : {kFirstRowId, kSecondRowId}) {
          auto error = ctx.dirty.write_errors.find(id);
          if (error != ctx.dirty.write_errors.end()) {
            rows.push_back({id, int64_t{error->second.Untold()}});
          }
        }
        // And how many there are, so that one of another inode is seen.
        rows.push_back({static_cast<int64_t>(ctx.dirty.write_errors.size())});
        return rows;
      },
      .spec = NeedsRevised,
      // Two rows of every needs and errno; the reason and the seq, which these
      // statements neither read nor write, vary in one row.
      .first = SqlScopeShape{.fixed = {"dirty.reason", "dirty.seq"}},
      .second = SqlScopeShape{.rows_max = 1},
      .equivalent = Joined(
          {Listed({"UPDATE dirty SET untold = 0 WHERE untold: drop conjunct "
                   "after WHERE (untold ...)"},
                  "a row with no untold errno is set to the 0 it has"),
           OldestDirtyIgnored()}),
      .ids = {kFirstRowId, kSecondRowId}});
  entries.push_back(
      SqlEntry{.name = "MarkWrittenFailed",
               .group = SqlGroup::kFailures,
               .tables = {"inodes", "held_inodes", "dirty"},
               .statements = {kSqlMarkWrittenFailed, kSqlMarkHeldFailed,
                              kSqlOldestDirty},
               .arguments = "",
               .function = [](Context &ctx, std::span<const SqlCell>)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 ctx.dirty.seq = 0;  // a new row takes the next, kFirstSeq
                 RETURN_IF_ERROR(MarkWrittenFailed(ctx));
                 return std::vector<SqlCells>{};
               },
               .spec = WrittenFilesFailed,
               .equivalent = OldestDirtyIgnored()});
  entries.push_back(SqlEntry{
      .name = "ClearDirty",
      .group = SqlGroup::kFailures,
      .tables = {"dirty"},
      .statements = {kSqlKeepDirtyRow, kSqlClearSyncedDirty, kSqlOldestDirty},
      // The inodes kept, and the snapshot's seq.
      .arguments = "mb",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ctx.dirty.seq = static_cast<uint64_t>(kSeqAtTheClear);
        SyncSnapshot synced = BeginSync(ctx);
        synced.seq = static_cast<uint64_t>(Number(args[1]));
        int64_t cleared = 0;
        RETURN_IF_ERROR(ClearDirty(ctx, synced, IdsOf(args[0]), &cleared));
        return std::vector<SqlCells>{{cleared}};
      },
      .spec = SyncedRowsCleared,
      .equivalent = OldestDirtyIgnored()});
  return entries;
}

// ---------------------------------------------------------------------------
// The counts of links, and the rows that go with the last name.

// EnsureDirectory: NotFound if there is no row; else the directory has a
// record, an incomplete listing's if it had none.
SqlOutcome DirectoryEnsured(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  if (!HasInode(out.after, id)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  if (!RowOf(out.after, "directories", "inode", id).has_value()) {
    out.after.at("directories").rows.push_back({id, int64_t{0}, int64_t{0}});
  }
  return out;
}

// The object gets a link more, or (`by` -1) has one fewer: only a count that
// is known changes, and none falls below zero.
void CountLinks(const SqlRow &row, int64_t by) {
  if (row["nlink"] != SqlCell() && row.Int("nlink") + by >= 0) {
    row["nlink"] = row.Int("nlink") + by;
  }
}

// BeginLink, of the object args[0], the name args[1] in the directory args[2]:
// NotFound if either has no row. Else the name is unknown, the attributes of
// both are, the object's count has the link that is to come, and both have a
// mutation's row.
SqlOutcome LinkBegun(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t object = Number(args[0]);
  int64_t directory = Number(args[2]);
  if (!HasInode(out.after, object) || !HasInode(out.after, directory)) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  PutName(out.after, args[2], args[1], "unknown", SqlCell{});
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") == object || row.Int("id") == directory) {
      row["attrs_valid"] = int64_t{0};
    }
    if (row.Int("id") == object) {
      CountLinks(row, 1);
    }
  }
  MutationRows(out.after, {directory, object}, kNeedsChanged);
  return out;
}

// BeginMutation of an inode whose dirty row is known to be durable with the
// needs args[1], for a change that needs args[2]: the row needs at least that,
// and nothing else of it changes; what is known to need as much is not asked.
SqlOutcome KnownRowRaised(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::optional<SqlRow> row =
      RowOf(out.after, "dirty", "inode", Number(args[0]));
  if (row.has_value() && Number(args[1]) < Number(args[2])) {
    (*row)["needs"] = std::max(row->Int("needs"), Number(args[2]));
  }
  return out;
}

// CountLinkOff.
SqlOutcome LinkCountedOff(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") == Number(args[0])) {
      CountLinks(row, -1);
    }
  }
  return out;
}

// ForgetUnnamedRows: every row but the root's of an object that is known to be
// no directory, has no link and no name goes, with what hangs off it (as
// DeleteInode has it). The answer is how many went.
SqlOutcome UnnamedRowsForgotten(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> named;
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "present")) {
      named.insert(row.Int("inode"));
    }
  }
  std::vector<int64_t> gone;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    bool unlinked = row["nlink"] == SqlCell(int64_t{0}) &&
                    row["mode"] != SqlCell() &&
                    (row.Int("mode") & S_IFMT) != S_IFDIR;
    if (unlinked && row.Int("id") != kRootInode &&
        !named.contains(row.Int("id"))) {
      gone.push_back(row.Int("id"));
    }
  }
  for (int64_t id : gone) {
    RemoveInode(out.after, id);
  }
  out.rows = {{static_cast<int64_t>(gone.size())}};
  return out;
}

// The index in SqlAttributeTuples() of the unlinked file's.
constexpr size_t kUnlinkedFileTuple = 3;

// An unlinked file, a directory with no link, and an object with no link whose
// type is unknown (which may be a directory; no writer makes such a row but the
// root's, as each writes the mode with the first count).
std::vector<SqlTuple> UnlinkedTuples() {
  SqlTuple directory = SqlAttributeTuples().at(kDirectoryTuple);
  directory["nlink"] = int64_t{0};
  SqlTuple unknown = SqlAttributeTuples().front();
  unknown["nlink"] = int64_t{0};
  return {SqlAttributeTuples().at(kUnlinkedFileTuple), std::move(directory),
          std::move(unknown)};
}

// The entries of the links group.
std::vector<SqlEntry> MakeLinkEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(
      SqlEntry{.name = "EnsureDirectory",
               .group = SqlGroup::kLinks,
               .tables = {"inodes", "directories"},
               .statements = {kSqlRequireInode, kSqlEnsureDirectory},
               .arguments = "i",
               .function = CallOnInode(EnsureDirectory),
               .spec = DirectoryEnsured,
               .vary = {"directories.epoch"}});
  entries.push_back(SqlEntry{
      .name = "BeginLink",
      .group = SqlGroup::kLinks,
      .tables = {"inodes", "dentries", "subvolumes", "cache_state", "dirty"},
      .statements = {kSqlRequireInode, kSqlPutDentry, kSqlInvalidateAttr,
                     kSqlInvalidateLinked, kSqlInsertDirty},
      .arguments = "ini",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ctx.dirty.seq = 0;  // the first row of a run takes the seq 1
        ctx.dirty.durable.clear();
        RETURN_IF_ERROR(BeginLink(ctx, Number(args[0]), Number(args[2]),
                                  Text(args[1]), /*crossing=*/{})
                            .status());
        return std::vector<SqlCells>{};
      },
      .spec = LinkBegun,
      // The names and the attributes, of an object and a directory; then the
      // dirty rows, of one inode that is both. (Phase 1's commit is a durable
      // one, which nests in a durable one only.)
      .first = SqlScopeShape{.row_tables = {"inodes", "dentries", "subvolumes"},
                             .names = 1,
                             .fixed = {"dirty.inode", "dirty.reason",
                                       "dirty.carried", "dirty.needs"},
                             .durable = true},
      .second = SqlScopeShape{.ids = 1,
                              .row_tables = {"inodes", "dirty"},
                              .rows_max = 2,
                              .durable = true},
      .equivalent = Joined(
          {Listed({"INSERT INTO dentries (parent, name, stat: inode -> parent"},
                  kInodeIsNull),
           Listed({"INSERT INTO dirty (inode, reason, seq, n: < -> <= after "
                   "needs"},
                  "a row at the needs asked is set to them"),
           UnrefusingNeverFires(kWritesUnknown),
           StubCounterNeverFires(kNoStubGoes)})});
  entries.push_back(SqlEntry{
      .name = "BeginMutationAgain",
      .group = SqlGroup::kLinks,
      .tables = {"dirty"},
      .statements = {kSqlRaiseDirtyNeeds},
      .arguments = "ibb",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        InodeId id = Number(args[0]);
        ctx.dirty.durable.clear();
        ctx.dirty.durable.emplace(id, static_cast<DirtyNeeds>(Number(args[1])));
        RETURN_IF_ERROR(BeginMutation(ctx, std::span(&id, 1),
                                      [] { return absl::OkStatus(); },
                                      static_cast<DirtyNeeds>(Number(args[2])),
                                      /*crossing=*/{})
                            .status());
        return std::vector<SqlCells>{};
      },
      .spec = KnownRowRaised,
      .equivalent = {{.mutant = "UPDATE dirty SET needs = ?1 WHERE inode : < "
                                "-> <= after needs",
                      .reason = "a row at the needs asked is set to them"}}});
  entries.push_back(SqlEntry{.name = "CountLinkOff",
                             .group = SqlGroup::kLinks,
                             .tables = {"inodes"},
                             .statements = {kSqlCountLinkOff},
                             .arguments = "i",
                             .function = CallOnInode(CountLinkOff),
                             .spec = LinkCountedOff});
  entries.push_back(SqlEntry{
      .name = "ForgetUnnamedRows",
      .group = SqlGroup::kLinks,
      .tables = {"inodes", "dentries", "subvolumes", "directories", "symlinks",
                 "xattrs", "held_inodes", "cache_state"},
      .statements = {kSqlSweepUnlinkedInodes},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(int64_t count, ForgetUnnamedRows(ctx));
        return std::vector<SqlCells>{{count}};
      },
      .spec = UnnamedRowsForgotten,
      // A present value joins xattrs.state by a CHECK.
      .vary = {"xattrs.value"},
      // The rows that go and those that stay, by their attributes and names;
      // then what hangs off one that goes.
      .first = SqlScopeShape{.id_values = {kRootInode, kDirectoryBelowRoot},
                             .row_tables = {"inodes", "dentries"},
                             .tuples = UnlinkedTuples()},
      .second =
          SqlScopeShape{
              .attribute_tuples = 1, .names = 1, .tuples = UnlinkedTuples()},
      .equivalent = Joined(
          {Listed({"DELETE FROM inodes WHERE id != ? AND nli: drop conjunct "
                   "after AND (state ...)"},
                  "a name with an inode is present (the CHECK of dentries "
                  "joins the two)"),
           Listed({"drop trigger inodes_delete_unknowns"},
                  "no name leads to a row that goes"),
           Listed({"drop trigger dentries_unrefused"},
                  "its WHEN wants a name going to present or absent; none is "
                  "written here"),
           Listed({"drop ON DELETE CASCADE of subvolumes",
                   "drop trigger dentries_refused_deleted"},
                  "a stub goes with its name's row or with the inode's, and is "
                  "counted once either way (as for DeleteInode)")})});
  return entries;
}

// ---------------------------------------------------------------------------
// A start: whose cache it is, and a cold one in its place.

// HasHeldMounts, of a database whose held_mounts is there (args[0] 0), is not
// (1), or is a view (2): whether it has the table.
SqlOutcome WhetherATableIsThere(const SqlDb &db,
                                std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  out.rows = {{int64_t{Number(args[0]) == 0}}};
  return out;
}

absl::StatusOr<std::vector<SqlCells>> RunHasHeldMounts(
    Context &ctx, std::span<const SqlCell> args) {
  constexpr std::array<std::string_view, 3> kScripts = {
      "", "DROP TABLE held_mounts",
      "DROP TABLE held_mounts; CREATE VIEW held_mounts AS SELECT 1"};
  RETURN_IF_ERROR(
      ctx.db.ExecScript(kScripts.at(static_cast<size_t>(Number(args[0])))));
  ASSIGN_OR_RETURN(bool there, HasHeldMounts(ctx.db));
  return std::vector<SqlCells>{{int64_t{there}}};
}

// What the start probes of SOURCE's root, and what SOURCE says of the objects
// it is asked about: the digits of the variant in base three, from the least.
constexpr int kRootNumberPlace = 0;      // the root row's, another
constexpr int kRootGenerationPlace = 1;  // unknown, the row's, another
constexpr int kRootBirthPlace = 2;       // unknown, the row's, another
constexpr int kRootHandlePlace = 3;      // the row's, other bytes, other type
constexpr int kRootChangePlace = 4;      // unknown, the row's, another
constexpr int kAnswerPlace = 5;          // no answer, unchanged, changed
constexpr int kSourcePlace = 6;          // the cache's, another

constexpr int64_t kNoFlag = 2;  // a value no flag has
constexpr std::string_view kThisBoot = "this boot";
constexpr std::string_view kAnotherBoot = "another boot";
constexpr int64_t kThisMount = 7;
constexpr int64_t kAnotherMount = 8;

// The times of the root's rows, and one that no row has.
constexpr TimePair kRowBirth{22, 23};
constexpr TimePair kRowChange{31, 32};
constexpr TimePair kOtherTime{41, 42};

absl::Time TimeOf(const TimePair &time) {
  return absl::FromUnixSeconds(time.seconds) +
         absl::Nanoseconds(time.nanoseconds);
}

// The time a digit says: unknown, the row's, or another.
std::optional<TimePair> TimeOfDigit(int64_t digit, const TimePair &row) {
  if (digit == 0) {
    return std::nullopt;
  }
  return digit == 1 ? row : kOtherTime;
}

SourceIdentity NfsSource() {
  return SourceIdentity{.kind = SourceIdentity::Kind::kNfs};
}

RootIdentity RootOf(int64_t variant) {
  auto time = [&](int place, const TimePair &row) -> std::optional<absl::Time> {
    std::optional<TimePair> pair = TimeOfDigit(DigitOf(variant, place), row);
    if (!pair.has_value()) {
      return std::nullopt;
    }
    return TimeOf(*pair);
  };
  constexpr std::array<uint64_t, 3> kGenerations = {0, kRootInode,
                                                    kSqlDerivedOffset};
  const ProbeHandle &handle =
      kProbeHandles.at(static_cast<size_t>(DigitOf(variant, kRootHandlePlace)));
  return RootIdentity{
      .source =
          DigitOf(variant, kSourcePlace) == 0 ? NfsSource() : SourceIdentity{},
      .backing_ino = static_cast<uint64_t>(kRootInode + kSqlDerivedOffset +
                                           DigitOf(variant, kRootNumberPlace)),
      .backing_gen = kGenerations.at(
          static_cast<size_t>(DigitOf(variant, kRootGenerationPlace))),
      .btime = time(kRootBirthPlace, kRowBirth),
      .handle = FileHandle{.handle_type = handle.type,
                           .bytes = {handle.bytes.begin(), handle.bytes.end()}},
      .ctime = time(kRootChangePlace, kRowChange)};
}

// Migrate: its status, then each object it asked SOURCE about.
absl::StatusOr<std::vector<SqlCells>> RunMigrate(
    Context &ctx, std::span<const SqlCell> args) {
  constexpr std::array<ObjectNow, 3> kAnswers = {
      ObjectNow::kNoAnswer, ObjectNow::kUnchanged, ObjectNow::kChanged};
  // A cold start is logged each time: not a line for each of the runs.
  absl::ScopedStderrThreshold quiet(absl::LogSeverityAtLeast::kError);
  int64_t variant = Number(args[0]);
  std::vector<SqlCells> rows(1);
  auto look_at = [&](const CachedObject &object) -> absl::StatusOr<ObjectNow> {
    struct timespec ctime = absl::ToTimespec(object.ctime);
    rows.push_back(
        {static_cast<int64_t>(object.ino), int64_t{object.handle.handle_type},
         std::string(object.handle.bytes.begin(), object.handle.bytes.end()),
         int64_t{ctime.tv_sec}, int64_t{ctime.tv_nsec}});
    return kAnswers.at(static_cast<size_t>(DigitOf(variant, kAnswerPlace)));
  };
  absl::Status status = Migrate(ctx.db, RootOf(variant),
                                StartFacts{.boot_id = std::string(kThisBoot),
                                           .mount_id = uint64_t{kThisMount},
                                           .look_at = look_at});
  rows.front() = {static_cast<int64_t>(status.code())};
  return rows;
}

// What a start makes of a cache.
enum class Verdict : uint8_t { kKept, kCold, kRefused };

bool IsFlag(const SqlRow &row, std::string_view column) {
  return row.Int(column) == 0 || row.Int(column) == 1;
}

// Whether a value that decides what a whole mount serves is damaged.
bool Damaged(SqlDb &db, const SqlRow &state) {
  constexpr int64_t kLargest = std::numeric_limits<uint32_t>::max();
  if (!IsFlag(state, "clean_shutdown") || !IsFlag(state, "sync_owed")) {
    return true;
  }
  return SqlCount(db, "held_mounts",
                  [&](const SqlRow &row) {
                    return row.Int("connection") > kLargest;
                  }) > 0 ||
         SqlCount(db, "inodes",
                  [&](const SqlRow &row) {
                    return row.Int("id") == kRootInode &&
                           (row.Int("fuse_gen") < 0 ||
                            row.Int("fuse_gen") > kLargest);
                  }) > 0 ||
         SqlCount(db, "directories", [&](const SqlRow &row) {
           return row.Int("inode") == kRootInode &&
                  !IsFlag(row, "children_complete");
         }) > 0;
}

// The change time the row has, if its attributes are known, or are not, and it
// is a time.
std::optional<TimePair> ChangeTimeOf(const SqlRow &row, bool known = true) {
  if (row.Int("attrs_valid") != int64_t{known} || row["ctime_s"] == SqlCell() ||
      row.Int("ctime_s") == 0) {
    return std::nullopt;
  }
  return TimePair{row.Int("ctime_s"), row.Int("ctime_ns")};
}

bool IsTime(absl::optional_ref<const TimePair> time, const TimePair &other) {
  return time.has_value() && time->seconds == other.seconds &&
         time->nanoseconds == other.nanoseconds;
}

// Whether the row is of the object the start probed.
bool IsTheRoot(const SqlRow &row, int64_t variant) {
  RootIdentity root = RootOf(variant);
  int64_t generation = static_cast<int64_t>(root.backing_gen);
  std::optional<TimePair> birth =
      TimeOfDigit(DigitOf(variant, kRootBirthPlace), kRowBirth);
  bool same_birth =
      !birth.has_value() || row["btime_s"] == SqlCell() ||
      IsTime(birth, TimePair{row.Int("btime_s"), row.Int("btime_ns")});
  return row.Int("backing_ino") == static_cast<int64_t>(root.backing_ino) &&
         (row.Int("backing_gen") == 0 || generation == 0 ||
          row.Int("backing_gen") == generation) &&
         same_birth && row["handle"] != SqlCell() &&
         HandleAgrees(row, root.handle);
}

// Whether the row of the inode has a mark.
bool IsDirty(SqlDb &db, int64_t id) {
  return RowOf(db, "dirty", "inode", id).has_value();
}

// The objects SOURCE may be asked about, of the rows whose attributes are
// `known`, or are not.
absl::btree_map<int64_t, SqlCells> ObjectsToTry(SqlDb &db, bool known) {
  absl::btree_map<int64_t, SqlCells> objects;
  for (const SqlRow &row : SqlRowsOf(db, "inodes")) {
    std::optional<TimePair> change = ChangeTimeOf(row, known);
    int64_t id = row.Int("id");
    if (id != kRootInode && change.has_value() && !IsDirty(db, id)) {
      objects[id] = {row["backing_ino"], row["handle_type"], row["handle"],
                     change->seconds, change->nanoseconds};
    }
  }
  return objects;
}

// Whose the cache is, by what it holds: the mount it was over, its root's
// change time, or an object that SOURCE has as its row has it. `asked` gets
// the objects SOURCE is asked about.
Verdict WhoseCache(SqlDb &db, const SqlRow &state, const SqlRow &root,
                   int64_t variant, std::vector<SqlCells> &asked) {
  if (Is(state["boot_id"], kThisBoot) &&
      state["mount_id"] == SqlCell(kThisMount)) {
    return Verdict::kKept;
  }
  std::optional<TimePair> was = ChangeTimeOf(root);
  std::optional<TimePair> now =
      TimeOfDigit(DigitOf(variant, kRootChangePlace), kRowChange);
  if (now.has_value() && IsTime(was, *now)) {
    return Verdict::kKept;
  }
  bool another = was.has_value() && now.has_value() && !IsDirty(db, kRootInode);
  absl::btree_map<int64_t, SqlCells> objects = ObjectsToTry(db, true);
  bool known = !objects.empty();
  if (!known) objects = ObjectsToTry(db, false);
  int64_t answer = DigitOf(variant, kAnswerPlace);
  for (const auto &[id, object] : objects) {
    asked.push_back(object);
    if (answer == 1) {
      return Verdict::kKept;
    }
    another = another || (known && answer == 2);
  }
  // A changed object is no sign where its row was unknown.
  bool silent = answer == 0 && !objects.empty();
  return another || silent ? Verdict::kRefused : Verdict::kCold;
}

Verdict Judged(SqlDb &db, int64_t variant, std::vector<SqlCells> &asked) {
  SqlRow state = SqlRowsOf(db, "cache_state").front();
  if (state.Int("schema_version") < 1 ||
      state.Int("schema_version") > kSchemaVersion) {
    return Verdict::kRefused;
  }
  if (state.Int("schema_version") != kSchemaVersion) {
    return Verdict::kCold;
  }
  std::optional<SqlRow> root = RowOf(db, "inodes", "id", kRootInode);
  SourceIdentity source = RootOf(variant).source;
  if (Damaged(db, state) || !Is(state["source_identity"], source.Serialize()) ||
      !root.has_value() || !IsTheRoot(*root, variant)) {
    return Verdict::kRefused;
  }
  return source.kind == SourceIdentity::Kind::kFsUuid
             ? Verdict::kKept
             : WhoseCache(db, state, *root, variant, asked);
}

// What a cold start leaves: the root's row, with nothing known but its
// identity, its directory record, and a cache_state that owes a sync.
void MakeCold(SqlDb &db, const RootIdentity &root) {
  for (auto &[name, table] : db) {
    if (!absl::c_linear_search(kTablesOfNotes, name)) table.rows.clear();
  }
  SqlTable &states = db.at("cache_state");
  states.rows = {SqlCells(states.columns.size())};
  SqlRow state = SqlRowsOf(db, "cache_state").front();
  state["id"] = int64_t{1};
  state["schema_version"] = int64_t{kSchemaVersion};
  state["source_identity"] = root.source.Serialize();
  state["clean_shutdown"] = int64_t{1};
  state["sync_owed"] = int64_t{1};
  state["unnamed_rows"] = int64_t{0};
  state["subvolume_rows_dropped"] = int64_t{0};
  state["closed_mountpoints"] = std::string();
  SqlTable &inodes = db.at("inodes");
  inodes.rows = {SqlCells(inodes.columns.size())};
  SqlRow row = SqlRowsOf(db, "inodes").front();
  row["id"] = kRootInode;
  row["backing_ino"] = static_cast<int64_t>(root.backing_ino);
  row["backing_gen"] = static_cast<int64_t>(root.backing_gen);
  row["handle_type"] = int64_t{root.handle.handle_type};
  row["handle"] =
      std::string(root.handle.bytes.begin(), root.handle.bytes.end());
  for (std::string_view column :
       {"fuse_gen", "attrs_valid", "xattrs_complete", "removing_only_link"}) {
    row[column] = int64_t{0};
  }
  db.at("directories").rows = {{kRootInode, int64_t{0}, int64_t{0}}};
}

// A run that did not stop leaves a late object for each one that it was
// changing, whose attributes are not known.
void NoteChanges(SqlDb &db) {
  SqlRow state = SqlRowsOf(db, "cache_state").front();
  if (state.Int("clean_shutdown") != 0 || state["boot_id"] == SqlCell()) return;
  for (const SqlRow &mark : SqlRowsOf(db, "dirty")) {
    std::optional<SqlRow> row = RowOf(db, "inodes", "id", mark.Int("inode"));
    if (!row.has_value() || !Is(mark["reason"], "mutation") ||
        row->Int("attrs_valid") != 0) {
      continue;
    }
    SqlCell key[] = {(*row)["handle_type"], (*row)["handle"]};
    bool there = false;
    for (const SqlRow &late : SqlRowsOf(db, "late_objects")) {
      if (!IsOfHandle(late, key)) continue;
      late["changed"] = int64_t{1};
      there = true;
    }
    if (there) continue;
    db.at("late_objects")
        .rows.push_back({key[0], key[1], (*row)["backing_ino"], int64_t{1},
                         state["boot_id"]});
  }
}

SqlOutcome Started(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t variant = Number(args[0]);
  int64_t version =
      SqlRowsOf(out.after, "cache_state").front().Int("schema_version");
  std::vector<SqlCells> asked;
  Verdict verdict = Judged(out.after, variant, asked);
  absl::StatusCode code = verdict == Verdict::kRefused
                              ? absl::StatusCode::kFailedPrecondition
                              : absl::StatusCode::kOk;
  out.rows = {{static_cast<int64_t>(code)}};
  out.rows.insert(out.rows.end(), asked.begin(), asked.end());
  if (verdict == Verdict::kCold) {
    if (version == kSchemaVersion) NoteChanges(out.after);
    MakeCold(out.after, RootOf(variant));
  }
  return out;
}

// The rows of cache_state a start finds: of this build's schema and of an NFS
// source but where a column says otherwise.
SqlTuple StateWith(SqlTuple columns) {
  columns.try_emplace("schema_version", int64_t{kSchemaVersion});
  columns.try_emplace("source_identity", NfsSource().Serialize());
  columns.try_emplace("boot_id", std::string(kAnotherBoot));
  columns.try_emplace("mount_id", kAnotherMount);
  return columns;
}

// Each boot and mount, this start's or not; each value of the flags, one that
// is no flag too; each kind of schema version, but for those that steps lead
// from to this build's (schema_steps_test has those); and another source.
std::vector<SqlTuple> EveryState() {
  std::string this_boot(kThisBoot);
  return {StateWith({}),
          StateWith({{"boot_id", this_boot}, {"mount_id", kThisMount}}),
          StateWith({{"boot_id", this_boot}}),
          StateWith({{"mount_id", kThisMount}}),
          StateWith({{"boot_id", SqlCell{}}, {"mount_id", SqlCell{}}}),
          StateWith({{"boot_id", SqlCell{}}, {"mount_id", kThisMount}}),
          StateWith({{"boot_id", this_boot}, {"mount_id", SqlCell{}}}),
          StateWith({{"clean_shutdown", int64_t{0}}}),
          StateWith({{"clean_shutdown", kNoFlag}}),
          StateWith({{"sync_owed", int64_t{1}}}),
          StateWith({{"sync_owed", kNoFlag}}),
          StateWith({{"schema_version", int64_t{0}}}),
          StateWith({{"schema_version", int64_t{1}}}),
          StateWith({{"schema_version", int64_t{kSchemaVersion + 1}}}),
          StateWith({{"source_identity", SourceIdentity{}.Serialize()}})};
}

// The variants of the root's identity: each number, generation, birth time and
// handle, with the row's change time; another source; and each change time.
std::vector<int64_t> RootVariants() {
  constexpr int64_t kOfTheRow = 1;
  std::vector<int64_t> variants;
  for (int64_t identity = 0; identity < ValueOf(1, kRootChangePlace);
       ++identity) {
    if (DigitOf(identity, kRootNumberPlace) <= kOfTheRow) {
      variants.push_back(identity + ValueOf(kOfTheRow, kRootChangePlace));
    }
  }
  variants.push_back(ValueOf(1, kSourcePlace));
  variants.push_back(0);
  variants.push_back(ValueOf(2, kRootChangePlace));
  return variants;
}

// A root's or an object's rows: with a birth time and a change time, with a
// change time in second 0, and with a change time but no birth time.
std::vector<SqlTuple> ChangeTuples() {
  constexpr size_t kFileTuple = 2;
  SqlTuple whole = SqlAttributeTuples().at(kFileTuple);
  whole["btime_s"] = kRowBirth.seconds;
  whole["btime_ns"] = kRowBirth.nanoseconds;
  whole["ctime_s"] = kRowChange.seconds;
  whole["ctime_ns"] = kRowChange.nanoseconds;
  SqlTuple epoch = whole;
  epoch["ctime_s"] = int64_t{0};
  SqlTuple unborn = whole;
  unborn["btime_s"] = SqlCell{};
  unborn["btime_ns"] = SqlCell{};
  return {std::move(whole), std::move(epoch), std::move(unborn)};
}

constexpr int kRowsOfARootAndTwoObjects = 4;  // and a dirty row
constexpr int kRowsOfAnotherDirectory = 3;    // the root, it, and its record

// Every object but the root has a handle, whose type is there with it: each
// statement that writes a row gives it one. The root's without one is damage
// that a start refuses.
bool ObjectsHaveHandles(const SqlDb &db) {
  SqlDb copy = db;
  return HandlesAreWhole(db) &&
         absl::c_all_of(SqlRowsOf(copy, "inodes"), [](const SqlRow &row) {
           return row.Int("id") == kRootInode || row["handle"] != SqlCell();
         });
}

std::vector<SqlEquivalent> MigrateEquivalents() {
  constexpr std::string_view kOneRow =
      "cache_state has one row, whose id is 1 (its CHECK)";
  constexpr std::string_view kThereAnyway =
      "a cache has the table it asks for; HasHeldMounts, which asks for one "
      "that may not be there, finds it";
  constexpr std::string_view kOrderUnseen =
      "a start only refuses a number out of range, whichever comes first; "
      "ListHeldMounts finds it";
  return {
      {.mutant = "SELECT 1 FROM sqlite_master WHERE type =: drop conjunct "
                 "after WHERE (type ...)",
       .reason = kThereAnyway},
      {.mutant = "SELECT 1 FROM sqlite_master WHERE type =: = -> != after name",
       .reason = kThereAnyway},
      {.mutant = "SELECT schema_version FROM cache_state W: drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT clean_shutdown FROM cache_state W: drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT sync_owed FROM cache_state WHERE : drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT source_identity FROM cache_state : drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: drop conjunct "
                 "after AND (c.id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT connection FROM held_mounts ORDER: drop ORDER BY "
                 "term connection",
       .reason = kOrderUnseen},
      {.mutant = "SELECT connection FROM held_mounts ORDER: reverse ORDER BY "
                 "term connection",
       .reason = kOrderUnseen},
      {.mutant = "SELECT backing_ino, handle_type, handle,: drop ORDER BY "
                 "term i.id",
       .reason = "SQLite reads the table in the order of its key"},
      {.mutant = "SELECT backing_ino, handle_type, handle,: LIMIT one less",
       .reason = "a scope has two objects and the limit is 16; "
                 "NfsProofTest.ACacheOfWhichNothingIsAsItWasIsRefused "
                 "(dcfs/migrate_test.cc) finds it"},
      {.mutant = "drop trigger inodes_inserted_dirty",
       .reason = "a start inserts the root's row alone, in a cold cache, "
                 "which has no dirty row; UpsertInode finds it"}};
}

SqlEntry MakeMigrateEntry() {
  absl::btree_map<std::string_view, SqlCells> plain = {
      {"inodes.handle_type", {int64_t{2}}},
      {"inodes.handle", {std::string("AB")}},
      {"inodes.backing_ino", {kSqlDerivedKey}},
      {"inodes.backing_gen", {kSqlOwnKey}},
      // What a cold root's row has as 0.
      {"inodes.xattrs_complete", {int64_t{1}}},
      {"inodes.removing_only_link", {int64_t{1}}}};
  absl::btree_map<std::string_view, SqlCells> older = plain;
  older["dentries.state"] = {std::string("present"), std::string("refused")};
  older["directories.children_complete"] = {int64_t{1}};
  older["directories.epoch"] = {int64_t{1}};
  older["inodes.attrs_valid"] = {int64_t{1}};
  absl::btree_map<std::string_view, SqlCells> identity = plain;
  identity["inodes.backing_gen"] = {int64_t{0}, kSqlOwnKey};
  absl::btree_map<std::string_view, SqlCells> stored = plain;
  stored["*.fuse_gen"] = {int64_t{1}};
  stored["inodes.fuse_gen"] = {int64_t{1}, int64_t{-1}};
  absl::btree_map<std::string_view, SqlCells> changing = plain;
  changing["late_objects.ino"] = {int64_t{1}};
  changing["late_objects.changed"] = {int64_t{0}, int64_t{1}};
  changing["late_objects.boot_id"] = {std::string("1")};
  int64_t other_change = ValueOf(2, kRootChangePlace);
  return SqlEntry{
      .name = "Migrate",
      .group = SqlGroup::kStart,
      .tables = {"inodes", "directories", "dentries", "subvolumes", "dirty",
                 "held_mounts", "late_objects", "cache_state"},
      .statements = {kSqlNoteLastRunsChanges, kSqlTableExists,
                     kSqlGetSchemaVersion, kSqlListHeldMounts,
                     kSqlGetCleanShutdown, kSqlGetSyncOwed,
                     kSqlRootStoredValues, kSqlGetSourceIdentity, kSqlRootRow,
                     kSqlRowsToTry, kSqlListTables, kSqlCreateSchemaState,
                     kSqlCreateSchemaInode, kSqlCreateSchemaDirectory},
      .arguments = "l",
      .function = RunMigrate,
      .spec = Started,
      .vary = {"dentries.state", "inodes.xattrs_complete",
               "inodes.removing_only_link"},
      // What the last run was changing, which is noted. First, as the changed
      // statements that no other scope finds would go through those.
      .first =
          SqlScopeShape{
              .id_values = {kRootInode, kFirstRowId},
              .row_tables = {"inodes", "dirty", "late_objects"},
              .rows_max = kRowsOfAnotherDirectory,
              .attribute_tuples = 1,
              .limits = {0},
              .values = changing,
              .tuples = {ChangeTuples().front()},
              // The handle of the rows of inodes, as a key.
              .name_values = {"AB"},
              .cache_states = {StateWith({}),
                               StateWith({{"clean_shutdown", int64_t{0}}}),
                               StateWith({{"clean_shutdown", int64_t{0}},
                                          {"boot_id", SqlCell{}}})}},
      // The values that a start refuses, of the root and of another row.
      .second =
          SqlScopeShape{.id_values = {kRootInode, kNoConnection},
                        .row_tables = {"inodes", "directories", "held_mounts"},
                        .rows_max = kRowsOfAnotherDirectory,
                        .attribute_tuples = 1,
                        .limits = {other_change},
                        .values = stored,
                        .cache_states = {StateWith({})}},
      .more_scopes =
          {// Whose cache it is by the root's row alone.
           SqlScopeShape{.id_values = {kRootInode},
                         .row_tables = {"inodes"},
                         .rows_max = 1,
                         .attribute_tuples = 1,
                         .limits = RootVariants(),
                         .values = identity,
                         .tuples = ChangeTuples(),
                         .cache_states = {StateWith({})}},
           // The row of cache_state.
           SqlScopeShape{.id_values = {kRootInode},
                         .row_tables = {"inodes"},
                         .rows_max = 1,
                         .attribute_tuples = 1,
                         .limits = {0, other_change},
                         .values = plain,
                         .tuples = ChangeTuples(),
                         .cache_states = EveryState()},
           // The objects that SOURCE is asked about.
           SqlScopeShape{
               .id_values = {kRootInode, kFirstRowId, kSecondRowId},
               .row_tables = {"inodes", "dirty"},
               .rows_max = kRowsOfARootAndTwoObjects,
               .attribute_tuples = 1,
               .limits = {other_change, other_change + ValueOf(1, kAnswerPlace),
                          other_change + ValueOf(2, kAnswerPlace)},
               .values = plain,
               .tuples = {ChangeTuples().at(0), ChangeTuples().at(1)},
               .fixed = {"dirty.reason"},
               .cache_states = {StateWith({})}},
           // The rows of an older schema that go, stubs and names too.
           SqlScopeShape{
               .id_values = {kRootInode, kFirstRowId},
               .row_tables = {"inodes", "dentries", "subvolumes",
                              "directories"},
               .attribute_tuples = 1,
               .names = 1,
               .limits = {0},
               .values = older,
               .tuples = {ChangeTuples().front(), ChangeTuples().back()},
               // A cold cache does not know by which ids its owners were read.
               .cache_states = {StateWith(
                   {{"schema_version", int64_t{1}},
                    {"source_id_map", std::string("a mapping")}})}}},
      .equivalent = MigrateEquivalents(),
      .precondition = ObjectsHaveHandles,
      .own_database =
          "Migrate checkpoints the write-ahead log, which SQLite "
          "refuses inside a transaction"};
}

// The entries of the start group.
std::vector<SqlEntry> MakeStartEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{.name = "HasHeldMounts",
                             .group = SqlGroup::kStart,
                             .tables = {"inodes"},
                             .statements = {kSqlTableExists},
                             .arguments = "b",
                             .function = RunHasHeldMounts,
                             .spec = WhetherATableIsThere,
                             .rows_max = 1,
                             .own_database = "Migrate, which makes the other "
                                             "entries' databases, has prepared "
                                             "the statement on theirs"});
  entries.push_back(MakeMigrateEntry());
  return entries;
}

// ---------------------------------------------------------------------------
// fsck.dcfs: what it says of a cache.

constexpr std::string_view kShownPath = "PATH";
constexpr size_t kMostNamedByFsck = 3;

// What a file of the database has, in WAL mode, which a read-only open cannot
// give it. A copy that SQLite makes is synced, for a power loss, and that took
// most of the time of this check.
absl::StatusOr<std::string> FileOf(sqlite3::Connection &db) {
  // source: https://sqlite.org/fileformat2.html#file_format_version_numbers
  constexpr size_t kVersions = 18;
  constexpr std::string_view kWal = "\2\2";
  sqlite3_int64 size = 0;
  unsigned char *image = sqlite3_serialize(db.Get(), "main", &size, 0);
  RET_CHECK(image != nullptr) << "no memory for a copy of the database";
  absl::Cleanup free_image = [&] { sqlite3_free(image); };
  std::string file(reinterpret_cast<const char *>(image),
                   static_cast<size_t>(size));
  file.replace(kVersions, kWal.size(), kWal);
  return file;
}

// CheckCacheDatabase, of a copy of the database in a file: its status, then
// its lines, which name the file as kShownPath.
absl::StatusOr<std::vector<SqlCells>> RunFsck(Context &ctx,
                                              std::span<const SqlCell> args) {
  ASSIGN_OR_RETURN(
      std::string directory,
      MakeTempDirectory(testing::TempDir(), "sql_exhaustive_fsck"));
  absl::Cleanup remove = [&] { RemoveAll(directory); };
  std::string path = absl::StrCat(directory, "/cache.db");
  // The shutdown scopes generate ids from 2. Run them both as they are and with
  // a root, which only the copy has. The root scope supplies its own.
  RETURN_IF_ERROR(ctx.db.ExecScript("SAVEPOINT root"));
  if (Number(args[0]) != 0) {
    RETURN_IF_ERROR(ctx.db.ExecScript(
        "INSERT INTO inodes (id, backing_ino, backing_gen, fuse_gen) "
        "VALUES (1, 1, 0, 0)"));
  }
  ASSIGN_OR_RETURN(std::string file, FileOf(ctx.db));
  RETURN_IF_ERROR(ctx.db.ExecScript("ROLLBACK TO root; RELEASE root"));
  RETURN_IF_ERROR(WriteStringToFile(path, file));
  CacheReport report = CheckCacheDatabase(path, FsckMode::kReport);
  std::vector<SqlCells> rows = {{int64_t{report.status}}};
  for (const std::string &line : report.lines) {
    rows.push_back({absl::StrReplaceAll(line, {{path, kShownPath}})});
  }
  return rows;
}

// The values dcfs writes in a column that holds a flag, or one of a few.
struct FewValues {
  std::string_view table;
  std::string_view key;
  std::string_view column;
  std::vector<SqlCell> values = {};
};

constexpr int64_t kMostNeeds = 3;  // the greatest value of dirty.needs

// The columns in the order fsck.dcfs names them.
std::vector<FewValues> ColumnsOfFewValues() {
  auto flag = [](std::string_view table, std::string_view key,
                 std::string_view column) {
    return FewValues{.table = table,
                     .key = key,
                     .column = column,
                     .values = {int64_t{0}, int64_t{1}}};
  };
  FewValues needs{.table = "dirty", .key = "inode", .column = "needs"};
  for (int64_t value = 0; value <= kMostNeeds; ++value) {
    needs.values.emplace_back(value);
  }
  return {flag("dirty", "inode", "carried"),
          FewValues{.table = "dirty",
                    .key = "inode",
                    .column = "reason",
                    .values = {std::string("mutation"), std::string("atime"),
                               std::string("store")}},
          std::move(needs),
          flag("held_inodes", "inode", "copied"),
          flag("held_inodes", "inode", "written"),
          flag("xattrs", "inode", "recorded"),
          flag("inodes", "id", "attrs_valid"),
          flag("inodes", "id", "xattrs_complete"),
          flag("directories", "inode", "children_complete"),
          flag("cache_state", "id", "clean_shutdown"),
          flag("cache_state", "id", "sync_owed")};
}

// The damaged values, in the order of the columns and then of the keys.
std::vector<std::string> DamagedValues(SqlDb &db) {
  std::vector<std::string> damaged;
  for (const FewValues &few : ColumnsOfFewValues()) {
    absl::btree_map<int64_t, std::string> of_column;
    for (const SqlRow &row : SqlRowsOf(db, few.table)) {
      const SqlCell &value = row[few.column];
      if (!absl::c_linear_search(few.values, value)) {
        const std::string *text = std::get_if<std::string>(&value);
        of_column[row.Int(few.key)] = absl::StrCat(
            few.table, ".", few.column, " of row ", row.Int(few.key), " is ",
            text != nullptr ? *text : absl::StrCat(row.Int(few.column)));
      }
    }
    for (const auto &[id, line] : of_column) {
      damaged.push_back(line);
    }
  }
  return damaged;
}

// Where a lower layer's Status is itself what fsck.dcfs answers, its message
// is the text of the finding.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

// What damages the cache, a clause; empty if nothing does.
std::string DamageOf(SqlDb &db, const SqlRow &state, bool has_root) {
  if (state.Int("schema_version") < 1) {
    return absl::StrCat("holds schema version ", state.Int("schema_version"),
                        ", which dcfs never writes");
  }
  std::vector<std::string> damaged = DamagedValues(db);
  if (!damaged.empty()) {
    damaged.resize(std::min(damaged.size(), kMostNamedByFsck));
    return absl::StrCat("holds a flag dcfs never writes: ",
                        absl::StrJoin(damaged, ", "));
  }
  absl::Status source =
      SourceIdentity::Parse(std::get<std::string>(state["source_identity"]))
          .status();
  if (!source.ok()) {
    return absl::StrCat("the source's identity is unreadable: ",
                        StatusToString(source));
  }
  int64_t writers = SqlCount(db, "held_inodes", [&](const SqlRow &held) {
    std::optional<SqlRow> dirty =
        RowOf(db, "dirty", "inode", held.Int("inode"));
    return held.Int("written") == 0 && dirty.has_value() &&
           Is((*dirty)["reason"], "mutation");
  });
  if (state.Int("clean_shutdown") == 1 && writers > 0) {
    return absl::StrCat(
        "marks a clean shutdown with ", writers,
        " files held open for writing (a clean stop leaves none)");
  }
  if (has_root) return "";
  std::optional<SqlRow> root = RowOf(db, "inodes", "id", kRootInode);
  if (!root.has_value()) {
    return "stored values unreadable: Corrupt cache: root inode (id 1) is "
           "missing";
  }
  if (root->Int("fuse_gen") < 0) {
    return "stored values unreadable: column fuse_gen: -1 is out of range";
  }
  if (root->Int("attrs_valid") == 1 &&
      !std::holds_alternative<std::monostate>((*root)["ctime_s"]) &&
      root->Int("ctime_ns") < 0) {
    return "stored values unreadable: tv_nsec -1 is not in [0, 1e9)";
  }
  return "";
}

SqlOutcome WhatFsckSays(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  SqlRow state = SqlRowsOf(out.after, "cache_state").front();
  int64_t version = state.Int("schema_version");
  std::string cache = absl::StrCat("the cache database ", kShownPath);
  if (version > kSchemaVersion) {
    out.rows = {
        {int64_t{kFsckUncorrected}},
        {absl::StrCat(cache, " has schema version ", version,
                      ", newer than the ", kSchemaVersion,
                      " this dcfs knows: it was written by a newer dcfs and "
                      "is not corrupt; use that dcfs; otherwise ",
                      DeleteDatabaseAdvice(kShownPath))}};
    return out;
  }
  std::string clean = absl::StrCat("cache database ", kShownPath, ": clean");
  if (version >= 1 && version < kSchemaVersion) {
    out.rows = {{int64_t{kFsckOk}},
                {absl::StrCat("the cache database has schema version ", version,
                              ", older than this dcfs's ", kSchemaVersion,
                              ": the next mount starts it cold")},
                {clean}};
    return out;
  }
  std::string damage = DamageOf(out.after, state, Number(args[0]) != 0);
  if (!damage.empty()) {
    if (!SqlRowsOf(out.after, "held_mounts").empty()) {
      out.rows = {{int64_t{kFsckOperational}},
                  {absl::StrCat(cache,
                                " is not deleted: it holds records of "
                                "earlier mounts or hidden names; ",
                                damage)}};
      return out;
    }
    out.rows = {{int64_t{kFsckUncorrected}},
                {absl::StrCat(cache, " is corrupt (", damage, "); ",
                              kUnmountBeforeDeleting,
                              ", then fsck -y (or -a) deletes it, and the "
                              "next mount starts cold")}};
    return out;
  }
  out.rows = {{int64_t{kFsckOk}}};
  size_t dirty = SqlRowsOf(out.after, "dirty").size();
  if (dirty > 0) {
    out.rows.push_back(
        {state.Int("clean_shutdown") == 1
             ? absl::StrCat("the last run stopped cleanly with ", dirty,
                            " dirty entries, which the next mount carries or "
                            "recovers by itself")
             : absl::StrCat("the last run did not end cleanly: ", dirty,
                            " dirty entries, which the next mount recovers "
                            "by itself")});
  }
  out.rows.push_back({clean});
  return out;
}

std::vector<SqlEquivalent> FsckEquivalents() {
  constexpr std::string_view kOneRow =
      "cache_state has one row, whose id is 1 (its CHECK)";
  constexpr std::string_view kCounted =
      "fsck.dcfs only counts them; HeldMutationRows finds it";
  constexpr std::string_view kOrder =
      "fsck checks connection numbers in any order; ListHeldMounts finds it";
  constexpr std::string_view kFlags =
      "fsck checks every children_complete before reading the root; "
      "Migrate checks the join";
  constexpr std::string_view kIdentity =
      "only the comparison with SOURCE uses the identity, dirty bit and "
      "mount id; Migrate checks them";
  return {
      {.mutant = "SELECT schema_version FROM cache_state W: drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT connection FROM held_mounts ORDER: drop ORDER BY term "
                 "connection",
       .reason = kOrder},
      {.mutant = "SELECT connection FROM held_mounts ORDER: reverse ORDER BY "
                 "term connection",
       .reason = kOrder},
      {.mutant = "SELECT sync_owed FROM cache_state WHERE : drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT i.fuse_gen, d.children_complete F: drop conjunct "
                 "after ON (d.inode ...)",
       .reason = kFlags},
      {.mutant =
           "SELECT i.fuse_gen, d.children_complete F: = -> != after d.inode",
       .reason = kFlags},
      {.mutant = "SELECT i.fuse_gen, d.children_complete F: selects inode for "
                 "children_complete",
       .reason = "the root inode is 1, a valid flag"},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: drop conjunct "
                 "after WHERE (inode ...)",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: drop conjunct "
                 "after AND (c.id ...)",
       .reason = kOneRow},
      {.mutant =
           "SELECT backing_ino, backing_gen, handle_: = -> != after inode",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: inode 1 -> 0",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: selects "
                 "backing_gen for backing_ino",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: selects "
                 "backing_ino for backing_gen",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: selects fuse_gen "
                 "for backing_gen",
       .reason = kIdentity},
      {.mutant = "SELECT backing_ino, backing_gen, handle_: selects sync_owed "
                 "for mount_id",
       .reason = kIdentity},
      {.mutant = "SELECT clean_shutdown FROM cache_state W: drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT source_identity FROM cache_state : drop conjunct "
                 "after WHERE (id ...)",
       .reason = kOneRow},
      {.mutant = "SELECT h.inode FROM held_inodes AS h JOI: drop ORDER BY "
                 "term h.inode",
       .reason = kCounted},
      {.mutant = "SELECT h.inode FROM held_inodes AS h JOI: reverse ORDER "
                 "BY term h.inode",
       .reason = kCounted}};
}

// The entry of the fsck group. Its databases break the rules (CHECK) of the
// flags' columns, as a damaged file does.
SqlEntry MakeFsckEntry() {
  using Values = absl::btree_map<std::string_view, SqlCells>;
  constexpr int kRowsOfTwoHeldFiles = 5;  // two objects, two held, one dirty
  constexpr int kRowsOfAnObject = 3;      // itself, its record and an xattr
  SqlCells good = {int64_t{0}};
  SqlCells any = {int64_t{0}, int64_t{1}, kNoFlag};
  SqlCells all_reasons = {std::string("mutation"), std::string("atime"),
                          std::string("store"), std::string("another")};
  Values whole = {{"dirty.carried", good},
                  {"dirty.needs", good},
                  {"held_inodes.copied", good},
                  {"held_inodes.written", good},
                  {"xattrs.recorded", good},
                  {"inodes.attrs_valid", good},
                  {"inodes.xattrs_complete", good},
                  {"directories.children_complete", good},
                  {"inodes.backing_ino", {kSqlOwnKey}}};
  Values one_dirty = whole;
  Values roots = whole;
  roots["inodes.fuse_gen"] = {int64_t{1}, int64_t{-1}};
  roots["inodes.attrs_valid"] = {int64_t{0}, int64_t{1}};
  roots["directories.epoch"] = {int64_t{2}};
  SqlTuple bad_time = SqlAttributeTuples().front();
  bad_time["ctime_s"] = int64_t{1};
  bad_time["ctime_ns"] = int64_t{-1};
  bad_time["btime_ns"] = int64_t{-2};
  one_dirty["dirty.carried"] = any;
  one_dirty["dirty.reason"] = all_reasons;
  one_dirty["dirty.needs"] = {int64_t{0}, int64_t{1}, int64_t{2}, kMostNeeds,
                              kMostNeeds + 1};
  Values two_dirty = whole;
  two_dirty["dirty.carried"] = {int64_t{0}, kNoFlag};
  two_dirty["dirty.reason"] = {std::string("mutation"), std::string("another")};
  two_dirty["dirty.needs"] = {int64_t{0}, kMostNeeds + 1};
  Values objects = whole;
  objects["xattrs.recorded"] = any;
  objects["inodes.attrs_valid"] = any;
  objects["inodes.xattrs_complete"] = any;
  objects["directories.children_complete"] = any;
  Values held = whole;
  held["held_inodes.copied"] = any;
  held["held_inodes.written"] = any;
  Values writers = whole;
  writers["held_inodes.written"] = {int64_t{0}, int64_t{1}};
  writers["dirty.reason"] = {std::string("mutation"), std::string("atime")};
  auto state = [](SqlTuple columns) {
    columns.try_emplace("clean_shutdown", int64_t{1});
    return StateWith(std::move(columns));
  };
  SqlTuple clean = state({});
  SqlTuple killed = state({{"clean_shutdown", int64_t{0}}});
  std::vector<SqlTuple> states = {
      clean,
      killed,
      state({{"clean_shutdown", kNoFlag}}),
      state({{"sync_owed", int64_t{0}}}),
      state({{"sync_owed", int64_t{1}}}),
      state({{"sync_owed", kNoFlag}}),
      state({{"last_placeholder_id", kFirstRowId}}),
      state({{"schema_version", int64_t{0}}}),
      state({{"schema_version", int64_t{1}}}),
      state({{"schema_version", int64_t{kSchemaVersion + 1}}}),
      state({{"source_identity", std::string("none")}})};
  return SqlEntry{
      .name = "CheckCacheDatabase",
      .group = SqlGroup::kFsck,
      .tables = {"inodes", "directories", "xattrs", "dirty", "held_inodes",
                 "cache_state"},
      .statements = {kSqlFsckDamagedFlags, kSqlGetSchemaVersion,
                     kSqlGetCleanShutdown, kSqlGetSourceIdentity,
                     kSqlCountDirty, kSqlHeldMutationRows, kSqlListHeldMounts,
                     kSqlGetSyncOwed, kSqlRootStoredValues, kSqlRootRow,
                     kSqlFsckOnlyRecords},
      .arguments = "d",
      .function = RunFsck,
      .spec = WhatFsckSays,
      .first = SqlScopeShape{.id_values = {kFirstRowId},
                             .row_tables = {"dirty"},
                             .rows_max = 1,
                             .attribute_tuples = 1,
                             .values = one_dirty,
                             .cache_states = {clean}},
      // The first findings of more, and the order they are named in.
      .second = SqlScopeShape{.id_values = {kFirstRowId, kNoConnection},
                              .row_tables = {"dirty"},
                              .rows_max = 2,
                              .attribute_tuples = 1,
                              .values = two_dirty,
                              .cache_states = {killed}},
      .more_scopes =
          {// The root and another inode, each with bad values the other
           // may lack. A change time counts only with valid attributes.
           SqlScopeShape{.id_values = {kRootInode, kFirstRowId},
                         .row_tables = {"inodes", "directories"},
                         .rows_max = 2,
                         .attribute_tuples = 1,
                         .values = roots,
                         .tuples = {bad_time},
                         .arguments = "f",
                         .cache_states = {clean}},
           // A missing root with a connection the cache alone knows.
           SqlScopeShape{.id_values = {kFirstRowId},
                         .row_tables = {"held_mounts"},
                         .rows_max = 1,
                         .attribute_tuples = 1,
                         .values = whole,
                         .cache_states = {clean}},
           // The flags of an object.
           SqlScopeShape{.id_values = {kFirstRowId},
                         .row_tables = {"inodes", "directories", "xattrs"},
                         .rows_max = kRowsOfAnObject,
                         .attribute_tuples = 1,
                         .names = 1,
                         .values = objects,
                         .cache_states = {clean}},
           SqlScopeShape{.id_values = {kFirstRowId},
                         .row_tables = {"inodes", "held_inodes"},
                         .rows_max = 2,
                         .attribute_tuples = 1,
                         .values = held,
                         .cache_states = {clean}},
           // The writers a clean stop leaves none of.
           SqlScopeShape{.id_values = {kFirstRowId, kNoConnection},
                         .row_tables = {"inodes", "held_inodes", "dirty"},
                         .rows_max = kRowsOfTwoHeldFiles,
                         .attribute_tuples = 1,
                         .values = writers,
                         .cache_states = {clean, killed}},
           // The row of cache_state.
           SqlScopeShape{.id_values = {kFirstRowId},
                         .row_tables = {"dirty"},
                         .rows_max = 1,
                         .attribute_tuples = 1,
                         .values = whole,
                         .cache_states = states}},
      .equivalent = FsckEquivalents(),
      .pragmas = "PRAGMA ignore_check_constraints = ON",
      .own_database =
          "its scopes give cache_state rows, and a shared "
          "database has one"};
}

}  // namespace

std::vector<SqlEntry> SqlMakeEntries() {
  std::vector<SqlEntry> entries = MakeEntries();
  for (SqlEntry &entry : MakeDirtyEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeSweepEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeFailureEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeLinkEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeStartEntries()) {
    entries.push_back(std::move(entry));
  }
  entries.push_back(MakeFsckEntry());
  for (SqlEntry &entry : MakeXattrEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeHeldMountEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeHiddenNameEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeXattrWriteEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeIdentityEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeNameEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeStubEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeUpsertEntries()) {
    entries.push_back(std::move(entry));
  }
  entries.push_back(MakeUpsertRootEntry(/*times=*/true));
  entries.push_back(MakeUpsertRootEntry(/*times=*/false));
  for (SqlEntry &entry : MakeInodeRowEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeMarkEntries()) {
    entries.push_back(std::move(entry));
  }
  return entries;
}

const std::vector<SqlEntry> &SqlEntries() {
  static const absl::NoDestructor<std::vector<SqlEntry>> kEntries(
      SqlMakeEntries());
  return *kEntries;
}

}  // namespace dcfs
