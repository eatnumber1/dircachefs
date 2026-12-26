// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Which of dcfs's SQL statements are simple, and a gate on the others.
//
// russ, 2026-12-24 ("Ok to your exclusion"): an exhaustive test is for a
// statement that is not provably simple. A statement is simple when ALL of:
//   1. one table, no JOIN, subquery, EXISTS, IN (SELECT), CTE or compound;
//   2. its WHERE is equality with bound parameters on the whole PRIMARY KEY
//      or a UNIQUE key, so at most one row, or it is a plain INSERT ... VALUES;
//   3. no aggregate, GROUP BY, ORDER BY or LIMIT;
//   4. it only reads columns or assigns bound parameters or constants: no
//      CASE, COALESCE, IS NULL or arithmetic;
//   5. no conflict clause;
//   6. it sets off no trigger and no foreign-key action.
//
// SQLite has no public syntax tree. It has the compiled program, which is
// what runs: EXPLAIN of the library the tests link (a plain amalgamation, no
// compile options, so no bytecode() or tables_used()). A statement is simple
// only if every opcode of its program is on kAllowedOpcodes, the list of
// opcodes of a lookup by a whole unique key, a read of columns, a record made
// and one row inserted, updated or deleted. Anything else, an opcode this
// SQLite has and the list does not name included, is "has logic": the test
// then asks for an exhaustive test of the statement, or a line of
// dcfs/testonly/sql_exhaustive_todo.txt, which only shrinks. A new SQLite
// can add statements to the list of the logic ones and never take one off.
//
// What the bytecode cannot tell is told by other means, each checked both
// ways by a fixture below: a conflict clause (the text, and the operands of
// the program's uniqueness checks, either of which makes a statement logic),
// a unique key (the schema's index list), a subprogram (a trigger or a
// foreign-key action: a second Init in the listing).
//
// docs/plan/notes/sql-small-scope-study-2026-12-24.md is the study this is
// slice 1 of.
//
// The complexity ratchet (F3097; russ, 2026-12-24: "ok"). A statement, a
// trigger and a C++ function each have a number of constructs, from the
// tokens of sql_text.h: each JOIN, each subquery (EXISTS, IN, scalar, CTE),
// each compound part, each CASE branch, and each AND and OR of a WHERE, an
// ON, a HAVING and a trigger's WHEN; a piece of text two of them share
// counts once. One above kComplexityThreshold has a row in
// sql_complexity.txt with its number, which only falls. A function's number
// is over the statements it names itself (a `kSql...` in its body, in any
// source or header of dcfs/ that is not a test: the build's own file list,
// so a new file is read), not those of the functions it calls. Not seen: a
// statement built at run time counts as the pieces the function names (one
// that is joined from fragments is the text of its constant, no more); an
// AND or an OR in a SET or in a CASE condition is no condition of the
// clauses counted; two functions of one name in a file are one; a function
// that names a statement through a name that is not a `kSql...` constant of
// kAllSqlStatements is not measured; and a statement no function names is
// refused, not measured.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/device_id.h"
#include "dcfs/migrate.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/sql_complexity.h"
#include "dcfs/testonly/sql_exhaustive.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// The SQLite whose opcodes kAllowedOpcodes was read against. The test of the
// version fails with what to look at when the library is another one.
constexpr std::string_view kPinnedSqliteVersion = "3.53.4";

// A statement, a trigger or a function of more constructs than this is listed
// with its number (sql_complexity.txt) and may only get simpler (F3097; russ,
// 2026-12-24: "ok"; the break of the numbers, statements 7 to 10).
constexpr int kComplexityThreshold = 7;

// SQLITE_CONSTRAINT_* extended codes of a Halt (sqlite3.h).
constexpr int64_t kHaltOk = 0;
constexpr int64_t kConstraintCheck = 275;
constexpr int64_t kConstraintForeignKey = 787;
constexpr int64_t kConstraintNotNull = 1299;
constexpr int64_t kConstraintPrimaryKey = 1555;
constexpr int64_t kConstraintUnique = 2067;

constexpr int kAddressOfFirstOpAfterInit = 1;
constexpr size_t kWrapColumns = 80;
constexpr size_t kLoggedCharacters = 100;
// russ's six rules, by number, for the report; 0 is none of them.
constexpr int kNoRule = 0;
constexpr int kRuleOneTableNoSubquery = 1;
constexpr int kRuleWholeUniqueKey = 2;
constexpr int kRuleNoAggregateOrderOrLimit = 3;
constexpr int kRuleNoComputation = 4;
constexpr int kRuleNoConflictClause = 5;
constexpr int kRuleNoTriggerOrAction = 6;
constexpr size_t kProblemsOfTheGateFixture = 4;

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;

using Allowed = absl::btree_set<std::string_view>;

// The opcodes of a simple statement (3.53.4, src/vdbe.c; each is what the
// EXPLAIN of a lookup by a unique key, a plain INSERT ... VALUES and a
// single-row UPDATE or DELETE of our schema shows, and nothing a loop, a
// comparison, a computation, a subquery or a subprogram needs).
const Allowed &AllowedOpcodes() {
  static const absl::NoDestructor<Allowed> kAllowed(Allowed{
      // The program's frame.
      "Init", "Transaction", "Goto", "Halt", "HaltIfNull", "Noop", "Trace",
      "ResetCount",
      // One table and its indexes.
      "OpenRead", "OpenWrite", "Close",
      // A key: bound parameters and constants.
      "Variable", "Integer", "Int64", "String8", "Null", "SoftNull", "Affinity",
      "MustBeInt", "IsNull", "NotNull", "Copy", "SCopy", "IntCopy",
      // The one seek by a whole key, and what follows it.
      "SeekRowid", "SeekGE", "IdxGT", "DeferredSeek", "FinishSeek", "NotExists",
      "NoConflict",
      // Reading and making a row.
      "Column", "Rowid", "IdxRowid", "ResultRow", "MakeRecord", "TypeCheck",
      "NewRowid",
      // Changing one row and its index entries.
      "Insert", "Delete", "IdxInsert", "IdxDelete"});
  return *kAllowed;
}

// A name for what an opcode that is not allowed does, for the report.
std::string_view CategoryOf(std::string_view op) {
  auto in = [&](std::initializer_list<std::string_view> names) {
    return absl::c_linear_search(names, op);
  };
  if (in({"Next", "Prev", "Rewind", "Last", "SorterNext", "SorterSort"})) {
    return "loop";
  }
  if (in({"AggStep", "AggFinal", "AggValue", "Count"})) return "aggregate";
  if (in({"SorterOpen", "SorterInsert", "SorterData", "OpenEphemeral",
          "OpenAutoindex", "ResultSort"})) {
    return "sorter or temporary table";
  }
  if (in({"BeginSubrtn", "Once", "Return", "Gosub", "InitCoroutine", "Yield",
          "EndCoroutine"})) {
    return "subquery";
  }
  if (in({"Eq", "Ne", "Lt", "Le", "Gt", "Ge", "Is", "IsNot", "Found",
          "NotFound", "SeekGT", "SeekLT", "SeekLE", "IdxGE", "IdxLT",
          "IdxLE"})) {
    return "comparison or range";
  }
  if (in({"Add", "Subtract", "Multiply", "Divide", "Remainder", "BitAnd",
          "BitOr", "ShiftLeft", "ShiftRight", "AddImm", "Concat", "Cast",
          "Real", "Blob"})) {
    return "computation";
  }
  if (in({"If", "IfNot", "IfPos", "IfNotZero", "DecrJumpZero", "Or", "And",
          "Not", "Jump", "Compare", "IfNullRow", "ZeroOrNull", "OffsetLimit",
          "MemMax"})) {
    return "branch or logic";
  }
  if (in({"Function", "PureFunc", "CollSeq"})) return "function";
  if (in({"Program", "Param", "FkCounter", "FkIfZero"})) {
    return "trigger or foreign key";
  }
  return "unknown opcode";
}

// ---------------------------------------------------------------------------
// The program of a statement.

struct Op {
  int64_t addr = 0;
  std::string name;
  int64_t p1 = 0;
  int64_t p2 = 0;
  int64_t p3 = 0;
  std::string p4;
  int64_t p5 = 0;
};

absl::StatusOr<std::vector<Op>> Explain(sqlite3::Connection &conn,
                                        std::string_view sql) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement stmt,
      sqlite3::Statement::Prepare(conn, absl::StrCat("EXPLAIN ", sql)));
  std::vector<Op> ops;
  RETURN_IF_ERROR(stmt.ForEachRow([&](sqlite3::Statement &row) {
    ops.push_back(Op{.addr = row.Column<int64_t>(0),
                     .name = row.Column<std::string>(1),
                     .p1 = row.Column<int64_t>(2),
                     .p2 = row.Column<int64_t>(3),
                     .p3 = row.Column<int64_t>(4),
                     .p4 = row.Column<std::string>(5),
                     .p5 = row.Column<int64_t>(6)});
    return absl::OkStatus();
  }));
  return ops;
}

// ---------------------------------------------------------------------------
// The schema, as far as a statement's program needs it.

struct Object {
  std::string type;
  std::string name;
  std::string table;
};

struct IndexInfo {
  bool unique = false;
  bool partial = false;
  int64_t columns = 0;
};

struct Schema {
  absl::flat_hash_map<int64_t, Object> by_root;
  absl::flat_hash_map<std::string, IndexInfo> index;
};

absl::StatusOr<std::vector<std::string>> Strings(sqlite3::Connection &conn,
                                                 std::string_view sql,
                                                 int column) {
  ASSIGN_OR_RETURN(sqlite3::Statement stmt,
                   sqlite3::Statement::Prepare(conn, sql));
  std::vector<std::string> out;
  RETURN_IF_ERROR(stmt.ForEachRow([&](sqlite3::Statement &row) {
    out.push_back(row.Column<std::string>(column));
    return absl::OkStatus();
  }));
  return out;
}

absl::Status ReadTable(sqlite3::Connection &conn, const std::string &table,
                       Schema &schema) {
  constexpr int kIndexNameColumn = 1;
  constexpr int kIndexUniqueColumn = 2;
  constexpr int kIndexPartialColumn = 4;
  ASSIGN_OR_RETURN(
      sqlite3::Statement list,
      sqlite3::Statement::Prepare(
          conn, absl::StrCat("PRAGMA index_list(\"", table, "\")")));
  std::vector<std::pair<std::string, IndexInfo>> found;
  RETURN_IF_ERROR(list.ForEachRow([&](sqlite3::Statement &row) {
    found.emplace_back(
        row.Column<std::string>(kIndexNameColumn),
        IndexInfo{.unique = row.Column<int64_t>(kIndexUniqueColumn) != 0,
                  .partial = row.Column<int64_t>(kIndexPartialColumn) != 0,
                  .columns = 0});
    return absl::OkStatus();
  }));
  for (auto &[name, info] : found) {
    ASSIGN_OR_RETURN(
        std::vector<std::string> columns,
        Strings(conn, absl::StrCat("PRAGMA index_info(\"", name, "\")"), 0));
    info.columns = static_cast<int64_t>(columns.size());
    schema.index[name] = info;
  }
  return absl::OkStatus();
}

absl::StatusOr<Schema> ReadSchema(sqlite3::Connection &conn) {
  Schema schema;
  ASSIGN_OR_RETURN(
      sqlite3::Statement stmt,
      sqlite3::Statement::Prepare(
          conn,
          "SELECT type, name, tbl_name, rootpage FROM sqlite_schema WHERE "
          "rootpage > 0"));
  std::vector<std::string> tables;
  RETURN_IF_ERROR(stmt.ForEachRow([&](sqlite3::Statement &row) {
    Object object{.type = row.Column<std::string>(0),
                  .name = row.Column<std::string>(1),
                  .table = row.Column<std::string>(2)};
    if (object.type == "table") tables.push_back(object.name);
    schema.by_root[row.Column<int64_t>(3)] = std::move(object);
    return absl::OkStatus();
  }));
  for (const std::string &table : tables) {
    RETURN_IF_ERROR(ReadTable(conn, table, schema));
  }
  return schema;
}

// The schema of `source` without AUTOINCREMENT, in a database of its own: an
// INSERT there has no upkeep of sqlite_sequence (a second table, a max and a
// loop), which none of russ's six rules names. The statements are judged on
// their programs there, and told when the real program has the upkeep.
absl::StatusOr<sqlite3::Connection> WithoutAutoincrement(
    sqlite3::Connection &source) {
  ASSIGN_OR_RETURN(sqlite3::Connection plain,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  ASSIGN_OR_RETURN(std::vector<std::string> statements,
                   Strings(source,
                           "SELECT sql FROM sqlite_schema WHERE sql IS NOT "
                           "NULL AND name != 'sqlite_sequence' ORDER BY rowid",
                           0));
  for (const std::string &sql : statements) {
    RETURN_IF_ERROR(
        plain.Exec(absl::StrReplaceAll(sql, {{"AUTOINCREMENT", ""}})));
  }
  RETURN_IF_ERROR(plain.Exec("PRAGMA ignore_check_constraints = ON"));
  return plain;
}

// ---------------------------------------------------------------------------
// The text: tokens outside comments and quotes, in upper case.

// The index of the last character of the quote or comment that starts at
// `i`, or `i` itself if none does.
size_t EndOfQuoteOrComment(std::string_view sql, size_t i) {
  constexpr std::string_view kBlockEnd = "*/";
  size_t end = std::string_view::npos;
  if (sql[i] == '\'' || sql[i] == '"') {
    end = sql.find(sql[i], i + 1);
  } else if (sql.substr(i).starts_with("--")) {
    end = sql.find('\n', i);
  } else if (sql.substr(i).starts_with("/*")) {
    end = sql.find(kBlockEnd, i + kBlockEnd.size());
    if (end != std::string_view::npos) end += kBlockEnd.size() - 1;
  } else {
    return i;
  }
  return end == std::string_view::npos ? sql.size() : end;
}

std::vector<std::string> Tokens(std::string_view sql) {
  std::vector<std::string> tokens;
  std::string word;
  auto flush = [&] {
    if (!word.empty()) tokens.push_back(std::move(word));
    word.clear();
  };
  for (size_t i = 0; i < sql.size(); ++i) {
    char c = sql[i];
    if (absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_') {
      word.push_back(absl::ascii_toupper(static_cast<unsigned char>(c)));
    } else {
      flush();
      i = EndOfQuoteOrComment(sql, i);
    }
  }
  flush();
  return tokens;
}

bool Has(const std::vector<std::string> &tokens, std::string_view token) {
  return absl::c_linear_search(tokens, token);
}

// Whether the text has a conflict clause: OR after INSERT or UPDATE, REPLACE
// INTO, ON CONFLICT. Only ever a reason to refuse.
bool ConflictClauseInText(std::string_view sql) {
  std::vector<std::string> tokens = Tokens(sql);
  for (size_t i = 0; i + 1 < tokens.size(); ++i) {
    if ((tokens[i] == "INSERT" || tokens[i] == "UPDATE") &&
        tokens[i + 1] == "OR") {
      return true;
    }
    if (tokens[i] == "ON" && tokens[i + 1] == "CONFLICT") return true;
  }
  return !tokens.empty() && tokens.front() == "REPLACE";
}

// Words that make a statement logic whatever its program shows: a row of the
// one-row lookup an ORDER BY or a LIMIT does nothing to is still not one of
// the six rules' statements, and a constant folded away leaves no opcode.
void TextReasons(std::string_view sql, absl::btree_set<std::string> &reasons) {
  std::vector<std::string> tokens = Tokens(sql);
  for (std::string_view word :
       {"ORDER", "LIMIT",    "OFFSET",    "GROUP",  "HAVING", "DISTINCT",
        "JOIN",  "UNION",    "INTERSECT", "EXCEPT", "WITH",   "EXISTS",
        "CASE",  "COALESCE", "IFNULL",    "NULLIF", "COUNT",  "MAX",
        "MIN",   "SUM",      "AVG",       "TOTAL",  "CAST",   "RETURNING"}) {
    if (Has(tokens, word)) reasons.insert(absl::StrCat("text: ", word));
  }
  if (absl::c_count(tokens, "SELECT") > 1) reasons.insert("text: subquery");
  if (Has(tokens, "INSERT") && Has(tokens, "SELECT")) {
    reasons.insert("text: INSERT ... SELECT");
  }
  if (ConflictClauseInText(sql)) reasons.insert("conflict clause (text)");
}

// ---------------------------------------------------------------------------
// The classifier.

struct Verdict {
  absl::btree_set<std::string> reasons;
  bool conflict_in_operands = false;
  bool conflict_in_text = false;
  // The program has foreign-key checks (not an action): told, not a reason.
  bool foreign_key_check = false;
  // The program keeps sqlite_sequence (AUTOINCREMENT): told, not a reason.
  bool autoincrement = false;
  bool Simple() const { return reasons.empty(); }
};

struct Cursor {
  int64_t root = 0;
  bool write = false;
};

// The uniqueness checks of an INSERT or UPDATE: each is followed by the Halt
// of a constraint error when the key is there. Followed by anything else
// (a jump past the insert for OR IGNORE, a Delete for OR REPLACE, the
// update of an upsert) the statement has a conflict clause.
bool ConflictInOperands(const std::vector<Op> &main,
                        const absl::flat_hash_map<int64_t, Cursor> &cursors) {
  if (!absl::c_any_of(main, [](const Op &op) { return op.name == "Insert"; })) {
    return false;
  }
  for (size_t i = 0; i + 1 < main.size(); ++i) {
    const Op &op = main[i];
    if (op.name != "NoConflict" && op.name != "NotExists") continue;
    auto cursor = cursors.find(op.p1);
    if (cursor == cursors.end() || !cursor->second.write) continue;
    if (main[i + 1].name != "Halt") return true;
  }
  return false;
}

absl::flat_hash_map<int64_t, Cursor> CursorsOf(const std::vector<Op> &main) {
  absl::flat_hash_map<int64_t, Cursor> cursors;
  for (const Op &op : main) {
    if (op.name == "OpenRead" || op.name == "OpenWrite") {
      cursors[op.p1] = Cursor{.root = op.p2, .write = op.name == "OpenWrite"};
    }
  }
  return cursors;
}

// A range of ops [from, to] of a program.
struct OpRange {
  size_t from = 0;
  size_t to = 0;
};

size_t IndexOfBackwards(const std::vector<Op> &main, size_t i,
                        std::string_view name) {
  while (i > 0 && main[i].name != name) --i;
  return i;
}

// `end`, or the index after it if that op is `name`.
size_t IncludingNext(const std::vector<Op> &main, size_t end,
                     std::string_view name) {
  return end + 1 < main.size() && main[end + 1].name == name ? end + 1 : end;
}

// From an FkIfZero to the FkCounter after it and the Close that may follow.
OpRange CounterCheck(const std::vector<Op> &main, size_t i) {
  size_t end = i;
  while (end < main.size() && main[end].name != "FkCounter") ++end;
  return OpRange{.from = i, .to = IncludingNext(main, end, "Close")};
}

// An immediate check: the guard on NULL, the parent's cursor opened, the
// lookup, and the Halt that refuses the row, then the Close.
OpRange ImmediateCheck(const std::vector<Op> &main, size_t i) {
  size_t start = IndexOfBackwards(main, i, "OpenRead");
  while (start > 0 && (main[start - 1].name == "MustBeInt" ||
                       main[start - 1].name == "SCopy" ||
                       main[start - 1].name == "IsNull")) {
    --start;
  }
  return OpRange{.from = start, .to = IncludingNext(main, i, "Close")};
}

// The look at a child table on a parent's row that goes: from the OpenRead of
// the child to its FkCounter and the Next that may follow.
OpRange ChildLook(const std::vector<Op> &main, size_t i) {
  return OpRange{.from = IndexOfBackwards(main, i, "OpenRead"),
                 .to = IncludingNext(main, i, "Next")};
}

// The ops of foreign-key checks, which russ's rule 6 does not name (it names
// the action). Their reads, seeks and tests are the check's, not the
// statement's.
std::vector<bool> ForeignKeyCheckOps(const std::vector<Op> &main) {
  std::vector<bool> inside(main.size(), false);
  for (size_t i = 0; i < main.size(); ++i) {
    OpRange range;
    if (main[i].name == "FkIfZero") {
      range = CounterCheck(main, i);
      i = range.to;
    } else if (main[i].name == "Halt" && main[i].p1 == kConstraintForeignKey) {
      range = ImmediateCheck(main, i);
    } else if (main[i].name == "FkCounter" && main[i].p2 > 0) {
      range = ChildLook(main, i);
    } else {
      continue;
    }
    for (size_t j = range.from; j <= range.to && j < main.size(); ++j) {
      inside[j] = true;
    }
  }
  return inside;
}

// The main program (without its foreign-key checks, whose presence is told)
// and, from the second Init on, the subprograms.
struct Split {
  std::vector<Op> main;
  std::vector<Op> subprograms;
  bool foreign_key_check = false;
};

Split SplitProgram(const std::vector<Op> &ops) {
  std::vector<Op> before_subprograms;
  Split split;
  bool in_subprogram = false;
  for (size_t i = 0; i < ops.size(); ++i) {
    if (i > 0 && ops[i].name == "Init") in_subprogram = true;
    (in_subprogram ? split.subprograms : before_subprograms).push_back(ops[i]);
  }
  std::vector<bool> in_check = ForeignKeyCheckOps(before_subprograms);
  for (size_t i = 0; i < before_subprograms.size(); ++i) {
    if (in_check[i]) {
      split.foreign_key_check = true;
    } else {
      split.main.push_back(before_subprograms[i]);
    }
  }
  return split;
}

// Rule 1 and 6: the tables the main program opens, minus the parents a
// foreign-key check reads, are one; and no subprogram.
struct TablesOpened {
  absl::btree_set<std::string> tables;
  // The table of the first OpenWrite, else of the first OpenRead.
  std::string primary;
};

TablesOpened OpenedBy(const Schema &schema, const Split &split) {
  TablesOpened opened;
  for (const Op &op : split.main) {
    if (op.name != "OpenRead" && op.name != "OpenWrite") continue;
    auto object = schema.by_root.find(op.p2);
    if (object == schema.by_root.end()) continue;
    opened.tables.insert(object->second.table);
    if (opened.primary.empty() || op.name == "OpenWrite") {
      opened.primary = object->second.table;
    }
  }
  return opened;
}

void SubprogramReasons(const Split &split,
                       absl::btree_set<std::string> &reasons) {
  for (const Op &op : split.subprograms) {
    if (op.name != "Init") continue;
    reasons.insert(op.p4.starts_with("-- TRIGGER") ? "trigger"
                                                   : "foreign-key action");
  }
}

void TableReasons(const Schema &schema, const Split &split,
                  absl::btree_set<std::string> &reasons) {
  SubprogramReasons(split, reasons);
  if (OpenedBy(schema, split).tables.size() > 1) {
    reasons.insert("more than one table");
  }
}

// Rule 2: every seek is by a whole unique key.
void SeekReasons(const Schema &schema, const Split &split,
                 const absl::flat_hash_map<int64_t, Cursor> &cursors,
                 absl::btree_set<std::string> &reasons) {
  for (const Op &op : split.main) {
    if (op.name != "SeekGE") continue;
    auto cursor = cursors.find(op.p1);
    if (cursor == cursors.end()) continue;
    auto object = schema.by_root.find(cursor->second.root);
    if (object == schema.by_root.end()) continue;
    auto index = schema.index.find(object->second.name);
    int64_t key_columns = 0;
    bool counted = absl::SimpleAtoi(op.p4, &key_columns);
    if (index == schema.index.end() || !counted || !index->second.unique ||
        index->second.partial || key_columns != index->second.columns) {
      reasons.insert("seek not by a whole unique key");
    }
  }
}

// The registers a Column filled: a test of NULL on one is the IS NULL of the
// statement, not the guard of a parameter.
class ColumnRegisters {
 public:
  void See(const Op &op) {
    if (op.name == "Column") {
      registers_.insert(op.p3);
    } else if (op.name == "Copy" || op.name == "SCopy" ||
               op.name == "IntCopy") {
      if (registers_.contains(op.p1)) {
        registers_.insert(op.p2);
      } else {
        registers_.erase(op.p2);
      }
    } else if (op.name == "Variable" || op.name == "Integer" ||
               op.name == "String8") {
      registers_.erase(op.p2);
    }
  }
  bool Holds(int64_t reg) const { return registers_.contains(reg); }

 private:
  absl::flat_hash_set<int64_t> registers_;
};

void OpReasons(const Op &op, bool last, absl::btree_set<std::string> &reasons) {
  bool epilogue = last && op.p2 == kAddressOfFirstOpAfterInit;
  if (op.name == "Goto" && op.p2 <= op.addr && !epilogue) {
    reasons.insert("loop (backward Goto)");
  }
  if (op.name != "Halt") return;
  if (op.p1 == kConstraintCheck) {
    reasons.insert("check constraint compiled in (ignore_check_constraints?)");
  } else if (op.p1 != kHaltOk && op.p1 != kConstraintForeignKey &&
             op.p1 != kConstraintNotNull && op.p1 != kConstraintPrimaryKey &&
             op.p1 != kConstraintUnique) {
    reasons.insert(absl::StrCat("Halt with code ", op.p1));
  }
}

Verdict Classify(const Schema &schema, std::string_view sql,
                 const std::vector<Op> &ops, const Allowed &allowed) {
  Verdict verdict;
  TextReasons(sql, verdict.reasons);
  verdict.conflict_in_text = ConflictClauseInText(sql);
  Split split = SplitProgram(ops);
  absl::flat_hash_map<int64_t, Cursor> cursors = CursorsOf(split.main);
  TableReasons(schema, split, verdict.reasons);
  SeekReasons(schema, split, cursors, verdict.reasons);
  verdict.conflict_in_operands = ConflictInOperands(split.main, cursors);
  if (verdict.conflict_in_operands) {
    verdict.reasons.insert("conflict clause or unique-key update (operands)");
  }
  verdict.foreign_key_check = split.foreign_key_check;
  ColumnRegisters from_column;
  for (size_t i = 0; i < split.main.size(); ++i) {
    const Op &op = split.main[i];
    if (!allowed.contains(op.name)) {
      verdict.reasons.insert(
          absl::StrCat(CategoryOf(op.name), " (", op.name, ")"));
      continue;
    }
    from_column.See(op);
    if ((op.name == "IsNull" || op.name == "NotNull") &&
        from_column.Holds(op.p1)) {
      verdict.reasons.insert("test of NULL on a column");
    }
    OpReasons(op, i + 1 == split.main.size(), verdict.reasons);
  }
  return verdict;
}

// ---------------------------------------------------------------------------
// The statements: normalised, and the list of those still to test.

std::string Normalize(std::string_view sql) {
  return absl::StrJoin(
      absl::StrSplit(sql, absl::ByAnyChar(" \t\r\n"), absl::SkipEmpty()), " ");
}

// The text of the list file: each statement wrapped at 80 columns, then a
// line `| todo`, as dcfs/query_plan_allowlist.txt does.
std::string Wrap(const std::string &normalized) {
  std::string out;
  std::string line;
  for (std::string_view word : absl::StrSplit(normalized, ' ')) {
    if (!line.empty() && line.size() + 1 + word.size() > kWrapColumns) {
      absl::StrAppend(&out, line, "\n");
      line.clear();
    }
    if (!line.empty()) line.push_back(' ');
    absl::StrAppend(&line, word);
  }
  absl::StrAppend(&out, line, "\n| todo\n");
  return out;
}

absl::StatusOr<absl::btree_set<std::string>> ReadTodo() {
  constexpr std::string_view kPaths[] = {
      "dcfs/testonly/sql_exhaustive_todo.txt",
      "sql_exhaustive_todo.txt",
  };
  std::optional<std::string> content;
  for (std::string_view path : kPaths) {
    absl::StatusOr<std::string> read = ReadFileToString(path);
    if (read.ok()) {
      content = *read;
      break;
    }
  }
  if (!content.has_value()) {
    return NotFoundErrorBuilder()
           << "dcfs/testonly/sql_exhaustive_todo.txt not found";
  }
  absl::btree_set<std::string> todo;
  std::string current;
  for (std::string_view raw : absl::StrSplit(*content, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || line.starts_with("#")) continue;
    if (line.starts_with("|")) {
      todo.insert(Normalize(current));
      current.clear();
      continue;
    }
    if (!current.empty()) current.push_back(' ');
    absl::StrAppend(&current, line);
  }
  if (!current.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the list ends with a statement and no `|`: " << current;
  }
  return todo;
}

// The statements that have an exhaustive test: those the entries of
// dcfs/testonly/sql_entries.cc declare, which sql_exhaustive_test checks
// are the ones their function prepares.
const absl::btree_set<std::string> &ExhaustivelyTested() {
  static const absl::NoDestructor<absl::btree_set<std::string>> kTested([] {
    absl::btree_set<std::string> tested;
    for (const SqlEntry &entry : SqlEntries()) {
      for (std::string_view sql : entry.statements) {
        tested.insert(Normalize(sql));
      }
    }
    return tested;
  }());
  return *kTested;
}

// ---------------------------------------------------------------------------
// A database for the fixtures.

absl::StatusOr<sqlite3::Connection> Scratch() {
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  RETURN_IF_ERROR(conn.ExecScript(
      "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL, b INTEGER,"
      " c INTEGER, UNIQUE (a, b)) STRICT;"
      "CREATE INDEX t_c ON t (c);"
      "CREATE TABLE u (x INTEGER PRIMARY KEY, y INTEGER) STRICT;"
      "CREATE TABLE child (id INTEGER PRIMARY KEY,"
      " p INTEGER REFERENCES t (id)) STRICT;"
      "CREATE TABLE cascading (id INTEGER PRIMARY KEY,"
      " p INTEGER REFERENCES t (id) ON DELETE CASCADE) STRICT;"
      "CREATE TABLE trig (id INTEGER PRIMARY KEY, v INTEGER) STRICT;"
      "CREATE TRIGGER trig_u AFTER UPDATE ON trig BEGIN"
      " UPDATE u SET y = 1 WHERE x = 1; END;"
      "CREATE TABLE chk (id INTEGER PRIMARY KEY,"
      " v INTEGER CHECK (v > 0)) STRICT;"
      "CREATE TABLE par (id INTEGER PRIMARY KEY) STRICT;"
      "CREATE TABLE kid (id INTEGER PRIMARY KEY,"
      " p INTEGER REFERENCES par (id)) STRICT;"
      "CREATE TABLE auto (id INTEGER PRIMARY KEY AUTOINCREMENT,"
      " v INTEGER) STRICT;"
      "PRAGMA ignore_check_constraints = ON;"));
  return conn;
}

struct Fixture {
  std::string_view sql = {};
  // Empty: simple. Otherwise a substring that one of the reasons has.
  std::string_view reason = {};
  // Whether the text and the operands each see a conflict clause.
  bool conflict = false;
  // Whether the operands of the program show it too.
  bool operands_see = true;
};

const std::vector<Fixture> &Fixtures() {
  static const absl::NoDestructor<std::vector<Fixture>> kFixtures(std::vector<
                                                                  Fixture>{
      // Simple: rules 1 to 6 all hold.
      {.sql = "SELECT a FROM t WHERE id = ?"},
      {.sql = "SELECT a, c FROM t WHERE a = ? AND b = ?"},
      {.sql = "UPDATE u SET y = ? WHERE x = ?"},
      {.sql = "UPDATE t SET c = 5 WHERE id = ?"},
      {.sql = "DELETE FROM u WHERE x = ?"},
      {.sql = "INSERT INTO u (x, y) VALUES (?, ?)"},
      {.sql = "INSERT INTO t (a, b, c) VALUES (?, ?, ?)"},
      // Rule 1.
      {.sql = "SELECT t.a FROM t, u WHERE t.id = ? AND u.x = ?",
       .reason = "more than one table"},
      {.sql = "SELECT a FROM t WHERE id = (SELECT x FROM u WHERE x = ?)",
       .reason = "subquery"},
      {.sql = "SELECT a FROM t WHERE id = ? AND EXISTS (SELECT 1 FROM u "
              "WHERE x = ?)",
       .reason = "EXISTS"},
      {.sql = "SELECT a FROM t WHERE id = ? AND a IN (SELECT y FROM u)",
       .reason = "subquery"},
      {.sql = "WITH w AS (SELECT 1) SELECT a FROM t WHERE id = ?",
       .reason = "WITH"},
      {.sql = "SELECT a FROM t WHERE id = ? UNION ALL SELECT y FROM u "
              "WHERE x = ?",
       .reason = "UNION"},
      // Rule 2.
      {.sql = "SELECT a FROM t WHERE a = ?",
       .reason = "seek not by a whole unique key"},
      {.sql = "SELECT a FROM t WHERE id > ?", .reason = "range"},
      {.sql = "SELECT a FROM t WHERE c = ?",
       .reason = "seek not by a whole unique key"},
      {.sql = "SELECT a FROM t WHERE id = ? OR id = ?", .reason = "loop"},
      // A unique key written is checked against the others: logic.
      {.sql = "UPDATE t SET a = ? WHERE id = ?", .reason = "unique-key update"},
      {.sql = "UPDATE u SET y = ?", .reason = "loop"},
      // Rule 3.
      {.sql = "SELECT COUNT(*) FROM t WHERE id = ?", .reason = "COUNT"},
      {.sql = "SELECT a FROM t WHERE id = ? GROUP BY a", .reason = "GROUP"},
      {.sql = "SELECT a FROM t WHERE id = ? ORDER BY a", .reason = "ORDER"},
      {.sql = "SELECT a FROM t WHERE id = ? LIMIT 1", .reason = "LIMIT"},
      // Rule 4.
      {.sql = "UPDATE t SET a = CASE WHEN ? THEN 1 ELSE 2 END WHERE id = ?",
       .reason = "CASE"},
      {.sql = "UPDATE t SET b = COALESCE(?, b) WHERE id = ?",
       .reason = "COALESCE"},
      {.sql = "SELECT a FROM t WHERE id = ? AND b IS NULL",
       .reason = "NULL on a column"},
      {.sql = "UPDATE t SET a = a + 1 WHERE id = ?", .reason = "computation"},
      // Rule 5.
      {.sql = "INSERT OR IGNORE INTO u (x, y) VALUES (?, ?)", .conflict = true},
      {.sql = "INSERT OR REPLACE INTO u (x, y) VALUES (?, ?)",
       .conflict = true},
      {.sql = "INSERT INTO u (x, y) VALUES (?, ?) ON CONFLICT (x) DO "
              "UPDATE SET y = excluded.y",
       .conflict = true},
      {.sql = "INSERT INTO u (x, y) VALUES (?, ?) ON CONFLICT DO NOTHING",
       .conflict = true},
      // No unique key is written, so no check is compiled: only the text
      // sees the clause.
      {.sql = "UPDATE OR IGNORE u SET y = ? WHERE x = ?",
       .conflict = true,
       .operands_see = false},
      {.sql = "UPDATE OR IGNORE t SET a = ? WHERE id = ?", .conflict = true},
      {.sql = "INSERT OR IGNORE INTO t (a, b, c) VALUES (?, ?, ?)",
       .conflict = true},
      // Rule 6.
      {.sql = "UPDATE trig SET v = ? WHERE id = ?", .reason = "trigger"},
      {.sql = "DELETE FROM t WHERE id = ?", .reason = "foreign-key action"},
      // A foreign-key check is no action (russ's rule 6 names the action):
      // of a child's row that comes or goes, of a parent's row that goes.
      {.sql = "INSERT INTO child (id, p) VALUES (?, ?)"},
      {.sql = "DELETE FROM kid WHERE id = ?"},
      {.sql = "UPDATE kid SET p = ? WHERE id = ?"},
      {.sql = "DELETE FROM par WHERE id = ?"},
      // A CHECK of the schema is not the statement's logic either.
      {.sql = "INSERT INTO chk (id, v) VALUES (?, ?)"},
      // Nor is AUTOINCREMENT's upkeep of sqlite_sequence.
      {.sql = "INSERT INTO auto (v) VALUES (?)"},
      {.sql = "INSERT INTO auto (id, v) VALUES (?, ?)"},
      {.sql = "UPDATE auto SET v = ? WHERE id = ?"},
      // A filter beside the key is logic: the mistake sits in it.
      {.sql = "UPDATE u SET y = ? WHERE x = ? AND y = 1",
       .reason = "comparison or range"},
  });
  return *kFixtures;
}

bool HasReason(const Verdict &verdict, std::string_view part) {
  return absl::c_any_of(verdict.reasons, [&](const std::string &reason) {
    return absl::StrContains(reason, part);
  });
}

// ---------------------------------------------------------------------------
// The gate.

// A statement of dcfs and what the classifier said of it.
struct Judged {
  std::string normalized = {};
  bool simple = false;
  std::string reasons = {};
};

// What is wrong with the list: a statement that is not simple has an
// exhaustive test or a line of the list, and a line of the list is of a
// statement that is not simple and has none.
std::vector<std::string> GateProblems(
    const std::vector<Judged> &judged, const absl::btree_set<std::string> &todo,
    const absl::btree_set<std::string> &tested) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> seen;
  for (const Judged &j : judged) {
    seen.insert(j.normalized);
    bool listed = todo.contains(j.normalized);
    bool has_test = tested.contains(j.normalized);
    if (j.simple && listed) {
      problems.push_back(absl::StrCat(
          "on the list but simple, take the line off: ", j.normalized));
    } else if (!j.simple && has_test && listed) {
      problems.push_back(absl::StrCat(
          "has an exhaustive test and is on the list, take the line off: ",
          j.normalized));
    } else if (!j.simple && !has_test && !listed) {
      problems.push_back(absl::StrCat(
          "has logic (", j.reasons,
          ") and has no exhaustive test: write one, or (if it is new) add it "
          "to dcfs/testonly/sql_exhaustive_todo.txt with a Grows: trailer: ",
          j.normalized));
    }
  }
  for (const std::string &line : todo) {
    if (!seen.contains(line)) {
      problems.push_back(
          absl::StrCat("on the list, no such statement: ", line));
    }
  }
  return problems;
}

// The first of russ's six rules that a reason breaks, for the report; 0 for
// a reason none of the six names (an opcode off the list, a Halt code). A
// heuristic of names: an extra comparison is the WHERE (rule 2), a sorter or
// a CASE's branch is rule 3 or 4, a temporary table comes from a subquery.
int RuleOf(std::string_view reason) {
  auto has = [&](std::string_view part) {
    return absl::StrContains(reason, part);
  };
  for (std::string_view part :
       {"more than one table", "subquery", "text: JOIN", "text: EXISTS",
        "text: WITH", "text: UNION", "text: INTERSECT", "text: EXCEPT",
        "INSERT ... SELECT", "OpenEphemeral", "OpenAutoindex"}) {
    if (has(part)) return kRuleOneTableNoSubquery;
  }
  for (std::string_view part : {"seek not by", "loop", "comparison or range"}) {
    if (has(part)) return kRuleWholeUniqueKey;
  }
  for (std::string_view part :
       {"aggregate", "sorter", "text: ORDER", "text: LIMIT", "text: OFFSET",
        "text: GROUP", "text: HAVING", "text: DISTINCT", "text: COUNT",
        "text: MAX", "text: MIN", "text: SUM", "text: AVG", "text: TOTAL"}) {
    if (has(part)) return kRuleNoAggregateOrderOrLimit;
  }
  for (std::string_view part : {"computation", "branch or logic", "function",
                                "test of NULL", "text: CASE", "text: COALESCE",
                                "text: IFNULL", "text: NULLIF", "text: CAST"}) {
    if (has(part)) return kRuleNoComputation;
  }
  if (has("conflict clause")) return kRuleNoConflictClause;
  if (has("trigger") || has("foreign-key action")) {
    return kRuleNoTriggerOrAction;
  }
  return kNoRule;
}

// ---------------------------------------------------------------------------
// The tests.

// The gate refuses each way it can be wrong, and passes the rest.
TEST(SqlSimpleGate, EachWayTheListCanBeWrongIsRefused) {
  std::vector<Judged> judged = {
      {.normalized = "listed logic", .simple = false, .reasons = "r"},
      {.normalized = "unlisted logic", .simple = false, .reasons = "r"},
      {.normalized = "listed simple", .simple = true, .reasons = ""},
      {.normalized = "unlisted simple", .simple = true, .reasons = ""},
      {.normalized = "tested and listed", .simple = false, .reasons = "r"},
      {.normalized = "tested, not listed", .simple = false, .reasons = "r"},
  };
  absl::btree_set<std::string> todo = {"listed logic", "listed simple",
                                       "tested and listed", "no such"};
  absl::btree_set<std::string> tested = {"tested and listed",
                                         "tested, not listed"};
  std::vector<std::string> problems = GateProblems(judged, todo, tested);
  std::string all = absl::StrJoin(problems, "\n");
  EXPECT_EQ(problems.size(), kProblemsOfTheGateFixture) << all;
  EXPECT_TRUE(absl::StrContains(all, "no exhaustive test: write one")) << all;
  EXPECT_TRUE(absl::StrContains(all, "unlisted logic")) << all;
  EXPECT_TRUE(absl::StrContains(all,
                                "but simple, take the line off: listed "
                                "simple"))
      << all;
  EXPECT_TRUE(absl::StrContains(all, "exhaustive test and is on the list"))
      << all;
  EXPECT_TRUE(absl::StrContains(all, "no such statement: no such")) << all;
  EXPECT_TRUE(
      GateProblems({judged[0], judged[3], judged[5]}, {"listed logic"}, tested)
          .empty());
}

class SqlSimpleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(real_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    SourceIdentity source;
    source.uuid.fill(1);
    ASSERT_TRUE(Migrate(real_, RootIdentity{.source = source,
                                            .backing_ino = 2,
                                            .backing_gen = 0,
                                            .btime = std::nullopt})
                    .ok());
    // A CHECK of the schema is no logic of the statement: EXPLAIN of an
    // INSERT or UPDATE then leaves its code out (SQLITE_IgnoreChecks, 3.53.4,
    // sqlite3GenerateConstraintChecks and sqlite3Update in sqlite3.c). EXPLAIN
    // runs nothing.
    ASSERT_TRUE(real_.Exec("PRAGMA ignore_check_constraints = ON").ok());
    ASSERT_OK_AND_ASSIGN(real_schema_, ReadSchema(real_));
    ASSERT_OK_AND_ASSIGN(real_plain_, WithoutAutoincrement(real_));
    ASSERT_OK_AND_ASSIGN(real_plain_schema_, ReadSchema(real_plain_));
    ASSERT_OK_AND_ASSIGN(scratch_, Scratch());
    ASSERT_OK_AND_ASSIGN(scratch_schema_, ReadSchema(scratch_));
    ASSERT_OK_AND_ASSIGN(scratch_plain_, WithoutAutoincrement(scratch_));
    ASSERT_OK_AND_ASSIGN(scratch_plain_schema_, ReadSchema(scratch_plain_));
  }

  // The verdict on `sql`, judged on its program over the schema without
  // AUTOINCREMENT, and told if its program over the real one keeps
  // sqlite_sequence.
  absl::StatusOr<Verdict> Judge(sqlite3::Connection &real,
                                const Schema &real_schema,
                                sqlite3::Connection &plain,
                                const Schema &plain_schema,
                                std::string_view sql, const Allowed &allowed) {
    ASSIGN_OR_RETURN(std::vector<Op> real_ops, Explain(real, sql));
    ASSIGN_OR_RETURN(std::vector<Op> ops, Explain(plain, sql));
    Verdict verdict = Classify(plain_schema, sql, ops, allowed);
    verdict.autoincrement = absl::c_any_of(real_ops, [&](const Op &op) {
      auto object = real_schema.by_root.find(op.p2);
      return (op.name == "OpenRead" || op.name == "OpenWrite") &&
             object != real_schema.by_root.end() &&
             object->second.table == "sqlite_sequence";
    });
    program_ = ProgramText(ops);
    return verdict;
  }

  absl::StatusOr<Verdict> OfFixture(std::string_view sql,
                                    const Allowed &allowed) {
    return Judge(scratch_, scratch_schema_, scratch_plain_,
                 scratch_plain_schema_, sql, allowed);
  }

  static std::string ProgramText(const std::vector<Op> &ops) {
    // What a failing fixture shows: the program it was judged on.
    std::vector<std::string> shown;
    shown.reserve(ops.size());
    for (const Op &op : ops) {
      shown.push_back(absl::StrCat(op.name, ":", op.p1, ",", op.p2, ",", op.p3,
                                   ",", op.p4, ",", op.p5));
    }
    return absl::StrJoin(shown, " ");
  }

  sqlite3::Connection real_;
  sqlite3::Connection real_plain_;
  std::string program_;
  Schema real_schema_;
  Schema real_plain_schema_;
  sqlite3::Connection scratch_;
  sqlite3::Connection scratch_plain_;
  Schema scratch_schema_;
  Schema scratch_plain_schema_;
};

// The allow-list was read against one SQLite. Another one may give an opcode
// another meaning with the same name, which is the hole.
TEST(SqlSimpleVersion, TheLibraryIsTheOneTheOpcodeListWasReadAgainst) {
  std::vector<std::string_view> names(AllowedOpcodes().begin(),
                                      AllowedOpcodes().end());
  absl::c_sort(names);
  EXPECT_EQ(std::string_view(sqlite3_libversion()), kPinnedSqliteVersion)
      << "the library is SQLite " << sqlite3_libversion()
      << ", the list of opcodes of a simple statement was read against "
      << kPinnedSqliteVersion << ". Look at: (1) src/vdbe.c of the new "
      << "version, the comment and the operands of each of these opcodes, "
      << "against " << kPinnedSqliteVersion << ": " << absl::StrJoin(names, " ")
      << "; (2) the EXPLAIN of the fixtures of this test, which this test "
      << "prints when they fail; (3) the extended result codes of Halt in "
      << "sqlite3.h (275, 787, 1299, 1555, 2067); then change "
      << "kPinnedSqliteVersion.";
}

// Each rule, both ways, and the two detectors of a conflict clause.
TEST_F(SqlSimpleTest, EveryFixtureIsClassifiedAsItsRuleSays) {
  for (const Fixture &fixture : Fixtures()) {
    ASSERT_OK_AND_ASSIGN(Verdict verdict,
                         OfFixture(fixture.sql, AllowedOpcodes()));
    std::string reasons = absl::StrJoin(verdict.reasons, "; ");
    if (fixture.reason.empty() && !fixture.conflict) {
      EXPECT_TRUE(verdict.Simple()) << fixture.sql << ": " << reasons << "\n"
                                    << program_;
      EXPECT_FALSE(verdict.conflict_in_text) << fixture.sql;
      EXPECT_FALSE(verdict.conflict_in_operands) << fixture.sql;
    } else if (fixture.conflict) {
      EXPECT_FALSE(verdict.Simple()) << fixture.sql;
      EXPECT_TRUE(verdict.conflict_in_text) << "text: " << fixture.sql;
      EXPECT_EQ(verdict.conflict_in_operands, fixture.operands_see)
          << "operands: " << fixture.sql;
    } else {
      EXPECT_FALSE(verdict.Simple()) << fixture.sql;
      EXPECT_TRUE(HasReason(verdict, fixture.reason))
          << fixture.sql << " has no reason with `" << fixture.reason
          << "`: " << reasons;
    }
  }
}

// AUTOINCREMENT's upkeep is told, and is no reason.
TEST_F(SqlSimpleTest, AutoincrementIsSeenAndIsNoReason) {
  for (std::string_view sql : {"INSERT INTO auto (v) VALUES (?)",
                               "INSERT INTO auto (id, v) VALUES (?, ?)"}) {
    ASSERT_OK_AND_ASSIGN(Verdict verdict, OfFixture(sql, AllowedOpcodes()));
    EXPECT_TRUE(verdict.autoincrement) << sql << "\n" << program_;
    EXPECT_TRUE(verdict.Simple()) << sql << "\n" << program_;
  }
  ASSERT_OK_AND_ASSIGN(
      Verdict plain,
      OfFixture("INSERT INTO u (x, y) VALUES (?, ?)", AllowedOpcodes()));
  EXPECT_FALSE(plain.autoincrement);
}

// A foreign-key check is seen (and told) but is no reason; an action is.
TEST_F(SqlSimpleTest, AForeignKeyCheckIsSeenAndIsNoReason) {
  for (std::string_view sql :
       {"INSERT INTO child (id, p) VALUES (?, ?)",
        "DELETE FROM kid WHERE id = ?", "DELETE FROM par WHERE id = ?"}) {
    ASSERT_OK_AND_ASSIGN(Verdict verdict, OfFixture(sql, AllowedOpcodes()));
    EXPECT_TRUE(verdict.foreign_key_check) << sql << "\n" << program_;
    EXPECT_TRUE(verdict.Simple()) << sql << "\n" << program_;
  }
  ASSERT_OK_AND_ASSIGN(
      Verdict plain, OfFixture("DELETE FROM u WHERE x = ?", AllowedOpcodes()));
  EXPECT_FALSE(plain.foreign_key_check);
}

// An opcode the list does not name makes a simple statement logic: the
// default is to refuse.
TEST_F(SqlSimpleTest, AnOpcodeNotOnTheListRefuses) {
  Allowed without_column = AllowedOpcodes();
  without_column.erase("Column");
  ASSERT_OK_AND_ASSIGN(
      Verdict verdict,
      OfFixture("SELECT a FROM t WHERE id = ?", without_column));
  EXPECT_FALSE(verdict.Simple());
  EXPECT_TRUE(HasReason(verdict, "unknown opcode (Column)"));
}

// What the gate test reports of the statements, in its output: why each is
// not simple, and the totals by the first of russ's rules a statement breaks.
class Tally {
 public:
  void Count(int index, std::string_view sql, const Verdict &verdict) {
    absl::btree_set<int> rules;
    bool other_reason = false;
    for (const std::string &reason : verdict.reasons) {
      ++histogram_[reason];
      int rule = RuleOf(reason);
      if (rule == kNoRule) {
        other_reason = true;
      } else {
        rules.insert(rule);
      }
    }
    LOG(INFO) << "SQLSIMPLE " << index << " "
              << (verdict.Simple() ? "simple" : "logic")
              << " rules=" << absl::StrJoin(rules, ",")
              << (other_reason ? ",other" : "") << ": "
              << absl::StrJoin(verdict.reasons, "; ")
              << " :: " << Normalize(sql).substr(0, kLoggedCharacters);
    if (verdict.foreign_key_check) ++with_foreign_key_check_;
    if (verdict.autoincrement) ++with_autoincrement_;
    if (verdict.conflict_in_text != verdict.conflict_in_operands &&
        (Has(Tokens(sql), "INSERT") || Has(Tokens(sql), "UPDATE"))) {
      ++conflict_disagreements_;
    }
    if (verdict.Simple()) {
      ++simple_;
      return;
    }
    ++logic_;
    ++first_rule_[rules.empty() ? kNoRule : *rules.begin()];
    if (!other_reason && rules.size() == 1) ++only_rule_[*rules.begin()];
    if (!other_reason && rules.size() == 2) ++two_rules_;
  }

  void Log() const {
    std::vector<std::string> counts;
    for (const auto &[reason, count] : histogram_) {
      counts.push_back(absl::StrCat(count, " x ", reason));
    }
    absl::c_sort(counts);
    LOG(INFO) << "SQLSIMPLE TOTAL statements=" << simple_ + logic_
              << " simple=" << simple_ << " logic=" << logic_
              << " with_foreign_key_check=" << with_foreign_key_check_
              << " with_autoincrement=" << with_autoincrement_
              << " conflict_detectors_disagree=" << conflict_disagreements_;
    LOG(INFO) << "SQLSIMPLE FIRST-RULE-BROKEN " << Table(first_rule_)
              << " (rule 0: only reasons none of the six names)";
    LOG(INFO) << "SQLSIMPLE EXACTLY-ONE-RULE " << Table(only_rule_)
              << "; exactly two rules: " << two_rules_;
    LOG(INFO) << "SQLSIMPLE REASONS " << absl::StrJoin(counts, " | ");
  }

 private:
  static std::string Table(const absl::btree_map<int, int> &by_rule) {
    std::vector<std::string> cells;
    for (const auto &[rule, count] : by_rule) {
      cells.push_back(absl::StrCat("rule ", rule, ": ", count));
    }
    return absl::StrJoin(cells, ", ");
  }

  int simple_ = 0;
  int logic_ = 0;
  int with_foreign_key_check_ = 0;
  int with_autoincrement_ = 0;
  int conflict_disagreements_ = 0;
  int two_rules_ = 0;
  absl::btree_map<std::string, int> histogram_;
  absl::btree_map<int, int> first_rule_;
  absl::btree_map<int, int> only_rule_;
};

// The gate: a statement that is not simple has an exhaustive test or a line
// of the list, and a line of the list is of a statement that is not simple
// and has none.
TEST_F(SqlSimpleTest, EveryStatementWithLogicHasATestOrIsOnTheList) {
  ASSERT_OK_AND_ASSIGN(absl::btree_set<std::string> todo, ReadTodo());
  std::vector<Judged> judged;
  Tally tally;
  int index = 0;
  for (std::string_view sql : AllSqlStatements()) {
    ++index;
    ASSERT_OK_AND_ASSIGN(Verdict verdict,
                         Judge(real_, real_schema_, real_plain_,
                               real_plain_schema_, sql, AllowedOpcodes()));
    tally.Count(index, sql, verdict);
    std::string normalized = Normalize(sql);
    judged.push_back(Judged{.normalized = normalized,
                            .simple = verdict.Simple(),
                            .reasons = absl::StrJoin(verdict.reasons, "; ")});
    if (!verdict.Simple() && !ExhaustivelyTested().contains(normalized)) {
      LOG(INFO) << "SQLSIMPLE TODOENTRY\n" << Wrap(normalized);
    }
  }
  tally.Log();
  std::vector<std::string> problems =
      GateProblems(judged, todo, ExhaustivelyTested());
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

// ---- Schema steps that write rows -------------------------------------------

// The statements of `script`, each as far as the `;` where SQLite says a
// statement is complete (a trigger's body has its own).
std::vector<std::string> SplitScript(std::string_view script) {
  std::vector<std::string> statements;
  size_t from = 0;
  for (size_t at = script.find(';'); at != std::string_view::npos;
       at = script.find(';', at + 1)) {
    std::string candidate(script.substr(from, at + 1 - from));
    if (sqlite3_complete(candidate.c_str()) != 0) {
      statements.push_back(std::move(candidate));
      from = at + 1;
    }
  }
  if (!absl::StripAsciiWhitespace(script.substr(from)).empty()) {
    statements.emplace_back(script.substr(from));
  }
  return statements;
}

// A statement of a script that writes rows, and the tables it writes.
struct WritingStatement {
  std::string sql = {};
  std::string tables = {};
};

// What the authorizer was asked while a statement prepared: the action and
// the name it concerns (a table, for those that matter here).
struct Asked {
  int action = 0;
  std::string name = {};
};

// Whether another table of the database has a foreign key to `table`.
absl::StatusOr<bool> IsReferred(sqlite3::Connection &conn,
                                std::string_view table) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   conn.Prepared("SELECT 1 FROM sqlite_schema AS m,"
                                 " pragma_foreign_key_list(m.name) AS f"
                                 " WHERE m.type = 'table'"
                                 " AND f.\"table\" = ?1 COLLATE NOCASE"
                                 " AND m.name <> ?1 COLLATE NOCASE"));
  RETURN_IF_ERROR(stmt->Bind(1, table));
  ASSIGN_OR_RETURN(bool referred, stmt->Step());
  // Not left to hold the schema, which the statement being judged may drop.
  RETURN_IF_ERROR(stmt->Reset());
  return referred;
}

bool IsDrop(int action) {
  return action == SQLITE_DROP_TABLE || action == SQLITE_DROP_TEMP_TABLE;
}

bool IsCreate(int action) {
  return action == SQLITE_CREATE_TABLE || action == SQLITE_CREATE_TEMP_TABLE;
}

bool IsRowWrite(int action) {
  return action == SQLITE_INSERT || action == SQLITE_UPDATE ||
         action == SQLITE_DELETE;
}

// Whether one thing a statement asked is a write of rows of its table:
// SQLite reports a DROP TABLE as a drop and as a delete of that table, and
// that is a write only of a table that another's foreign key refers to; and
// the table that CREATE TABLE ... AS SELECT makes is filled.
absl::StatusOr<bool> IsWrite(sqlite3::Connection &conn, const Asked &a,
                             bool drops, bool selects) {
  if (drops) {
    ASSIGN_OR_RETURN(bool referred, IsReferred(conn, a.name));
    return referred && (IsRowWrite(a.action) || IsDrop(a.action));
  }
  return IsRowWrite(a.action) || (selects && IsCreate(a.action));
}

// The tables whose rows a statement that asked `asked` writes: those it
// inserts into, updates or deletes from, and its triggers do, the schema's
// own tables left out; the table that CREATE TABLE ... AS SELECT fills; and
// one that DROP TABLE drops while another's foreign key refers to it (the drop
// deletes its rows first, and the deletion cascades). A plain CREATE TABLE,
// the drop of a table that nothing refers to and ALTER TABLE are DDL alone.
absl::StatusOr<std::vector<std::string>> WrittenTables(
    sqlite3::Connection &conn, std::span<const Asked> asked) {
  bool selects = absl::c_any_of(
      asked, [](const Asked &a) { return a.action == SQLITE_SELECT; });
  absl::btree_set<std::string> dropped;
  for (const Asked &a : asked) {
    if (IsDrop(a.action)) dropped.insert(a.name);
  }
  std::vector<std::string> tables;
  for (const Asked &a : asked) {
    if (a.name.empty() || absl::StartsWith(a.name, "sqlite_")) continue;
    ASSIGN_OR_RETURN(bool writes,
                     IsWrite(conn, a, dropped.contains(a.name), selects));
    if (writes && !absl::c_linear_search(tables, a.name)) {
      tables.push_back(a.name);
    }
  }
  return tables;
}

// The statements of `script` that write rows, found by running it on `conn`
// a statement at a time, so that each prepares against what the ones before
// it made. A comment, a column named update_x and DDL are no write.
absl::StatusOr<std::vector<WritingStatement>> WritingStatements(
    sqlite3::Connection &conn, std::string_view script) {
  ::sqlite3 *db = conn.Get();
  std::vector<Asked> asked;
  // A generic lambda, so that no `const char *` is declared here: SQLite's
  // callback takes them.
  sqlite3_set_authorizer(
      db,
      [](void *absl_nonnull noted, int action, auto name, auto, auto, auto) {
        static_cast<std::vector<Asked> *>(noted)->push_back(
            {.action = action,
             .name = std::string(absl::NullSafeStringView(name))});
        return SQLITE_OK;
      },
      &asked);
  absl::Cleanup off = [&] { sqlite3_set_authorizer(db, nullptr, nullptr); };
  std::vector<WritingStatement> writing;
  for (const std::string &sql : SplitScript(script)) {
    asked.clear();
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &stmt,
                           nullptr) != SQLITE_OK) {
      return InternalErrorBuilder()
             << "a step does not prepare: " << sqlite3_errmsg(db);
    }
    if (stmt == nullptr) continue;
    std::vector<Asked> preparing = std::move(asked);
    asked.clear();
    ASSIGN_OR_RETURN(std::vector<std::string> tables,
                     WrittenTables(conn, preparing));
    if (!tables.empty()) {
      writing.push_back({.sql = sql, .tables = absl::StrJoin(tables, ", ")});
    }
    int rc = sqlite3_step(stmt);
    while (rc == SQLITE_ROW) rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
      return InternalErrorBuilder()
             << "a step does not run: " << sqlite3_errmsg(db);
    }
  }
  return writing;
}

// What is wrong with the steps: one whose statement writes rows and has no
// exhaustive entry. A step changes the rows of a cache that an update keeps
// (docs/rules/design/no-backcompat.md). They run in order on one database,
// as a user's cache gets them, which `oldest` makes: the schema of the
// first step's `from`, a release's (OldestKept); the schema of a later step
// has no file, it is what the steps before it make.
std::vector<std::string> StepProblems(
    std::span<const SchemaStep> steps,
    const absl::btree_set<std::string> &tested,
    absl::FunctionRef<absl::StatusOr<sqlite3::Connection>(int)> oldest) {
  std::vector<std::string> problems;
  if (steps.empty()) return problems;
  absl::StatusOr<sqlite3::Connection> conn = oldest(steps.front().from);
  if (!conn.ok()) {
    problems.push_back(absl::StrCat("the schema of the first step, v",
                                    steps.front().from, ": ", conn.status()));
    return problems;
  }
  for (const SchemaStep &step : steps) {
    absl::StatusOr<std::vector<WritingStatement>> writing =
        WritingStatements(*conn, step.sql);
    if (!writing.ok()) {
      problems.push_back(absl::StrCat("schema step from v", step.from, ": ",
                                      writing.status()));
      return problems;
    }
    for (const WritingStatement &w : *writing) {
      if (!tested.contains(Normalize(w.sql))) {
        problems.push_back(absl::StrCat(
            "schema step from v", step.from, " writes rows of ", w.tables,
            " and has no exhaustive test: add an entry to "
            "dcfs/testonly/sql_entries.cc (the SqlEntry's statements name it) "
            "for: ",
            Normalize(w.sql)));
      }
    }
  }
  return problems;
}

TEST(SqlSimpleSteps, AStepThatWritesRowsNeedsAnEntryAndOneOfDdlDoesNot) {
  auto scratch = [](int) { return Scratch(); };
  auto problems = [&](std::string_view sql,
                      const absl::btree_set<std::string> &tested = {}) {
    std::vector<SchemaStep> steps = {{.from = 1, .sql = sql}};
    return absl::StrJoin(StepProblems(steps, tested, scratch), "\n");
  };
  // Not data: DDL, a comment, a column named for an update.
  EXPECT_THAT(
      problems("ALTER TABLE t ADD COLUMN update_x INTEGER;"
               "CREATE INDEX t_x ON t (update_x); -- UPDATE t SET b = 1"),
      IsEmpty());
  std::string update = "UPDATE t SET b = 1 WHERE id = 1;";
  EXPECT_THAT(problems(update),
              HasSubstr("add an entry to dcfs/testonly/sql_entries.cc"));
  // The same statement with an entry that has it passes.
  EXPECT_THAT(problems(update, {Normalize(update)}), IsEmpty());
  // A write that is a trigger's: the statement is a write of both tables.
  EXPECT_THAT(problems("UPDATE trig SET v = 2 WHERE id = 1;"),
              HasSubstr("rows of trig, u"));
  EXPECT_THAT(problems("WITH c AS (SELECT 1) DELETE FROM t;"),
              HasSubstr("rows of t, cascading"));
  // Insert, replace and delete are writes, too.
  EXPECT_THAT(problems("REPLACE INTO u (x, y) VALUES (1, 1);"),
              HasSubstr("rows of u "));
}

// Steps run in order on one database: the second writes a column that only
// the first makes, and there is no schema of the version between them.
TEST(SqlSimpleSteps, ALaterStepSeesWhatTheEarlierOnesMade) {
  std::vector<SchemaStep> steps = {
      {.from = 1, .sql = "ALTER TABLE u ADD COLUMN made INTEGER;"},
      {.from = 2, .sql = "UPDATE u SET made = 1;"},
  };
  // Only the schema of the first step's version exists.
  auto oldest = [](int version) -> absl::StatusOr<sqlite3::Connection> {
    if (version != 1) return NotFoundErrorBuilder() << "no such release";
    return Scratch();
  };
  EXPECT_THAT(StepProblems(steps, {}, oldest),
              ElementsAre(HasSubstr("schema step from v2 writes rows of u")));
}

// What SQLite reports of the statements that are not plain DML.
TEST(SqlSimpleSteps, CreateAsSelectAndDropOfAReferredTableAreWrites) {
  auto problems = [](std::string_view sql) {
    std::vector<SchemaStep> steps = {{.from = 1, .sql = sql}};
    return absl::StrJoin(StepProblems(steps, {}, [](int) { return Scratch(); }),
                         "\n");
  };
  // CREATE TABLE ... AS SELECT fills the table it makes; a plain one does not.
  EXPECT_THAT(problems("CREATE TABLE made AS SELECT x, y FROM u;"),
              HasSubstr("rows of made "));
  EXPECT_THAT(problems("CREATE TABLE plain (a INTEGER, b TEXT) STRICT;"),
              IsEmpty());
  // A drop of a table that nothing refers to is DDL; one that a foreign key
  // refers to deletes its rows first and cascades.
  EXPECT_THAT(problems("DROP TABLE u;"), IsEmpty());
  EXPECT_THAT(problems("DROP TABLE t;"), HasSubstr("rows of t, cascading"));
  EXPECT_THAT(problems("DROP TABLE par;"), HasSubstr("rows of par "));
  EXPECT_THAT(problems("DROP TABLE kid;"), IsEmpty());
  // ALTER TABLE ... DROP COLUMN, a rename and an added column are DDL.
  EXPECT_THAT(problems("ALTER TABLE u DROP COLUMN y;"), IsEmpty());
  EXPECT_THAT(problems("ALTER TABLE u RENAME COLUMN y TO z;"), IsEmpty());
}

// The steps there are: each statement of one that writes rows has an entry.
TEST_F(SqlSimpleTest, EveryStatementOfASchemaStepThatWritesRowsHasAnEntry) {
  auto released = [](int version) -> absl::StatusOr<sqlite3::Connection> {
    ASSIGN_OR_RETURN(sqlite3::Connection conn,
                     sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    ASSIGN_OR_RETURN(std::string schema,
                     ReadFileToString(absl::StrCat(
                         "dcfs/released_schemas/schema_v", version, ".sql")));
    RETURN_IF_ERROR(conn.ExecScript(schema));
    return conn;
  };
  EXPECT_THAT(StepProblems(kSchemaSteps, ExhaustivelyTested(), released),
              IsEmpty());
}

// ---- The complexity of statements, triggers and functions (F3097) ----------

// Blanks `out` from `at` to the end of the line; the index of that newline.
size_t BlankToEndOfLine(std::string &out, size_t at) {
  while (at < out.size() && out[at] != '\n') out[at++] = ' ';
  return at;
}

// Blanks the block comment that starts at `at`, newlines kept; the index
// after it.
size_t BlankBlockComment(std::string &out, size_t at) {
  size_t end = out.find("*/", at + 2);
  end = end == std::string::npos ? out.size() : end + 2;
  for (; at < end; ++at) {
    if (out[at] != '\n') out[at] = ' ';
  }
  return at;
}

// Blanks the contents of the string or character that starts at `at`; the
// index after it.
size_t BlankQuoted(std::string &out, size_t at) {
  char quote = out[at++];
  while (at < out.size() && out[at] != quote && out[at] != '\n') {
    if (out[at] == '\\') out[at++] = ' ';
    if (at < out.size()) out[at++] = ' ';
  }
  return at + 1;
}

// `text` with its comments and the contents of its strings and characters
// blanked, newlines kept: what a scan for names and braces may read.
std::string CodeOnly(std::string_view text) {
  std::string out(text);
  size_t at = 0;
  while (at < out.size()) {
    if (out.compare(at, 2, "//") == 0) {
      at = BlankToEndOfLine(out, at);
    } else if (out.compare(at, 2, "/*") == 0) {
      at = BlankBlockComment(out, at);
    } else if (out[at] == '"' || out[at] == '\'') {
      at = BlankQuoted(out, at);
    } else {
      ++at;
    }
  }
  return out;
}

// The name a function definition's head gives: the words before its first
// `(`, as `Class::Function`, or none for a head that is no function's.
std::optional<std::string> FunctionNameOf(std::string_view head) {
  size_t paren = head.find('(');
  if (paren == std::string_view::npos) return std::nullopt;
  std::string_view before = absl::StripAsciiWhitespace(head.substr(0, paren));
  size_t start = before.size();
  while (start > 0 &&
         (absl::ascii_isalnum(static_cast<unsigned char>(before[start - 1])) ||
          before[start - 1] == '_' || before[start - 1] == ':' ||
          before[start - 1] == '~')) {
    --start;
  }
  std::string_view name = before.substr(start);
  if (name.empty() || name == "operator") return std::nullopt;
  return std::string(name);
}

// Whether `c` can be part of an identifier.
bool IsIdentifierCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The `kSql...` constants `body` names, as whole words.
void NoteStatements(std::string_view body,
                    absl::btree_set<std::string> &names) {
  for (size_t at = body.find("kSql"); at != std::string_view::npos;
       at = body.find("kSql", at + 1)) {
    if (at > 0 && IsIdentifierCharacter(body[at - 1])) continue;
    size_t end = at;
    while (end < body.size() && IsIdentifierCharacter(body[end])) ++end;
    names.insert(std::string(body.substr(at, end - at)));
  }
}

// The index of the `}` that closes the `{` at `open`, or the end of `code`.
size_t ClosingBrace(const std::string &code, size_t open) {
  size_t depth = 0;
  for (size_t at = open; at < code.size(); ++at) {
    if (code[at] == '{') ++depth;
    if (code[at] == '}' && --depth == 0) return at;
  }
  return code.size();
}

// A preprocessor line of `code` with its continuations: the index after it.
size_t PastDirective(const std::string &code, size_t at) {
  while (at < code.size() && (code[at] != '\n' || code[at - 1] == '\\')) {
    ++at;
  }
  return at;
}

// The `{` at `open`, after the head `head` of a definition: a function's body
// is read into `found`, and the index after it returned. A `{` after
// unbalanced parentheses is an argument's, and one after a head with no name
// (a namespace, a class) opens a block whose functions are read.
size_t ReadBrace(
    const std::string &code, size_t open, std::string &head,
    absl::btree_map<std::string, absl::btree_set<std::string>> &found) {
  bool in_arguments =
      std::ranges::count(head, '(') > std::ranges::count(head, ')');
  std::optional<std::string> name = FunctionNameOf(head);
  if (in_arguments || !name.has_value()) {
    if (in_arguments) {
      head.push_back('{');
    } else {
      head.clear();
    }
    return open + 1;
  }
  size_t close = ClosingBrace(code, open);
  std::string_view body = std::string_view(code).substr(open, close - open);
  NoteStatements(body, found[*name]);
  head.clear();
  return close + 1;
}

// The `kSql...` constants each function of `source` (C++) names in its body,
// by the function's name.
absl::btree_map<std::string, absl::btree_set<std::string>> NamesByFunction(
    std::string_view source) {
  std::string code = CodeOnly(source);
  absl::btree_map<std::string, absl::btree_set<std::string>> found;
  std::string head;
  size_t at = 0;
  while (at < code.size()) {
    char c = code[at];
    if (c == '#') {
      at = PastDirective(code, at);
    } else if (c == '{') {
      at = ReadBrace(code, at, head, found);
    } else {
      if (c == ';' || c == '}') {
        head.clear();
      } else {
        head.push_back(c);
      }
      ++at;
    }
  }
  return found;
}

// The names in kAllSqlStatements, in its order (the text of sql_statements.h).
std::vector<std::string> NamesOfAllStatements(std::string_view header) {
  size_t at = header.find("kAllSqlStatements = {");
  size_t end = header.find("};", at);
  std::vector<std::string> names;
  for (std::string_view word :
       absl::StrSplit(header.substr(at + 21, end - at - 21),
                      absl::ByAnyChar(", \n"), absl::SkipEmpty())) {
    names.emplace_back(word);
  }
  return names;
}

// Numbers by `PATH|NAME|KIND`, the form of a row of the list without its
// value: KIND is sql_statement (PATH the header that defines it, NAME its
// constant), sql_function (PATH its file, NAME its name as written) or
// sql_trigger (PATH the schema, NAME its name).
using Numbers = absl::btree_map<std::string, int>;

constexpr std::string_view kComplexityStatement = "sql_statement";
constexpr std::string_view kComplexityFunction = "sql_function";
constexpr std::string_view kComplexityTrigger = "sql_trigger";
constexpr std::string_view kComplexityList = "dcfs/testonly/sql_complexity.txt";
constexpr std::string_view kComplexityRule =
    "docs/rules/style/function-shape-mechanized.md";

std::string ComplexityKey(std::string_view path, std::string_view name,
                          std::string_view kind) {
  return absl::StrCat(path, "|", name, "|", kind);
}

constexpr std::string_view kComplexityFix =
    "fix: split the logic, not the text: a join or a condition fewer";

// The rows of the list, `PATH|NAME|KIND|VALUE`, as numbers.
Numbers ParseComplexityList(std::string_view text) {
  Numbers rows;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || line.starts_with("#")) continue;
    size_t bar = line.rfind('|');
    int value = 0;
    if (bar != std::string_view::npos &&
        absl::SimpleAtoi(line.substr(bar + 1), &value)) {
      rows[std::string(line.substr(0, bar))] = value;
    }
  }
  return rows;
}

// What is wrong with `measured` against the rows `listed`: a number above its
// row (raised), one below it or a row of a thing that is gone (stale), and a
// number above the threshold with no row (new). The list only shrinks.
std::vector<std::string> ComplexityProblems(const Numbers &measured,
                                            const Numbers &listed) {
  std::vector<std::string> problems;
  for (const auto &[key, value] : measured) {
    auto row = listed.find(key);
    if (row == listed.end()) {
      if (value > kComplexityThreshold) {
        problems.push_back(absl::StrCat(
            "new: ", key, " has complexity ", value,
            ", above the threshold of ", kComplexityThreshold, ", and no row; ",
            kComplexityFix, ", do not add a row; see ", kComplexityRule));
      }
    } else if (value > row->second) {
      problems.push_back(
          absl::StrCat("raised: ", key, " has complexity ", value,
                       ", the row says ", row->second, "; ", kComplexityFix,
                       ", do not raise the row; see ", kComplexityRule));
    } else if (value < row->second) {
      problems.push_back(
          value > kComplexityThreshold
              ? absl::StrCat("stale: ", key, "|", row->second, " is now ",
                             value, ": write `", key, "|", value, "` in ",
                             kComplexityList, " (the list only shrinks)")
              : absl::StrCat("stale: ", key, "|", row->second, " is now ",
                             value, ", not above ", kComplexityThreshold,
                             ": delete the row in ", kComplexityList,
                             " (the list only shrinks)"));
    }
  }
  for (const auto &[key, value] : listed) {
    if (!measured.contains(key)) {
      problems.push_back(absl::StrCat(
          "stale: ", key, "|", value,
          " names nothing now (the statement, function or trigger is gone or "
          "renamed): delete the row in ",
          kComplexityList, " (the list only shrinks)"));
    }
  }
  return problems;
}

// The statements of kAllSqlStatements that no function names.
std::vector<std::string> UnnamedStatementProblems(
    const std::vector<std::string> &all,
    const absl::btree_set<std::string> &named) {
  std::vector<std::string> problems;
  for (const std::string &name : all) {
    if (!named.contains(name)) {
      problems.push_back(absl::StrCat(
          name,
          " is in kAllSqlStatements and no function of dcfs/*.cc or "
          "dcfs/*.h names it, so its complexity is no function's; fix: "
          "delete it if nothing runs it, or name it in the function "
          "that does"));
    }
  }
  return problems;
}

// The constants of `names` that `texts` has: what a function runs.
absl::btree_set<std::string> KnownStatements(
    const absl::btree_set<std::string> &names,
    const absl::btree_map<std::string, std::string_view> &texts) {
  absl::btree_set<std::string> known;
  for (const std::string &name : names) {
    if (texts.contains(name)) known.insert(name);
  }
  return known;
}

// The numbers of the functions of `sources` (path to text) that name
// statements of `texts` (constant to text), each over the statements it names
// itself, and the constants any function names.
Numbers FunctionNumbers(
    const absl::btree_map<std::string, std::string> &sources,
    const absl::btree_map<std::string, std::string_view> &texts,
    absl::btree_set<std::string> &named) {
  Numbers numbers;
  for (const auto &[path, source] : sources) {
    for (const auto &[function, found] : NamesByFunction(source)) {
      absl::btree_set<std::string> used = KnownStatements(found, texts);
      if (used.empty()) continue;
      named.insert(used.begin(), used.end());
      std::vector<std::string_view> its;
      for (const std::string &name : used) its.push_back(texts.at(name));
      numbers[ComplexityKey(path, function, kComplexityFunction)] =
          SqlComplexity(its);
    }
  }
  return numbers;
}

// Whether a file of dcfs/ may hold a function that names a statement.
bool IsProductSource(std::string_view path) {
  return (path.ends_with(".cc") || path.ends_with(".h")) &&
         path != "dcfs/sql_statements.h";
}

// The files whose functions may name a statement: every source and header of
// dcfs/ that is not a test, as the build gives them (//dcfs:sql_users), read
// from the directory the test runs in, which holds the files it declares and
// no others. A new file of the product is in it, whatever its name.
absl::StatusOr<absl::btree_map<std::string, std::string>> ProductSources() {
  absl::btree_map<std::string, std::string> sources;
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory("dcfs"));
  for (const std::string &name : names) {
    std::string path = absl::StrCat("dcfs/", name);
    if (!IsProductSource(path)) continue;
    ASSIGN_OR_RETURN(sources[path], ReadFileToString(path));
  }
  return sources;
}

TEST(SqlComplexityList, ARaisedNumberIsRefusedWithBothNumbers) {
  EXPECT_THAT(
      ComplexityProblems({{"a.cc|F|sql_function", 12}},
                         {{"a.cc|F|sql_function", 11}}),
      ElementsAre(HasSubstr("raised: a.cc|F|sql_function has complexity 12, "
                            "the row says 11; fix: split the logic")));
}

TEST(SqlComplexityList, ALoweredNumberIsStaleWithTheLineToWrite) {
  EXPECT_THAT(
      ComplexityProblems({{"a.cc|F|sql_function", 9}},
                         {{"a.cc|F|sql_function", 11}}),
      ElementsAre(HasSubstr("stale: a.cc|F|sql_function|11 is now 9: write "
                            "`a.cc|F|sql_function|9`")));
  EXPECT_THAT(ComplexityProblems({{"a.cc|F|sql_function", 7}},
                                 {{"a.cc|F|sql_function", 11}}),
              ElementsAre(HasSubstr("is now 7, not above 7: delete the row")));
}

TEST(SqlComplexityList, ARightNumberAndOneAtTheThresholdPass) {
  EXPECT_THAT(ComplexityProblems({{"a.cc|F|sql_function", 11},
                                  {"a.cc|G|sql_function", 7},
                                  {"a.cc|H|sql_function", 0}},
                                 {{"a.cc|F|sql_function", 11}}),
              IsEmpty());
}

TEST(SqlComplexityList, ANewNumberAboveTheThresholdIsRefusedWithTheFix) {
  EXPECT_THAT(
      ComplexityProblems({{"a.cc|F|sql_function", 8}}, {}),
      ElementsAre(AllOf(
          HasSubstr("new: a.cc|F|sql_function has complexity 8, above the "
                    "threshold of 7, and no row"),
          HasSubstr("a join or a condition fewer, do not add a row"))));
}

TEST(SqlComplexityList, ARowOfAThingThatIsGoneIsStale) {
  EXPECT_THAT(ComplexityProblems({}, {{"a.cc|F|sql_function", 9}}),
              ElementsAre(HasSubstr("stale: a.cc|F|sql_function|9 names "
                                    "nothing now")));
}

TEST(SqlComplexityList, TheRowsAreParsedWithTheirValues) {
  EXPECT_THAT(ParseComplexityList("# c\n\na.cc|F|sql_function|11\n"
                                  "b.cc|operator||X|sql_function|9\n"),
              ElementsAre(Pair("a.cc|F|sql_function", 11),
                          Pair("b.cc|operator||X|sql_function", 9)));
}

TEST(SqlComplexityList, AStatementNoFunctionNamesIsRefused) {
  EXPECT_THAT(UnnamedStatementProblems({"kSqlA", "kSqlB"}, {"kSqlA"}),
              ElementsAre(HasSubstr("kSqlB is in kAllSqlStatements and no "
                                    "function")));
  EXPECT_THAT(UnnamedStatementProblems({"kSqlA"}, {"kSqlA"}), IsEmpty());
}

TEST(SqlComplexityList, AFunctionOfAnyFileOfTheProductIsMeasured) {
  absl::btree_map<std::string, std::string_view> texts = {
      {"kSqlJoins", "SELECT 1 FROM a JOIN b ON a.x = b.x JOIN c ON c.x = a.x"},
      {"kSqlPlain", "SELECT 1 FROM a WHERE id = ?"}};
  absl::btree_set<std::string> named;
  EXPECT_THAT(
      FunctionNumbers(
          {{"dcfs/one.cc", "int F() { return Q(kSqlJoins, kSqlPlain); }\n"},
           {"dcfs/fourth.cc",
            "int G() { return Q(kSqlJoins); }\n"
            "int H() { return 1; }\n"},
           {"dcfs/new.h", "inline int K() { return Q(kSqlPlain); }\n"}},
          texts, named),
      ElementsAre(Pair("dcfs/fourth.cc|G|sql_function", 2),
                  Pair("dcfs/new.h|K|sql_function", 0),
                  Pair("dcfs/one.cc|F|sql_function", 2)));
  EXPECT_THAT(named, ElementsAre("kSqlJoins", "kSqlPlain"));
}

TEST(SqlComplexityList,
     TheStatementsAFunctionNamesAreItsOwnAndSharedTextCountsOnce) {
  absl::btree_map<std::string, std::string_view> texts = {
      {"kSqlA",
       "SELECT 1 FROM a JOIN b ON b.x = a.x WHERE a.y = ? AND a.z = ?"},
      {"kSqlB",
       "SELECT 2 FROM a JOIN b ON b.x = a.x WHERE a.y = ? AND a.w = ?"}};
  absl::btree_set<std::string> named;
  // The join is shared and counts once, the AND of z and the AND of w are two.
  EXPECT_THAT(FunctionNumbers({{"dcfs/one.cc",
                                "int F() { Q(kSqlA); Q(kSqlB); return 0; }\n"
                                "int G() { return Q(kSqlA); }\n"
                                "int H() { return G(); }\n"}},
                              texts, named),
              ElementsAre(Pair("dcfs/one.cc|F|sql_function", 3),
                          Pair("dcfs/one.cc|G|sql_function", 2)));
}

TEST(SqlComplexityList, TheProductSourcesAreThoseTheTestDeclaresAndHoldNoTest) {
  ASSERT_OK_AND_ASSIGN(auto sources, ProductSources());
  EXPECT_TRUE(sources.contains("dcfs/metadata_cache.cc"));
  EXPECT_TRUE(sources.contains("dcfs/fsck.cc"));
  EXPECT_TRUE(sources.contains("dcfs/metadata_cache.h"));
  EXPECT_FALSE(sources.contains("dcfs/sql_statements.h"));
  for (const auto &[path, text] : sources) {
    EXPECT_FALSE(path.ends_with("_test.cc")) << path;
  }
}

// The gate: every statement, trigger and function is at most the threshold, or
// has a row of the list with its number, which only falls.
TEST_F(SqlSimpleTest, EveryComplexityIsUnderTheThresholdOrListedAndOnlyFalls) {
  ASSERT_OK_AND_ASSIGN(std::string header,
                       ReadFileToString("dcfs/sql_statements.h"));
  std::vector<std::string> names = NamesOfAllStatements(header);
  std::span<const std::string_view> texts = AllSqlStatements();
  ASSERT_EQ(names.size(), texts.size());
  absl::btree_map<std::string, std::string_view> text_of;
  Numbers measured;
  for (size_t i = 0; i < names.size(); ++i) {
    text_of[names[i]] = texts[i];
    measured[ComplexityKey("dcfs/sql_statements.h", names[i],
                           kComplexityStatement)] = SqlComplexity({texts[i]});
  }
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> trigger_names,
      Strings(real_,
              "SELECT name FROM sqlite_schema WHERE type = 'trigger' ORDER BY "
              "rowid",
              0));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> trigger_texts,
      Strings(real_,
              "SELECT sql FROM sqlite_schema WHERE type = 'trigger' ORDER BY "
              "rowid",
              0));
  for (size_t i = 0; i < trigger_names.size(); ++i) {
    measured[ComplexityKey("dcfs/schema.sql", trigger_names[i],
                           kComplexityTrigger)] =
        SqlComplexity({trigger_texts[i]});
  }
  absl::btree_set<std::string> named;
  ASSERT_OK_AND_ASSIGN(auto sources, ProductSources());
  Numbers functions = FunctionNumbers(sources, text_of, named);
  measured.insert(functions.begin(), functions.end());
  ASSERT_OK_AND_ASSIGN(std::string list, ReadFileToString(kComplexityList));
  std::vector<std::string> problems =
      ComplexityProblems(measured, ParseComplexityList(list));
  for (std::string &problem : UnnamedStatementProblems(names, named)) {
    problems.push_back(std::move(problem));
  }
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
