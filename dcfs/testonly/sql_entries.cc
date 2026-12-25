// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that have an exhaustive test (sql_exhaustive.h): each with the
// statements it prepares, its arguments, the function itself and what it
// does, as a plain function of the database before. The scope, the
// mutants and the comparison are derived (sql_exhaustive.cc).
#include <linux/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {
namespace {

// Two directories (an inode and a record each) with a name each, made in the
// other order: what shows the ORDER BY on the directory.
constexpr int kRowsToShowAnOrder = 6;
constexpr int kRowsForTwoStubs = 6;
// A directory, a name's inode below it, and one below that.
constexpr int kIdsForADepthOfTwo = 3;

int64_t Number(const SqlCell &cell) { return std::get<int64_t>(cell); }

const std::string &Text(const SqlCell &cell) {
  return std::get<std::string>(cell);
}

bool Is(const SqlCell &cell, std::string_view text) {
  const std::string *s = std::get_if<std::string>(&cell);
  return s != nullptr && *s == text;
}

// IsDirComplete: no row, or a flag of 0, is "not complete"; a flag of 1 is
// complete unless a name of the directory is unknown; any other flag is
// damaged, which the function refuses.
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
                          Is(row["state"], "unknown");
                 }) > 0;
  out.code = flag == 0 || flag == 1 ? absl::StatusCode::kOk
                                    : absl::StatusCode::kInvalidArgument;
  out.rows = {{int64_t{flag == 1 && !unknown}}};
  return out;
}

// ListUnknownNamesInListings: the unknown names of the directories whose
// listing is complete, by directory and then in the order they were made.
SqlOutcome UnknownNamesOfCompleteListings(const SqlDb &db,
                                          std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> complete;
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("children_complete") == 1) {
      complete.insert(row.Int("inode"));
    }
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (Is(row["state"], "unknown") && complete.contains(row.Int("parent"))) {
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

// DeleteInode: NotFound if there is no row. Else the row goes, the names that
// led to it become unknown, and everything that hangs off it goes: its names,
// its directory record, symlink target, xattrs, hold, and its stub rows, each
// of which is counted once.
bool RemoveInode(SqlDb &after, int64_t id) {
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

// The inodes below a directory: the least set, without the directory, that
// holds every inode a present name of the directory or of a member leads to.
// Found as a fixpoint: add what a present name of the set leads to, until
// nothing is added.
absl::btree_set<int64_t> InodesBelow(SqlDb &db, int64_t dir) {
  absl::btree_set<int64_t> set = {dir};
  for (bool grew = true; grew;) {
    grew = false;
    for (const SqlRow &row : SqlRowsOf(db, "dentries")) {
      const int64_t *inode = std::get_if<int64_t>(&row["inode"]);
      bool from_set = set.contains(row.Int("parent"));
      if (from_set && Is(row["state"], "present") && inode != nullptr) {
        grew = set.insert(*inode).second || grew;
      }
    }
  }
  set.erase(dir);
  return set;
}

// ForgetBelow: every inode below the directory goes as DeleteInode has it, then
// the directory's own names (a stub with each refused or unknown one, counted)
// and its listing is incomplete, a generation on. It returns how many inodes
// went and how many names of the directory there were.
SqlOutcome WithoutWhatIsBelow(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t dir = Number(args[0]);
  absl::btree_set<int64_t> below = InodesBelow(out.after, dir);
  auto own = [&](const SqlRow &row) { return row.Int("parent") == dir; };
  int64_t names = SqlCount(out.after, "dentries", own);
  for (int64_t id : below) {
    RemoveInode(out.after, id);
  }
  SqlEraseIf(out.after, "dentries", own);
  CountDropped(out.after, SqlEraseIf(out.after, "subvolumes", own));
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    if (row.Int("inode") == dir) {
      row["children_complete"] = int64_t{0};
      row["epoch"] = row.Int("epoch") + 1;
    }
  }
  out.rows = {{static_cast<int64_t>(below.size()) + names}};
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
// The rows of two held inodes with a dirty row of a mutation each: the row of
// inodes, of held_inodes and of dirty, of both.
constexpr int kRowsOfTwoHeldMutations = 6;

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

constexpr std::array<std::string_view, 2> kOldestReasons = {"mutation",
                                                            "atime"};

// The ids of a set of inodes as the 'm' argument writes it.
std::vector<int64_t> KeptInodes(std::string_view ids) {
  std::vector<int64_t> kept;
  for (std::string_view id : absl::StrSplit(ids, ',', absl::SkipEmpty())) {
    int64_t value = 0;
    if (absl::SimpleAtoi(id, &value)) {
      kept.push_back(value);
    }
  }
  return kept;
}

// FindOldestDirty: of each reason, the seq of the oldest row a sync point may
// clear (not a failed one, not one of a kept inode) past the bound of the
// reason; 0 if there is none. The statement looks at the oldest rows only as
// many as the inodes kept, and one more: the answer is the same.
SqlOutcome OldestClearable(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  std::vector<int64_t> kept = KeptInodes(std::get<std::string>(args[2]));
  SqlCells oldest;
  for (size_t reason = 0; reason < kOldestReasons.size(); ++reason) {
    int64_t bound = std::get<int64_t>(args[reason]);
    int64_t seq = 0;
    for (const SqlRow &row : SqlRowsOf(out.after, "dirty")) {
      bool clearable = Is(row["reason"], kOldestReasons[reason]) &&
                       row.Int("needs") < kNeedsStays &&
                       row.Int("seq") > bound &&
                       !absl::c_linear_search(kept, row.Int("inode"));
      if (clearable && (seq == 0 || row.Int("seq") < seq)) {
        seq = row.Int("seq");
      }
    }
    oldest.emplace_back(seq);
  }
  out.rows.push_back(std::move(oldest));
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

// Of the rows a limit shows: one is enough to show that it cuts, and that
// the smallest id comes first.
constexpr int64_t kLimit = 1;
// A directory, an inode to be named below it, and one more for a limit to cut.
constexpr int kIdsForALimit = 3;
constexpr int kRowsToShowALimit = 4;
// The root and one inode below it.
constexpr int64_t kSecondInode = 2;
constexpr int64_t kThirdInode = 3;
// Three inodes and two names.
constexpr int kRowsForThreeInodes = 5;
// Two connection numbers (the minors of two mounts' devices), and one that is
// no number of a uint32.
constexpr int64_t kFirstConnection = 2;
constexpr int64_t kSecondConnection = 3;
constexpr int64_t kNoConnection = (int64_t{1} << 32) + 2;

// Whether some present name leads to the inode.
bool IsNamed(SqlDb &db, int64_t id) {
  return SqlCount(db, "dentries", [&](const SqlRow &row) {
           return row["inode"] == SqlCell(id);
         }) > 0;
}

// Whether the directory has a name of unknown state.
bool HasUnknownName(SqlDb &db, int64_t dir) {
  return SqlCount(db, "dentries", [&](const SqlRow &row) {
           return row.Int("parent") == dir && Is(row["state"], "unknown");
         }) > 0;
}

// OnlyLinkRemoved: NotFound if the inode has no row; else whether a removal's
// phase 1 found the name it removes to be the only link (removing_only_link
// set) and no name of the inode is known since.
SqlOutcome WhetherOnlyLinkRemoved(const SqlDb &db,
                                  std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  bool found = false;
  bool removing = false;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("id") == id) {
      found = true;
      removing = row.Int("removing_only_link") > 0;
    }
  }
  if (!found) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  out.rows = {{int64_t{removing && !IsNamed(out.after, id)}}};
  return out;
}

// ForgetEveryRemoval: no row says OnlyLinkRemoved any more: every mark is
// cleared, nothing else changes.
SqlOutcome WithoutRemovalMarks(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    if (row.Int("removing_only_link") > 0) {
      row["removing_only_link"] = int64_t{0};
    }
  }
  return out;
}

// What the function says of a directory's flag `children_complete`: the cache
// reads any other flag than 0 as a listing that is complete, where
// IsDirComplete refuses it as damaged; until the next schema step's CHECK
// (children_complete IN (0, 1)), F3078.
bool IsListedWhole(int64_t flag) { return flag != 0; }

// IsTreeKnownWhole: whether every directory that has a name (the root has
// none) is listed whole, with no name in it unknown.
SqlOutcome WhetherTreeKnownWhole(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  bool whole = true;
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    int64_t dir = row.Int("inode");
    bool has_name = dir == kRootInode || IsNamed(out.after, dir);
    bool listed = IsListedWhole(row.Int("children_complete")) &&
                  !HasUnknownName(out.after, dir);
    whole = whole && (!has_name || listed);
  }
  out.rows = {{int64_t{whole}}};
  return out;
}

// ListForgottenListings: the directories, at most `limit`, in inode order,
// whose listing is not complete and which a recovery forgot once (epoch above
// 0) or hold a name in it that is unknown. (None is closed: CloseOnly.)
SqlOutcome ForgottenListings(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> forgotten;
  for (const SqlRow &row : SqlRowsOf(out.after, "directories")) {
    int64_t dir = row.Int("inode");
    if (!IsListedWhole(row.Int("children_complete")) &&
        (row.Int("epoch") > 0 || HasUnknownName(out.after, dir))) {
      forgotten.insert(dir);
    }
  }
  for (int64_t dir : forgotten) {
    if (static_cast<int64_t>(out.rows.size()) < kLimit) {
      out.rows.push_back({dir});
    }
  }
  return out;
}

// ListNamelessRows: the rows after `after`, at most `limit`, in inode order,
// that no name holds and no program had open when a run ended (held_inodes).
SqlOutcome NamelessRows(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  absl::btree_set<int64_t> nameless;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    int64_t id = row.Int("id");
    bool held = SqlCount(out.after, "held_inodes", [&](const SqlRow &h) {
                  return h.Int("inode") == id;
                }) > 0;
    if (id > Number(args[0]) && !IsNamed(out.after, id) && !held) {
      nameless.insert(id);
    }
  }
  for (int64_t id : nameless) {
    if (static_cast<int64_t>(out.rows.size()) < kLimit) {
      out.rows.push_back({id});
    }
  }
  return out;
}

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

// HasNamelessRow: whether any row but the root's has no name.
SqlOutcome WhetherARowIsNameless(const SqlDb &db, std::span<const SqlCell>) {
  SqlOutcome out{.after = db};
  bool any = false;
  for (const SqlRow &row : SqlRowsOf(out.after, "inodes")) {
    any = any ||
          (row.Int("id") != kRootInode && !IsNamed(out.after, row.Int("id")));
  }
  out.rows = {{int64_t{any}}};
  return out;
}

// Where HasNamelessRow is asked (after InitRoot) the root has its row, and no
// name leads to it.
bool HasTheRootAlone(const SqlDb &db) {
  bool row = std::ranges::any_of(db.at("inodes").rows, [](const SqlCells &r) {
    return r.front() == SqlCell(kRootInode);
  });
  bool named = std::ranges::any_of(
      db.at("dentries").rows,
      [](const SqlCells &r) { return r.back() == SqlCell(kRootInode); });
  return row && !named;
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

std::vector<SqlEntry> MakeEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "IsDirComplete",
      .tables = {"directories", "dentries"},
      .statements = {kSqlIsDirComplete},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool complete, IsDirComplete(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{complete}}};
      },
      .spec = WhetherDirComplete});
  entries.push_back(SqlEntry{
      .name = "ListUnknownNamesInListings",
      .tables = {"dentries", "directories"},
      .statements = {kSqlUnknownNamesInListings},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<NamedIn> names,
                         ListUnknownNamesInListings(ctx));
        std::vector<SqlCells> rows;
        rows.reserve(names.size());
        for (NamedIn &n : names) {
          rows.push_back({n.parent, std::move(n.name)});
        }
        return rows;
      },
      .spec = UnknownNamesOfCompleteListings,
      // (Five rows leave two mutants of the ORDER BY unfound.)
      .rows_max = kRowsToShowAnOrder,
      .equivalent = {{.mutant =
                          "SELECT d.parent, d.name FROM dentries AS: drop "
                          "ORDER BY term d.rowid",
                      .reason = "the partial index on unknown names lists a "
                                "directory's names in the order they were "
                                "made"}}});
  entries.push_back(SqlEntry{
      .name = "DeleteInode",
      .tables = {"inodes", "dentries", "subvolumes", "directories", "symlinks",
                 "xattrs", "held_inodes", "cache_state"},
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
      .name = "ForgetBelow",
      .tables = {"dentries", "subvolumes", "directories", "inodes",
                 "cache_state"},
      .statements = {kSqlSelectDentriesInParent, kSqlRequireInode,
                     kSqlDeleteInode, kSqlDeleteDentriesOfParent,
                     kSqlMarkIncomplete},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(int64_t forgotten, ForgetBelow(ctx, Number(args[0])));
        return std::vector<SqlCells>{{forgotten}};
      },
      .spec = WithoutWhatIsBelow,
      // Six rows: two inodes, each with a refused name and its stub, which
      // is what shows the trigger's delete of a stub is of its own name's.
      .rows_max = kRowsForTwoStubs,
      // A present xattr (which the delete of an inode takes with it) has a
      // value, by a CHECK.
      .vary = {"xattrs.value"},
      // Three inodes, and rows in them and their names only: a walk of depth
      // two, and a name from another directory to an inode below.
      .second = SqlScopeShape{.ids = kIdsForADepthOfTwo,
                              .row_tables = {"inodes", "dentries"},
                              .rows_max = kRowsForTwoStubs},
      .equivalent = {
          {.mutant = "drop trigger dentries_unrefused",
           .reason = "its WHEN wants a name going to present or absent; "
                     "nothing here does"},
          {.mutant = "drop ON DELETE CASCADE of subvolumes",
           .reason = "the trigger dentries_refused_deleted removes the stubs "
                     "of the names that go with the inode, and no stub is "
                     "left without a name (the invariant rules)"},
          {.mutant = "SELECT 1 FROM inodes WHERE id = ?: = -> != after id",
           .reason = "an inode below the directory has the directory's own "
                     "row beside it, so some row is other than its own"}}});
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
      .name = "FindOldestDirty",
      .group = SqlGroup::kDirty,
      .tables = {"dirty"},
      .statements = {kSqlOldestDirty},
      // The bounds of the mutation rows and of the atime rows, and the
      // inodes kept (held for a dead connection).
      .arguments = "bbm",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        std::vector<int64_t> kept = KeptInodes(std::get<std::string>(args[2]));
        ctx.dead_held.clear();
        ctx.dead_held.insert(kept.begin(), kept.end());
        ASSIGN_OR_RETURN(
            OldestDirty oldest,
            FindOldestDirty(
                ctx,
                {.mutation = static_cast<uint64_t>(std::get<int64_t>(args[0])),
                 .atime = static_cast<uint64_t>(std::get<int64_t>(args[1]))}));
        return std::vector<SqlCells>{{static_cast<int64_t>(oldest.mutation),
                                      static_cast<int64_t>(oldest.atime)}};
      },
      .spec = OldestClearable});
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
  entries.push_back(
      SqlEntry{.name = "XattrsRecordedWhole",
               .group = SqlGroup::kXattrs,
               .tables = {"inodes", "xattrs"},
               .statements = {kSqlXattrsRecordedWhole},
               .arguments = "i",
               .function = [](Context &ctx, std::span<const SqlCell> args)
                   -> absl::StatusOr<std::vector<SqlCells>> {
                 return std::vector<SqlCells>{
                     {int64_t{XattrsRecordedWhole(ctx, Number(args[0]))}}};
               },
               .spec = SetRecordedWhole,
               // A present name has a value, by a CHECK.
               .vary = {"xattrs.value"},
               // One name is the capability xattr, which the statement tells
               // from the others.
               .names = {kCapabilityXattr, "user.b"}});
  return entries;
}

// The entries of the forgotten group: what the cache has lost track of.

std::vector<SqlEntry> MakeForgottenEntries() {
  std::vector<SqlEntry> entries;
  entries.push_back(SqlEntry{
      .name = "OnlyLinkRemoved",
      .group = SqlGroup::kForgotten,
      .tables = {"inodes", "dentries"},
      .statements = {kSqlOnlyLinkRemoved},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool only, OnlyLinkRemoved(ctx, Number(args[0])));
        return std::vector<SqlCells>{{int64_t{only}}};
      },
      .spec = WhetherOnlyLinkRemoved,
      // A name that leads nowhere (refused, unknown) has no inode, by a
      // CHECK of its state.
      .vary = {"dentries.state"}});
  entries.push_back(SqlEntry{
      .name = "ForgetEveryRemoval",
      .group = SqlGroup::kForgotten,
      .tables = {"inodes"},
      .statements = {kSqlForgetEveryRemoval},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        RETURN_IF_ERROR(ForgetEveryRemoval(ctx));
        return std::vector<SqlCells>{};
      },
      .spec = WithoutRemovalMarks,
      .equivalent = {
          {.mutant = "UPDATE inodes SET removing_only_link = 0: drop conjunct "
                     "after WHERE (removing_only_link ...)",
           .reason = "the rows it would add are the ones that are 0 already, "
                     "and are set to 0"},
          {.mutant = "UPDATE inodes SET removing_only_link = 0: > -> >= "
                     "after removing_only_link",
           .reason = "the rows it would add are the ones that are 0 already, "
                     "and are set to 0"}}});
  entries.push_back(SqlEntry{
      .name = "IsTreeKnownWhole",
      .group = SqlGroup::kForgotten,
      .tables = {"directories", "dentries"},
      .statements = {kSqlUnlistedDirectory},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool whole, IsTreeKnownWhole(ctx));
        return std::vector<SqlCells>{{int64_t{whole}}};
      },
      .spec = WhetherTreeKnownWhole,
      // The root is a directory with no name: its id is among the scope's.
      .ids = {kRootInode, kSecondInode}});
  entries.push_back(SqlEntry{
      .name = "ListForgottenListings",
      .group = SqlGroup::kForgotten,
      .tables = {"directories", "dentries"},
      .statements = {kSqlForgottenListings},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<InodeId> dirs,
                         ListForgottenListings(ctx, kLimit));
        std::vector<SqlCells> rows;
        rows.reserve(dirs.size());
        for (InodeId dir : dirs) {
          rows.push_back({int64_t{dir}});
        }
        return rows;
      },
      .spec = ForgottenListings,
      .equivalent = {
          {.mutant = "SELECT r.inode FROM directories AS r WHE: drop ORDER BY "
                     "term r.inode",
           .reason = "the plan walks the table in inode order, its rowid"}}});
  entries.push_back(SqlEntry{
      .name = "ListNamelessRows",
      .group = SqlGroup::kForgotten,
      .tables = {"inodes", "dentries", "held_inodes"},
      .statements = {kSqlNamelessRows},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(std::vector<InodeId> ids,
                         ListNamelessRows(ctx, Number(args[0]), kLimit));
        std::vector<SqlCells> rows;
        rows.reserve(ids.size());
        for (InodeId id : ids) {
          rows.push_back({int64_t{id}});
        }
        return rows;
      },
      .spec = NamelessRows,
      // A name that leads nowhere (refused, unknown) has no inode, by a
      // CHECK of its state.
      .vary = {"dentries.state"},
      // Three inodes, and rows in them, their names and holds only: the
      // limit cuts a list of two.
      .second =
          SqlScopeShape{.ids = kIdsForALimit,
                        .row_tables = {"inodes", "dentries", "held_inodes"},
                        .rows_max = kRowsToShowALimit},
      .equivalent = {
          {.mutant = "SELECT i.id FROM inodes AS i WHERE i.id : drop ORDER BY "
                     "term i.id",
           .reason = "the plan walks the table in inode order, its rowid"},
          {.mutant = "SELECT i.id FROM inodes AS i WHERE i.id : selects "
                     "backing_ino for id",
           .reason = "the scope gives backing_ino the row's own id "
                     "(sql_values.cc), so the two columns are one: a second "
                     "value of backing_ino would tell them"}}});
  entries.push_back(SqlEntry{
      .name = "HasNamelessRow",
      .group = SqlGroup::kForgotten,
      .tables = {"inodes", "dentries"},
      .statements = {kSqlCountNameless},
      .arguments = "",
      .function = [](Context &ctx, std::span<const SqlCell>)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(bool nameless, HasNamelessRow(ctx));
        return std::vector<SqlCells>{{int64_t{nameless}}};
      },
      .spec = WhetherARowIsNameless,
      // A name that leads nowhere (refused, unknown) has no inode, by
      // a CHECK of its state.
      .vary = {"dentries.state"},
      // A third row, which a count of the names' parents cannot tell
      // from the inodes they name with fewer.
      .second =
          SqlScopeShape{.id_values = {kRootInode, kSecondInode, kThirdInode},
                        .row_tables = {"inodes", "dentries"},
                        .rows_max = kRowsForThreeInodes},
      .equivalent = {{.mutant = "SELECT (SELECT COUNT(*) FROM inodes) "
                                "- (: drop conjunct after WHERE (inode "
                                "...)",
                      .reason = "COUNT(DISTINCT inode) leaves a NULL "
                                "out anyway"},
                     {.mutant = "SELECT (SELECT COUNT(*) FROM inodes) "
                                "- (: inode -> parent #2",
                      .reason = "the test is then on a column that is never "
                                "NULL, so the WHERE keeps every name, and "
                                "COUNT(DISTINCT inode) leaves a NULL out "
                                "anyway"}},
      // The root is a row with no name: its id is among the scope's.
      .ids = {kRootInode, kSecondInode},
      // The one caller runs after InitRoot, and nothing deletes the
      // root's row or names it: `> 1` counts it as a row with no
      // name.
      .precondition = HasTheRootAlone});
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

}  // namespace

std::vector<SqlEntry> SqlMakeEntries() {
  std::vector<SqlEntry> entries = MakeEntries();
  for (SqlEntry &entry : MakeDirtyEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeXattrEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeForgottenEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeHeldMountEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeXattrWriteEntries()) {
    entries.push_back(std::move(entry));
  }
  for (SqlEntry &entry : MakeIdentityEntries()) {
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
