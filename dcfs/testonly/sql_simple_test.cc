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

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/device_id.h"
#include "dcfs/migrate.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// The SQLite whose opcodes kAllowedOpcodes was read against. The test of the
// version fails with what to look at when the library is another one.
constexpr std::string_view kPinnedSqliteVersion = "3.53.4";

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
constexpr size_t kProblemsOfTheGateFixture = 4;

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
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> parents;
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
  constexpr int kForeignKeyParentColumn = 2;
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
  ASSIGN_OR_RETURN(
      std::vector<std::string> parents,
      Strings(conn, absl::StrCat("PRAGMA foreign_key_list(\"", table, "\")"),
              kForeignKeyParentColumn));
  for (const std::string &parent : parents) {
    schema.parents[table].insert(parent);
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

// The main program and, from the second Init on, the subprograms.
struct Split {
  std::vector<Op> main;
  std::vector<Op> subprograms;
};

Split SplitProgram(const std::vector<Op> &ops) {
  Split split;
  bool in_subprogram = false;
  for (size_t i = 0; i < ops.size(); ++i) {
    if (i > 0 && ops[i].name == "Init") in_subprogram = true;
    (in_subprogram ? split.subprograms : split.main).push_back(ops[i]);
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
  TablesOpened opened = OpenedBy(schema, split);
  auto parents = schema.parents.find(opened.primary);
  bool fk_parent_opened = false;
  size_t other_tables = 0;
  for (const std::string &table : opened.tables) {
    if (table == opened.primary) continue;
    if (parents != schema.parents.end() && parents->second.contains(table)) {
      fk_parent_opened = true;
    } else {
      ++other_tables;
    }
  }
  if (other_tables > 0) reasons.insert("more than one table");
  bool fk_op = absl::c_any_of(split.main, [](const Op &op) {
    return op.name == "FkCounter" || op.name == "FkIfZero";
  });
  if (fk_parent_opened || fk_op) reasons.insert("foreign-key check");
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

// The ops of a foreign-key check on a row that goes or comes: from an
// FkIfZero to the FkCounter after it, and the Close of the parent's cursor
// that may follow. Their reads and tests are the check's, not the statement's.
std::vector<bool> ForeignKeyCheckOps(const std::vector<Op> &main) {
  std::vector<bool> inside(main.size(), false);
  for (size_t i = 0; i < main.size(); ++i) {
    if (main[i].name != "FkIfZero") continue;
    size_t end = i;
    while (end < main.size() && main[end].name != "FkCounter") ++end;
    if (end + 1 < main.size() && main[end + 1].name == "Close") ++end;
    for (size_t j = i; j <= end && j < main.size(); ++j) inside[j] = true;
    i = end;
  }
  return inside;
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
    reasons.insert("check constraint");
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
  std::vector<bool> in_fk_check = ForeignKeyCheckOps(split.main);
  ColumnRegisters from_column;
  for (size_t i = 0; i < split.main.size(); ++i) {
    const Op &op = split.main[i];
    if (in_fk_check[i]) continue;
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

// The statements that have an exhaustive test (slice 2 names them here, by
// their text, as the test that runs them is added).
const absl::btree_set<std::string> &ExhaustivelyTested() {
  static const absl::NoDestructor<absl::btree_set<std::string>> kTested;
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
      " v INTEGER CHECK (v > 0)) STRICT;"));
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
      // A foreign-key check alone: logic by default (russ's rule says
      // action; the count of statements that moves is in the report).
      {.sql = "INSERT INTO child (id, p) VALUES (?, ?)",
       .reason = "foreign-key check"},
      // A CHECK of the schema.
      {.sql = "INSERT INTO chk (id, v) VALUES (?, ?)",
       .reason = "check constraint"},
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
    ASSERT_OK_AND_ASSIGN(real_schema_, ReadSchema(real_));
    ASSERT_OK_AND_ASSIGN(scratch_, Scratch());
    ASSERT_OK_AND_ASSIGN(scratch_schema_, ReadSchema(scratch_));
  }

  absl::StatusOr<Verdict> OfFixture(std::string_view sql,
                                    const Allowed &allowed) {
    ASSIGN_OR_RETURN(std::vector<Op> ops, Explain(scratch_, sql));
    return Classify(scratch_schema_, sql, ops, allowed);
  }

  sqlite3::Connection real_;
  Schema real_schema_;
  sqlite3::Connection scratch_;
  Schema scratch_schema_;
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
      EXPECT_TRUE(verdict.Simple()) << fixture.sql << ": " << reasons;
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

// A foreign-key check alone is the only reason of the INSERT of a child: the
// number of dcfs's statements that moves if it counts as simple is in the
// report of the next test.
TEST_F(SqlSimpleTest, AForeignKeyCheckAloneIsOneReason) {
  ASSERT_OK_AND_ASSIGN(
      Verdict verdict,
      OfFixture("INSERT INTO child (id, p) VALUES (?, ?)", AllowedOpcodes()));
  EXPECT_EQ(absl::StrJoin(verdict.reasons, "; "), "foreign-key check");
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

// The gate: a statement that is not simple has an exhaustive test or a line
// of the list, and a line of the list is of a statement that is not simple
// and has none.
TEST_F(SqlSimpleTest, EveryStatementWithLogicHasATestOrIsOnTheList) {
  ASSERT_OK_AND_ASSIGN(absl::btree_set<std::string> todo, ReadTodo());
  std::vector<Judged> judged;
  absl::btree_map<std::string, int> histogram;
  int simple = 0;
  int logic = 0;
  int only_fk_check = 0;
  int check_constraint = 0;
  int conflict_disagreements = 0;
  int index = 0;
  for (std::string_view sql : AllSqlStatements()) {
    ++index;
    std::string normalized = Normalize(sql);
    ASSERT_OK_AND_ASSIGN(std::vector<Op> ops, Explain(real_, sql));
    Verdict verdict = Classify(real_schema_, sql, ops, AllowedOpcodes());
    std::string reasons = absl::StrJoin(verdict.reasons, "; ");
    LOG(INFO) << "SQLSIMPLE " << index << " "
              << (verdict.Simple() ? "simple" : "logic") << ": " << reasons
              << " :: " << normalized.substr(0, kLoggedCharacters);
    for (const std::string &reason : verdict.reasons) ++histogram[reason];
    if (verdict.conflict_in_text != verdict.conflict_in_operands &&
        (Has(Tokens(sql), "INSERT") || Has(Tokens(sql), "UPDATE"))) {
      ++conflict_disagreements;
      LOG(INFO) << "SQLSIMPLE conflict detectors disagree: " << index
                << " text=" << verdict.conflict_in_text
                << " operands=" << verdict.conflict_in_operands;
    }
    judged.push_back(Judged{.normalized = normalized,
                            .simple = verdict.Simple(),
                            .reasons = reasons});
    if (verdict.Simple()) {
      ++simple;
      continue;
    }
    ++logic;
    if (reasons == "foreign-key check") ++only_fk_check;
    if (verdict.reasons.contains("check constraint")) ++check_constraint;
    LOG(INFO) << "SQLSIMPLE TODOENTRY\n" << Wrap(normalized);
  }
  std::vector<std::string> problems =
      GateProblems(judged, todo, ExhaustivelyTested());
  std::vector<std::string> counts;
  for (const auto &[reason, count] : histogram) {
    counts.push_back(absl::StrCat(count, " x ", reason));
  }
  absl::c_sort(counts);
  LOG(INFO) << "SQLSIMPLE TOTAL statements=" << simple + logic
            << " simple=" << simple << " logic=" << logic
            << " logic_with_only_foreign_key_check=" << only_fk_check
            << " logic_with_check_constraint=" << check_constraint
            << " conflict_detectors_disagree=" << conflict_disagreements;
  LOG(INFO) << "SQLSIMPLE REASONS " << absl::StrJoin(counts, " | ");
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
