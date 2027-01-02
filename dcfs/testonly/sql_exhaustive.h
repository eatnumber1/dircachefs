// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SQL_EXHAUSTIVE_H_
#define DCFS_TESTONLY_SQL_EXHAUSTIVE_H_

// The exhaustive small-scope check of a dcfs function and the SQL it runs
// (russ, 2026-12-24: "Ok to your adjusted SQL rule": every statement with
// logic gets one).
//
// What a person writes for a function is its specification: what it returns
// and what it does to the database as a whole, as a plain function over the
// rows of the tables (SqlDb), and the tables it names. Everything else is
// derived, from the schema, the values table (sql_values.cc) and the
// statements the function prepares:
//  - the tables of the plan: those the entry names, those the statements
//    read or write (EXPLAIN, with the triggers and cascades the program has
//    in it) and the inodes their foreign keys name. All of them are
//    compared; EXPLAIN may add a table, never take one away;
//  - the databases of at most `rows_max` rows in all, from the values of
//    each column the values table lists (the columns the statements name
//    take all of theirs, the others the first), up to a renaming of ids;
//  - the check: every such database is loaded, and skipped if the invariant
//    rules (invariant_rules.h, the checker's own text) find it impossible;
//    the function runs in a transaction that is rolled back, and what it
//    returned (its status code and rows) and every table of the plan are
//    compared with the specification's, and the rules are asked again: a
//    function that makes an impossible database of a possible one is found;
//    a column the specification names that does not vary is a problem;
//  - the mutants: the statements' texts changed one clause at a time (a
//    conjunct dropped, a comparison to its neighbour, a literal to another
//    value of its column, a key column to the other id column, an ORDER BY
//    term dropped) and each trigger and cascade the program has in it
//    dropped, run through the same function (the text is swapped where
//    SQLite prepares it: a link-time --wrap); each must be found by some
//    database, or be listed as changing nothing, with the reason. A
//    statement no operator can change is a problem, not a pass.
// Nothing is random; the verdict is a count.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// A value of a column: NULL, an integer, or text/bytes.
using SqlCell = std::variant<std::monostate, int64_t, std::string>;
using SqlCells = std::vector<SqlCell>;

struct SqlTable {
  // The names of its columns, which the plan owns: a check copies its databases
  // hundreds of thousands of times.
  std::span<const std::string> columns;
  std::vector<SqlCells> rows;  // in the order they were inserted
};
// The tables of the plan, by name.
using SqlDb = absl::btree_map<std::string, SqlTable>;

// What a specification asked of the database that it does not hold (a
// column or a table that is not there, a NULL read as a number): the check
// reports them as its problems, and a specification goes on with a stand-in.
std::vector<std::string> &SqlSpecProblems();

// The columns, as `table.column`, a specification has named: the check
// reports one that does not vary in the scope (what the specification says
// of it would then be what the program under test left it).
absl::btree_set<std::string> &SqlSpecColumns();

// One row of a table, its cells by column name.
class SqlRow {
 public:
  SqlRow(std::string_view table, std::span<const std::string> columns,
         SqlCells &cells)
      : table_(table), columns_(columns), cells_(cells) {}
  SqlCell &operator[](std::string_view column) const {
    SqlSpecColumns().insert(absl::StrCat(table_, ".", column));
    auto at = std::ranges::find(columns_, column);
    if (at == columns_.end()) {
      SqlSpecProblems().push_back(
          "the specification names a column that is not there: " +
          std::string(column));
      stand_in_ = std::monostate{};
      return stand_in_;
    }
    return cells_[static_cast<size_t>(at - columns_.begin())];
  }
  // The integer in the column; a NULL is no number.
  int64_t Int(std::string_view column) const {
    const int64_t *value = std::get_if<int64_t>(&(*this)[column]);
    if (value == nullptr) {
      SqlSpecProblems().push_back("the specification reads NULL as a number: " +
                                  std::string(column));
      return 0;
    }
    return *value;
  }

 private:
  std::string table_;
  std::span<const std::string> columns_;
  SqlCells &cells_;
  mutable SqlCell stand_in_ = std::monostate{};  // for a column not there
};

// The rows of `table`, to read or to change in place; the table must be one
// of the plan's.
inline std::vector<SqlRow> SqlRowsOf(SqlDb &db, std::string_view table) {
  auto at = db.find(table);
  std::vector<SqlRow> rows;
  if (at == db.end()) {
    SqlSpecProblems().push_back(
        "the specification names a table that is not in the plan: " +
        std::string(table));
    return rows;
  }
  rows.reserve(at->second.rows.size());
  for (SqlCells &cells : at->second.rows) {
    rows.emplace_back(table, at->second.columns, cells);
  }
  return rows;
}
// How many rows of `table` `matches` says so of.
inline int64_t SqlCount(SqlDb &db, std::string_view table,
                        absl::FunctionRef<bool(const SqlRow &)> matches) {
  return std::ranges::count_if(SqlRowsOf(db, table), matches);
}
// Removes the rows of `table` `matches` says so of, and counts them.
inline int64_t SqlEraseIf(SqlDb &db, std::string_view table,
                          absl::FunctionRef<bool(const SqlRow &)> matches) {
  auto at = db.find(table);
  if (at == db.end()) {
    SqlSpecProblems().push_back(
        "the specification names a table that is not in the plan: " +
        std::string(table));
    return 0;
  }
  SqlTable &t = at->second;
  size_t before = t.rows.size();
  std::erase_if(t.rows, [&](SqlCells &cells) {
    return matches(SqlRow(table, t.columns, cells));
  });
  return static_cast<int64_t>(before - t.rows.size());
}

// What a function does: the status code it returned, the rows it returned (a
// number, a flag or a list as rows of cells) if it was OK, and the tables of
// the plan afterwards.
struct SqlAnswer {
  absl::StatusCode code = absl::StatusCode::kOk;
  std::vector<SqlCells> rows = {};
  SqlDb after = {};
};
struct SqlOutcome {
  absl::StatusCode code = absl::StatusCode::kOk;
  std::vector<SqlCells> rows = {};
  SqlDb after = {};
  // Other answers that are as right, for a function that returns any one of
  // several (one of the present names of an inode): what the function did is
  // right if it is this outcome or one of these.
  std::vector<SqlAnswer> alternatives = {};
};
// The specification: the database before, the function's arguments. (An
// entry holds one, so an entry is moved, not copied; the tests of the check
// make each its own, SqlMakeEntries.)
using SqlSpec = absl::AnyInvocable<SqlOutcome(const SqlDb &,
                                              std::span<const SqlCell>) const>;
// The function itself, through dcfs's own code: its binding, decoding, the
// order and number of its statements and its transaction.
using SqlFunction = absl::AnyInvocable<absl::StatusOr<std::vector<SqlCells>>(
    Context &, std::span<const SqlCell>) const>;

// The most rows in all of a database of a scope, unless an entry says more.
constexpr int kSqlDefaultRowsMax = 4;

// A mutant that changes nothing here, named exactly as the report names it,
// and why.
struct SqlEquivalent {
  std::string_view mutant;
  std::string_view reason;
};

// One row's attribute columns, each with its value (sql_values.cc).
using SqlTuple = absl::btree_map<std::string_view, SqlCell>;

// A scope other than the entry's own: how many ids (up to three), the tables
// that may have rows in it (all, if none are named; the others stay in the
// plan, empty, and are compared), and the most rows in all. For what the
// first scope cannot show without too many databases: a walk of depth two
// needs a third inode, and only the inodes and the names between them.
struct SqlScopeShape {
  int ids = 2;
  // The ids themselves, if the entry's own are not what this scope needs.
  std::vector<int64_t> id_values = {};
  std::vector<std::string_view> row_tables = {};
  int rows_max = kSqlDefaultRowsMax;
  // How many of the attribute tuples the rows take, from the first (none, a
  // directory's, a file's, ...); 0: all. For a scope that is about the rows'
  // order or joins, not their attributes.
  size_t attribute_tuples = 0;
  // How many names the scope has (0: the entry's, or the default).
  size_t names = 0;
  // The values an argument of kind 'l' (a limit) takes (none: 1 and 2).
  std::vector<int64_t> limits = {};
  // As SqlEntry::values, for this scope.
  absl::btree_map<std::string_view, SqlCells> values = {};
  // Attribute tuples of this scope's own, in place of the entry's
  // (SqlEntry::tuples).
  std::vector<SqlTuple> tuples = {};
  // Columns, as `table.column`, that stay at their first value in this scope
  // though a statement names them (a precondition of the scope: carried 0).
  std::vector<std::string_view> fixed = {};
  // The kinds of the arguments in this scope, where they are not the entry's
  // (a scope for one value of a flag).
  std::optional<std::string_view> arguments = std::nullopt;
  // The names the scope has, where they are not a and b (a name a statement
  // binds); two names, and then no renaming of them is taken as the same.
  std::vector<std::string_view> name_values = {};
  // The function runs inside a transaction of Durability::kSync, which it
  // may nest a durable one in (the database is in memory: that a commit is
  // synced is not seen).
  bool durable = false;
  // The rows cache_state has in turn, each as the columns that are not as
  // Migrate makes them (none: that row alone). For an entry with a database of
  // its own.
  std::vector<SqlTuple> cache_states = {};
};

// The groups of entries, each with a target of its own (BUILD.bazel names
// them; sql_exhaustive_check_test checks that it does, and that each group has
// an entry).
enum class SqlGroup {
  kCore,
  kDirty,
  kXattrs,
  kHeldMounts,
  kXattrWrites,
  kIdentity,
  kNames,
  kMarks,
  kInodeRows,
  kUpsert,
  kRecover,
  kCoveredNew,
  kSweep,
  kFailures,
  kLinks,
  kStart,
  kFsck,
  kCount
};
constexpr size_t kSqlGroupCount = static_cast<size_t>(SqlGroup::kCount);
// The name of the group, as BUILD.bazel gives it to its target.
std::string_view SqlGroupName(SqlGroup group);
std::optional<SqlGroup> SqlGroupNamed(std::string_view name);

struct SqlEntry {
  std::string_view name;
  // The target that runs it (sql_entry_tests.h): a group of entries a minute
  // or so long, so that no target is longer.
  SqlGroup group = SqlGroup::kCore;
  // The tables the specification is about (the plan has these always).
  std::vector<std::string_view> tables;
  // The texts the function prepares (checked: no more, no fewer).
  std::vector<std::string_view> statements;
  // The kinds of its arguments: 'i' an inode id, 'k' a set of names (the
  // letters of them, as text), 'n' one name (each of the scope's), 'l' a
  // limit (a batch's rows: 1 or 2, or the scope's), 'o' a
  // backing inode number (each row's own key, the number rows share and one no
  // row has), 'u' a stub id (each stub's own, a shared one and an absent one),
  // 'p' a position (0, each id, the one above the last: the places a bound
  // may be to the ids), 'q' only the last of them, 'b' a bound (0, 1 or 2:
  // a seq), 'm' a set of inode ids (decimal, comma between), 'w' for each inode
  // id, none or one of three sets that keep it (`id:set`, comma between, as
  // text), 'f' false, 't' true, 'd' either (a flag).
  std::string_view arguments;
  SqlFunction function;
  SqlSpec spec;
  // Where the default scope is too small (say why at the entry):
  int rows_max = kSqlDefaultRowsMax;
  // As SqlScopeShape's, for the first scope.
  size_t attribute_tuples = 0;
  std::vector<int64_t> limits = {};
  // The values columns take, as `table.column`, in place of the line of the
  // values table: for a column whose rows must meet in this entry (two stubs
  // of one id) that no other entry wants to.
  absl::btree_map<std::string_view, SqlCells> values = {};
  // Attribute tuples of its own, after the ones the scopes take, for a row
  // the global ones never have (a stamp a function wrote and reads back).
  std::vector<SqlTuple> tuples = {};
  // The tables that may have rows in the entry's own scope (all, if none).
  std::vector<std::string_view> row_tables = {};
  // Why the scopes have more than kSqlDatabasesMax databases in all, when it
  // has: the entry says what the larger scope finds that a smaller one would
  // not, and what it costs. Empty for an entry under the limit (and one that is
  // under it must leave this empty).
  std::string_view large_scope = {};
  // Columns, as `table.column`, that vary though no statement names them (a
  // CHECK that joins them to one that does).
  std::vector<std::string_view> vary = {};
  // The first scope, where it is not the default one of `rows_max` (what
  // `rows_max` says is then the shape's own).
  std::optional<SqlScopeShape> first = std::nullopt;
  // A second scope; a mutant is found if either finds it.
  std::optional<SqlScopeShape> second = std::nullopt;
  // Further scopes, for a mutant that no one scope is both small enough and
  // large enough to find.
  std::vector<SqlScopeShape> more_scopes = {};
  std::vector<SqlEquivalent> equivalent = {};
  // Tables of its own, for the tests of the check to give a column no line.
  std::string_view schema = {};
  // What each connection to its database is told: PRAGMAs that no file keeps.
  std::string_view pragmas = {};
  // The names (of at most two) the scope's keys take, in place of `a` and
  // `b`, for a function that treats one name as no other (the capability
  // xattr): the names are then no longer renamed to each other.
  std::vector<std::string_view> names = {};
  // The ids the scope's rows and arguments take, in place of the two or three
  // it has, for a function that binds an id of its own (the root, 1, which no
  // scope row has otherwise).
  std::vector<int64_t> ids = {};
  // The databases the function is asked of: one it is false for is left out
  // of the scope, for what the function takes for granted where it is called
  // (a row that cannot be missing there). None: every database.
  absl::AnyInvocable<bool(const SqlDb &) const> precondition = nullptr;
  // Every id and name for each argument, not one of each renaming: for a
  // statement whose mutants may answer by the physical order of rows (a join
  // that a dropped conjunct leaves with two rows answers the first, which
  // is the one of the smaller id), so that the renamings are not alike.
  // Before listing a mutant as equivalent, try this.
  bool every_argument = false;
  // Why the function cannot run in the transaction that is rolled back, if it
  // cannot. Each run then has a database of its own, made from schema.sql, on
  // a connection that has prepared none of dcfs's statements, and no
  // transaction is open. (Slower: SQLite reads the schema for each run.)
  std::string_view own_database = {};
};

// The sets a 'w' argument puts an id in (or none): dead_held, open_for_write,
// unmarked_holds.
constexpr int kSqlKeepingSets = 3;

// The databases a scope has before its entry must say why (large_scope).
constexpr int64_t kSqlDatabasesMax = 100'000;

// One part of an entry's check (SQL_GROUP_PARTS in BUILD.bazel). Part 0 alone
// checks the function itself, over all scopes: another part, run alone, is
// green though the function is wrong. Every part checks a share of the mutants
// against the specification: the ones whose place in the entry's list (the
// listed equivalents first, then the others), counted from 0, leaves `index`
// when divided by `count`. sql_exhaustive_check_test says that a group's
// targets are all of its parts.
struct SqlPart {
  size_t index = 0;
  size_t count = 1;
};

struct SqlEntryReport {
  std::vector<std::string> problems;  // empty: the entry holds
  int64_t databases = 0;              // run for the baseline, by part 0
  int mutants = 0;                    // run by this part
  int found = 0;
  int mutants_total = 0;         // all of the entry's, whichever part runs them
  std::vector<std::string> ran;  // the names of the mutants this part ran
  // The pairs of columns that each vary in some scope of the entry and never
  // in the same one, by part 0: what the check cannot say of the two
  // together. A report, no problem: a scope holds a column still on purpose.
  // (Two columns of one scope may still be tied, by a CHECK or by an
  // attribute tuple; it does not say so.)
  std::vector<std::string> never_together;
};

// The value that stands for the row's own key in a column's line.
constexpr int64_t kSqlOwnKey = std::numeric_limits<int64_t>::min();
// The value that stands for the row's own key plus kSqlDerivedOffset: another
// number of its own, distinct for each row and never the key itself (a
// generation that no two rows of one number share).
constexpr int64_t kSqlDerivedKey = std::numeric_limits<int64_t>::min() + 1;
constexpr int64_t kSqlDerivedOffset = 1000;
// The value that stands for a stub's id: below zero, and distinct for each
// (parent, name) of its row's key (minus the parent times kSqlStubScale, minus
// the first byte of the name), so that two stubs of a scope tell apart.
constexpr int64_t kSqlStubKey = std::numeric_limits<int64_t>::min() + 2;
constexpr int64_t kSqlStubScale = 1000;
// A backing inode number that several rows may have, and one that no row has
// (the arguments of kind 'o' take these and each row's own).
constexpr int64_t kSqlSharedNumber = 7;
constexpr int64_t kSqlAbsentNumber = 9;
// A stub id that several rows may have (the arguments of kind 'u' take it, the
// stubs' own and one that no row has, kSqlAbsentStub).
constexpr int64_t kSqlSharedStub = -1;
constexpr int64_t kSqlAbsentStub = -2;

// The attribute columns (statx's) take their values together: each tuple is a
// row's attributes, a column's value by its name (none: all NULL; a
// directory's, a file's, the unlinked file's, a symlink's), each column with a
// number of its own. A table's attribute columns vary together over the
// tuples when a statement names any of them.
const std::vector<SqlTuple> &SqlAttributeTuples();
bool SqlIsAttributeColumn(std::string_view column);

// The values of a column of a table, from the table of sql_values.cc, or
// none if it has no line there.
std::optional<std::vector<SqlCell>> SqlValuesOf(std::string_view table,
                                                std::string_view column);

// Runs the baseline and every mutant of `entry`.
SqlEntryReport SqlCheckEntry(const SqlEntry &entry, SqlPart part = {});

// The entries of the tree (dcfs/testonly/sql_entries.cc): made once, and made
// afresh for a test of the check that spoils one.
const std::vector<SqlEntry> &SqlEntries();
std::vector<SqlEntry> SqlMakeEntries();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SQL_EXHAUSTIVE_H_
