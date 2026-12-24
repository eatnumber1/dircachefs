// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that have an exhaustive test (sql_exhaustive.h): each with the
// statements it prepares, its arguments, the function itself and what it
// does, as a plain function of the database before. The scope, the
// mutants and the comparison are derived (sql_exhaustive.cc).
#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {
namespace {

// Two directories (an inode and a record each) with a name each, made in the
// other order: what shows the ORDER BY on the directory.
constexpr int kRowsToShowAnOrder = 6;
constexpr int kRowsForTwoStubs = 6;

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
SqlOutcome WithoutInode(const SqlDb &db, std::span<const SqlCell> args) {
  SqlOutcome out{.after = db};
  int64_t id = Number(args[0]);
  if (SqlEraseIf(out.after, "inodes",
                 [&](const SqlRow &row) { return row.Int("id") == id; }) == 0) {
    return SqlOutcome{.code = absl::StatusCode::kNotFound, .after = db};
  }
  for (const SqlRow &row : SqlRowsOf(out.after, "dentries")) {
    if (row["inode"] == SqlCell(id)) {
      row["state"] = std::string("unknown");
      row["inode"] = SqlCell{};
    }
  }
  auto child = [&](const SqlRow &row) { return row.Int("parent") == id; };
  SqlEraseIf(out.after, "dentries", child);
  CountDropped(out.after, SqlEraseIf(out.after, "subvolumes", child));
  for (std::string_view table :
       {"directories", "symlinks", "xattrs", "held_inodes"}) {
    SqlEraseIf(out.after, table,
               [&](const SqlRow &row) { return row.Int("inode") == id; });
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
  return entries;
}

}  // namespace

std::vector<SqlEntry> SqlMakeEntries() { return MakeEntries(); }

const std::vector<SqlEntry> &SqlEntries() {
  static const absl::NoDestructor<std::vector<SqlEntry>> kEntries(
      MakeEntries());
  return *kEntries;
}

}  // namespace dcfs
