// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/sql_exhaustive.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/schema.h"
#include "dcfs/testonly/invariant_rules.h"
#include "dcfs/testonly/sql_text.h"
#include "sqlite3.h"

extern "C" {
// (The text pointers as void: only their address is passed on.)
int __real_sqlite3_prepare_v3(sqlite3 *absl_nonnull db,
                              const void *absl_nonnull sql, int size,
                              unsigned int flags,
                              sqlite3_stmt **absl_nonnull stmt,
                              const void **absl_nullable tail);
// The prototype of what the linker's --wrap calls instead.
decltype(__real_sqlite3_prepare_v3) __wrap_sqlite3_prepare_v3;
}

namespace dcfs {
namespace {

// What the wrapped prepare does: notes the text, and prepares `to` where the
// text is `from` and the function prepares it (not the framework, whose own
// preparing of the same text would leave the function's cached).
struct PrepareHook {
  std::string_view from = {};
  std::string_view to = {};
  std::vector<std::string> *absl_nullable record = nullptr;
  bool in_function = false;  // the texts prepared are the function's
  int64_t swaps = 0;         // times `to` was prepared in place of `from`
};

PrepareHook &TheHook() {
  static absl::NoDestructor<PrepareHook> hook;
  return *hook;
}

// ---------------------------------------------------------------------------
// The schema, as SQLite says it.

constexpr std::string_view kInodes = "inodes";
constexpr std::string_view kCacheState = "cache_state";
constexpr int64_t kFirstId = 2;  // 1 is the root, which dcfs never deletes
// The second id is above 32 bits, so that an id cut to 32 bits is the first.
constexpr int64_t kSecondId = (int64_t{1} << 32) + 2;
constexpr int64_t kThirdId = 3;
constexpr size_t kMaxNames = 2;
constexpr uint8_t kSourceUuidByte = 0x5a;
constexpr size_t kTableReserve = 32;
constexpr size_t kNameLength = 40;  // of a statement in a mutant's name
constexpr int kOpcodeColumn = 1;    // of EXPLAIN: addr, opcode, p1, p2, p3, p4
constexpr int kRootColumn = 3;
constexpr int kClearedColumn = 2;  // an OP_Clear's table is its p1
constexpr int kOperandColumn = 5;
constexpr int kTypeColumn = 2;  // of PRAGMA table_info
constexpr int kNotNullColumn = 3;
constexpr int kKeyColumn = 5;
constexpr int kReferencedColumn = 2;  // of PRAGMA foreign_key_list
constexpr int kFromColumn = 3;
constexpr int kOnDeleteColumn = 6;

struct ColumnInfo {
  std::string name;
  bool integer = false;
  bool blob = false;
  bool not_null = false;
  bool references_inodes = false;
  int key = 0;  // position in the primary key, 0 if none
};

struct TableInfo {
  std::string name;
  std::string sql;
  std::vector<ColumnInfo> columns = {};
  std::vector<std::string> column_names = {};  // SqlTable::columns
  std::vector<std::string> cascades_of = {};   // tables whose delete it follows
  std::string insert_sql = {};                 // of one whole row
  std::string select_sql = {};                 // of every row, in column order
  bool fixed = false;  // a row Migrate makes stays: not enumerated
};

absl::StatusOr<sqlite3::Connection> NewConnection(std::string_view script) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  SourceIdentity source;
  source.uuid.fill(kSourceUuidByte);
  RETURN_IF_ERROR(Migrate(conn, RootIdentity{.source = source,
                                             .backing_ino = 2,
                                             .backing_gen = 0,
                                             .btime = std::nullopt}));
  if (!script.empty()) {
    RETURN_IF_ERROR(conn.ExecScript(script));
  }
  return conn;
}

absl::Status ReadColumns(sqlite3::Connection &conn, TableInfo &table) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * info,
      conn.Prepared(absl::StrCat("PRAGMA table_info(", table.name, ")")));
  return info->ForEachRow([&](sqlite3::Statement &row) {
    std::string type = row.Column<std::string>(kTypeColumn);
    table.columns.push_back(
        ColumnInfo{.name = row.Column<std::string>(1),
                   .integer = type == "INTEGER",
                   .blob = type == "BLOB",
                   .not_null = row.Column<int64_t>(kNotNullColumn) != 0,
                   .key = static_cast<int>(row.Column<int64_t>(kKeyColumn))});
    return absl::OkStatus();
  });
}

absl::Status ReadForeignKeys(sqlite3::Connection &conn, TableInfo &table) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * keys,
      conn.Prepared(absl::StrCat("PRAGMA foreign_key_list(", table.name, ")")));
  return keys->ForEachRow([&](sqlite3::Statement &row) {
    if (row.Column<std::string>(kOnDeleteColumn) == "CASCADE") {
      table.cascades_of.push_back(row.Column<std::string>(kReferencedColumn));
    }
    if (row.Column<std::string>(kReferencedColumn) != kInodes) {
      return absl::OkStatus();
    }
    for (ColumnInfo &column : table.columns) {
      if (column.name == row.Column<std::string>(kFromColumn)) {
        column.references_inodes = true;
      }
    }
    return absl::OkStatus();
  });
}

// The statements that insert a row and read every row, and whether the table
// has a row already (Migrate's one-row tables are not enumerated).
absl::Status ReadAccess(sqlite3::Connection &conn, TableInfo &table) {
  std::vector<std::string_view> listed;
  listed.reserve(table.columns.size());
  for (const ColumnInfo &c : table.columns) {
    listed.push_back(c.name);
  }
  table.select_sql = absl::StrCat("SELECT ", absl::StrJoin(listed, ", "),
                                  " FROM ", table.name);
  table.insert_sql = absl::StrCat(
      "INSERT INTO ", table.name, " (", absl::StrJoin(listed, ", "),
      ") VALUES (",
      absl::StrJoin(std::vector<std::string>(listed.size(), "?"), ", "), ")");
  ASSIGN_OR_RETURN(
      sqlite3::Statement * count,
      // (COUNT(1), not COUNT(*): a statement of the cache's own with the same
      // text would be in the connection's cache already, and a mutant of it
      // would not be the one prepared.)
      conn.Prepared(absl::StrCat("SELECT COUNT(1) FROM ", table.name)));
  return count->ForEachRow([&](sqlite3::Statement &row) {
    table.fixed = row.Column<int64_t>(0) > 0 && table.name != kInodes;
    return absl::OkStatus();
  });
}

absl::StatusOr<std::vector<TableInfo>> ReadSchema(sqlite3::Connection &conn) {
  std::vector<TableInfo> tables;
  tables.reserve(kTableReserve);
  ASSIGN_OR_RETURN(sqlite3::Statement * names,
                   conn.Prepared("SELECT name, sql FROM sqlite_schema WHERE "
                                 "type = 'table' AND name NOT LIKE 'sqlite_%' "
                                 "ORDER BY name"));
  RETURN_IF_ERROR(names->ForEachRow([&](sqlite3::Statement &row) {
    tables.push_back(TableInfo{.name = row.Column<std::string>(0),
                               .sql = row.Column<std::string>(1)});
    return absl::OkStatus();
  }));
  for (TableInfo &table : tables) {
    RETURN_IF_ERROR(ReadColumns(conn, table));
    RETURN_IF_ERROR(ReadForeignKeys(conn, table));
    RETURN_IF_ERROR(ReadAccess(conn, table));
  }
  return tables;
}

// The entry's pragmas and own tables (only the tests of the check have any) and
// `script`.
std::string WithSchema(const SqlEntry &entry, std::string_view script) {
  return absl::StrCat(entry.pragmas, ";", entry.schema, ";", script);
}

// A connection of dcfs's schema (and `script`, a mutant of it) with no rows
// but those Migrate leaves in its one-row tables.
absl::StatusOr<sqlite3::Connection> EmptyConnection(std::string_view script) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn, NewConnection(script));
  ASSIGN_OR_RETURN(std::vector<TableInfo> tables, ReadSchema(conn));
  for (const TableInfo &table : tables) {
    if (!table.fixed) {
      RETURN_IF_ERROR(conn.Exec(absl::StrCat("DELETE FROM ", table.name)));
    }
  }
  return conn;
}

SqlCell ParseLiteral(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  if (text.size() > 1 && text.front() == '\'') {
    return std::string(text.substr(1, text.size() - 2));
  }
  int64_t value = 0;
  if (absl::SimpleAtoi(text, &value)) {
    return value;
  }
  return std::monostate{};
}

// ---------------------------------------------------------------------------
// SQL text: tokens, and the mutants they make.

// A mutant: the text a statement is prepared as instead (`to` for `from`), or
// a script that changes the schema.
struct Mutant {
  std::string description = {};
  std::string from = {};
  std::string to = {};
  std::string script = {};
};

// What each text operator needs to know of the schema.
struct Facts {
  absl::btree_map<std::string, std::vector<SqlCell>> domains = {};
  // For a column, the other column of its table that refers to an inode.
  absl::btree_map<std::string, std::string> other_id = {};
  // For a column, the columns next to it in its table that have its type.
  absl::btree_map<std::string, std::vector<std::string>> neighbours = {};
};

// One statement's text, its tokens, and the mutants made of them so far.
struct Text {
  std::string_view sql;
  std::vector<Token> tokens;
  const Facts &facts;
  std::vector<Mutant> &out;

  // `sql` with the tokens [first, last) replaced by `with`.
  void Replace(size_t first, size_t last, std::string_view with,
               std::string_view what) {
    size_t end = last < tokens.size() ? tokens[last].begin : sql.size();
    std::string name = absl::StrCat(sql.substr(0, kNameLength), ": ", what);
    int same = static_cast<int>(absl::c_count_if(out, [&](const Mutant &m) {
      return absl::StartsWith(m.description, name);
    }));
    if (same > 0) {
      absl::StrAppend(&name, " #", same + 1);
    }
    out.push_back(
        Mutant{.description = name,
               .from = std::string(sql),
               .to = absl::StrCat(sql.substr(0, tokens[first].begin), with,
                                  with.empty() ? "" : " ", sql.substr(end))});
  }
};

// Each conjunct of a WHERE or ON, replaced by 1.
void DropConjuncts(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    if (!Is(t.tokens[i], "WHERE") && !Is(t.tokens[i], "ON") &&
        !Is(t.tokens[i], "AND")) {
      continue;
    }
    std::optional<size_t> end = ConjunctEnd(t.tokens, i + 1);
    if (end.has_value() && *end > i + 1) {
      t.Replace(i + 1, *end, "1",
                absl::StrCat("drop conjunct after ", t.tokens[i].text, " (",
                             t.tokens[i + 1].text, " ...)"));
    }
  }
}

std::string_view Neighbour(std::string_view op) {
  static const absl::NoDestructor<
      absl::btree_map<std::string_view, std::string_view>>
      kNeighbour(
          absl::btree_map<std::string_view, std::string_view>{{"=", "!="},
                                                              {"!=", "="},
                                                              {"<>", "="},
                                                              {"<", "<="},
                                                              {"<=", "<"},
                                                              {">", ">="},
                                                              {">=", ">"}});
  auto found = kNeighbour->find(op);
  return found == kNeighbour->end() ? "" : found->second;
}

// = to !=, < to <=, >= to >: each comparison to its neighbour.
void NeighbourComparisons(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    std::string_view other = Neighbour(t.tokens[i].text);
    if (!other.empty()) {
      t.Replace(i, i + 1, other,
                absl::StrCat(t.tokens[i].text, " -> ", other, " after ",
                             i > 0 ? t.tokens[i - 1].text : ""));
    }
  }
}

// The names between the first "(" and the ")" after it, before `end`.
std::vector<std::string> ListedColumns(const std::vector<Token> &tokens,
                                       size_t end) {
  size_t open = 0;
  while (open < end && tokens[open].text != "(") {
    ++open;
  }
  std::vector<std::string> columns;
  for (size_t k = open + 1; k < end && tokens[k].text != ")"; ++k) {
    if (tokens[k].text != ",") {
      columns.emplace_back(Unqualified(tokens[k].text));
    }
  }
  return columns;
}

// The column an INSERT's literal is for: the one at its place in the column
// list (`INSERT INTO t (a, b) VALUES (?, 1)` says b), or "".
std::string ColumnOfInsertedLiteral(const std::vector<Token> &tokens,
                                    size_t at) {
  size_t values = at;
  while (values > 0 && !Is(tokens[values], "VALUES")) {
    --values;
  }
  if (!Is(tokens[values], "VALUES") || values + 1 >= at ||
      tokens[values + 1].text != "(") {
    return "";
  }
  size_t index = 0;
  for (size_t k = values + 2; k < at; ++k) {
    if (tokens[k].text == ")") {
      return "";
    }
    index += tokens[k].text == "," ? 1 : 0;
  }
  std::vector<std::string> columns = ListedColumns(tokens, values);
  return index < columns.size() ? columns[index] : "";
}

// The column a literal is compared with (`col = lit`, `col IN (.., lit)`,
// `CASE col WHEN lit`), or "".
std::string ColumnOfLiteral(const std::vector<Token> &tokens, size_t at) {
  if (!tokens.empty() && Is(tokens.front(), "INSERT")) {
    // A literal of the VALUES list has its column there; any other (in an
    // ON CONFLICT clause, say) is compared with one like any other.
    std::string column = ColumnOfInsertedLiteral(tokens, at);
    if (!column.empty()) {
      return column;
    }
  }
  size_t j = at;
  while (j > 0 && (IsLiteral(tokens[j - 1]) || tokens[j - 1].text == "(" ||
                   tokens[j - 1].text == ",")) {
    --j;
  }
  if (j < 2 || IsLiteral(tokens[j - 2])) {
    return "";
  }
  const Token &op = tokens[j - 1];
  bool compares = Is(op, "IN") || Is(op, "WHEN") || op.text == "=" ||
                  op.text == "!=" || op.text == "<>";
  return compares ? std::string(Unqualified(tokens[j - 2].text)) : "";
}

std::string Literal(const SqlCell &cell) {
  return std::holds_alternative<int64_t>(cell)
             ? absl::StrCat(std::get<int64_t>(cell))
             : absl::StrCat("'", std::get<std::string>(cell), "'");
}

// The other values its column allows: all of them if there are three or
// fewer (with its own), else the next.
std::vector<SqlCell> OtherValues(const Facts &facts, const std::string &column,
                                 const SqlCell &own) {
  std::vector<SqlCell> others;
  auto domain = facts.domains.find(column);
  if (domain != facts.domains.end()) {
    absl::c_copy_if(domain->second, std::back_inserter(others),
                    [&](const SqlCell &v) { return v != own; });
  } else if (std::holds_alternative<int64_t>(own)) {
    others.emplace_back(int64_t{std::get<int64_t>(own) == 1 ? 0 : 1});
  }
  constexpr size_t kAllOthersUpTo = 3;
  if (others.size() + 1 > kAllOthersUpTo) {
    others.resize(1);
  }
  return others;
}

// A literal compared with a column, to another value the column allows.
void OtherLiterals(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    std::string column =
        IsLiteral(t.tokens[i]) ? ColumnOfLiteral(t.tokens, i) : std::string();
    if (column.empty()) {
      continue;
    }
    for (const SqlCell &other :
         OtherValues(t.facts, column, ParseLiteral(t.tokens[i].text))) {
      t.Replace(
          i, i + 1, Literal(other),
          absl::StrCat(column, " ", t.tokens[i].text, " -> ", Literal(other)));
    }
  }
}

// A key column to the other column of its table that refers to an inode.
void OtherIdColumns(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    std::string_view column = Unqualified(t.tokens[i].text);
    auto other = t.facts.other_id.find(std::string(column));
    if (other == t.facts.other_id.end() || IsLiteral(t.tokens[i])) {
      continue;
    }
    std::string qualifier =
        t.tokens[i].text.substr(0, t.tokens[i].text.size() - column.size());
    t.Replace(i, i + 1, absl::StrCat(qualifier, other->second),
              absl::StrCat(column, " -> ", other->second));
  }
}

// The column at `j`, in a select list, replaced by each neighbour of its table.
void SelectedColumn(Text &t, size_t j) {
  const Token &token = t.tokens[j];
  std::string_view column = Unqualified(token.text);
  auto next = t.facts.neighbours.find(std::string(column));
  bool call = j + 1 < t.tokens.size() && t.tokens[j + 1].text == "(";
  bool alias = Is(t.tokens[j - 1], "AS");  // a name given, not a column read
  if (next == t.facts.neighbours.end() || call || alias || IsLiteral(token)) {
    return;
  }
  std::string qualifier =
      token.text.substr(0, token.text.size() - column.size());
  for (const std::string &other : next->second) {
    t.Replace(j, j + 1, absl::StrCat(qualifier, other),
              absl::StrCat("selects ", other, " for ", column));
  }
}

// The columns of the select list that starts at the SELECT in `select`.
void SelectedColumnsOf(Text &t, size_t select) {
  int depth = 0;
  for (size_t j = select + 1; j < t.tokens.size(); ++j) {
    depth += t.tokens[j].text == "(" ? 1 : 0;
    depth -= t.tokens[j].text == ")" ? 1 : 0;
    if (depth < 0 || (depth == 0 && Is(t.tokens[j], "FROM"))) {
      return;
    }
    if (depth == 0) {
      SelectedColumn(t, j);
    }
  }
}

// Each column a SELECT lists replaced by a neighbour of its table.
void SelectedColumns(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    if (Is(t.tokens[i], "SELECT")) {
      SelectedColumnsOf(t, i);
    }
  }
}

// The term [first, last) of an ORDER BY the other way: DESC added, or the
// ASC or DESC it has turned.
void ReverseOrderTerm(Text &t, std::pair<size_t, size_t> term) {
  const Token &end = t.tokens[term.second - 1];
  std::string term_name = t.tokens[term.first].text;
  if (Is(end, "DESC") || Is(end, "ASC")) {
    t.Replace(term.second - 1, term.second, Is(end, "DESC") ? "ASC" : "DESC",
              absl::StrCat("reverse ORDER BY term ", term_name));
  } else {
    t.Replace(term.second - 1, term.second, absl::StrCat(end.text, " DESC"),
              absl::StrCat("reverse ORDER BY term ", term_name));
  }
}

// Each term of ORDER BY dropped (the clause, if it is the only one), or taken
// the other way.
void DropOrderTerms(Text &t) {
  for (size_t i = 0; i + 1 < t.tokens.size(); ++i) {
    if (!Is(t.tokens[i], "ORDER") || !Is(t.tokens[i + 1], "BY")) {
      continue;
    }
    std::vector<std::pair<size_t, size_t>> terms = OrderTerms(t.tokens, i);
    for (size_t k = 0; k < terms.size(); ++k) {
      auto [first, last] = terms[k];
      if (terms.size() == 1) {
        first = i;
      } else if (k == 0) {
        ++last;  // with the comma after it
      } else {
        --first;  // with the comma before it
      }
      t.Replace(
          first, last, "",
          absl::StrCat("drop ORDER BY term ", t.tokens[terms[k].first].text));
      ReverseOrderTerm(t, terms[k]);
    }
  }
}

// The end of the call whose `(` is at `open`: the token of its `)`.
size_t CallEnd(const std::vector<Token> &tokens, size_t open) {
  int depth = 0;
  for (size_t j = open; j < tokens.size(); ++j) {
    depth += tokens[j].text == "(" ? 1 : 0;
    depth -= tokens[j].text == ")" ? 1 : 0;
    if (depth == 0) {
      return j;
    }
  }
  return tokens.size() - 1;
}

// Whether the token at `i` is the name of a call of one of these aggregates.
bool IsAggregateCall(const std::vector<Token> &tokens, size_t i) {
  return i + 1 < tokens.size() && tokens[i + 1].text == "(" &&
         (Is(tokens[i], "MAX") || Is(tokens[i], "MIN") ||
          Is(tokens[i], "COUNT"));
}

// Each LIMIT that takes a parameter, one less (the program passes one more
// than it needs, for a reason: the mutant is the program that forgot it).
void LimitsOneLess(Text &t) {
  for (size_t i = 0; i + 1 < t.tokens.size(); ++i) {
    if (Is(t.tokens[i], "LIMIT") && t.tokens[i + 1].text == "?") {
      t.Replace(i + 1, i + 2, "? - 1", "LIMIT one less");
    }
  }
}

// MAX to MIN and MIN to MAX; an aggregate (COUNT too) over a constant, 0
// (NULL for COUNT, which then counts nothing): the aggregate stays, so that a
// table with no row does not hide the difference.
void AggregateMutants(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    if (!IsAggregateCall(t.tokens, i)) {
      continue;
    }
    std::string_view other;
    if (Is(t.tokens[i], "MAX")) {
      other = "MIN";
    } else if (Is(t.tokens[i], "MIN")) {
      other = "MAX";
    }
    if (!other.empty()) {
      t.Replace(i, i + 1, other, absl::StrCat(t.tokens[i].text, " -> ", other));
    }
    std::string_view constant = Is(t.tokens[i], "COUNT") ? "NULL" : "0";
    t.Replace(i + 2, CallEnd(t.tokens, i + 1), constant,
              absl::StrCat(t.tokens[i].text, " over ", constant));
  }
}

// COALESCE's default (its last argument, a number) to the other of 0 and 1.
void CoalesceDefaults(Text &t) {
  for (size_t i = 0; i + 1 < t.tokens.size(); ++i) {
    if (!Is(t.tokens[i], "COALESCE") || t.tokens[i + 1].text != "(") {
      continue;
    }
    size_t end = CallEnd(t.tokens, i + 1);
    const Token &last = t.tokens[end - 1];
    if (end >= 2 && IsLiteral(last) && t.tokens[end - 2].text == ",") {
      t.Replace(end - 1, end, last.text == "0" ? "1" : "0",
                absl::StrCat("COALESCE default ", last.text, " -> ",
                             last.text == "0" ? "1" : "0"));
    }
  }
}

// The terms of the SET at `at`, as [first, last) token ranges: up to the
// WHERE, FROM or RETURNING of its statement, or the end of its parentheses.
std::vector<std::pair<size_t, size_t>> SetTerms(
    const std::vector<Token> &tokens, size_t at) {
  std::vector<std::pair<size_t, size_t>> terms;
  size_t first = at + 1;
  int depth = 0;
  size_t j = first;
  for (; j < tokens.size(); ++j) {
    depth += tokens[j].text == "(" ? 1 : 0;
    depth -= tokens[j].text == ")" ? 1 : 0;
    if (depth < 0) {
      break;
    }
    if (depth == 0 && (Is(tokens[j], "WHERE") || Is(tokens[j], "FROM") ||
                       Is(tokens[j], "RETURNING"))) {
      break;
    }
    if (depth == 0 && tokens[j].text == ",") {
      terms.emplace_back(first, j);
      first = j + 1;
    }
  }
  if (j > first) {
    terms.emplace_back(first, j);
  }
  return terms;
}

// Each term of a SET (an UPDATE's or an upsert's) dropped; a SET of one term
// keeps its column as it is (`col = col`).
void DropSetTerms(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    if (!Is(t.tokens[i], "SET")) {
      continue;
    }
    std::vector<std::pair<size_t, size_t>> terms = SetTerms(t.tokens, i);
    for (size_t k = 0; k < terms.size(); ++k) {
      auto [first, last] = terms[k];
      std::string column = t.tokens[first].text;
      std::string what = absl::StrCat("drop SET term ", column);
      if (terms.size() == 1) {
        t.Replace(first, last, absl::StrCat(column, " = ", column), what);
        continue;
      }
      if (k == 0) {
        ++last;  // with the comma after it
      } else {
        --first;  // with the comma before it
      }
      t.Replace(first, last, "", what);
    }
  }
}

// The conflict clause of an INSERT dropped: `OR IGNORE` (or REPLACE), and an
// upsert's ON CONFLICT clause to the end of its statement (a plain INSERT,
// which fails on a row there).
void DropConflictClauses(Text &t) {
  for (size_t i = 0; i < t.tokens.size(); ++i) {
    size_t next = i + 1;
    if (next >= t.tokens.size()) {
      break;
    }
    if (Is(t.tokens[i], "INSERT") && Is(t.tokens[next], "OR") &&
        next + 1 < t.tokens.size()) {
      size_t word = next + 1;
      t.Replace(next, word + 1, "",
                absl::StrCat("drop OR ", t.tokens[word].text));
    }
    if (Is(t.tokens[i], "ON") && Is(t.tokens[next], "CONFLICT")) {
      t.Replace(i, t.tokens.size(), "", "drop ON CONFLICT clause");
    }
  }
}

std::vector<Mutant> TextMutants(std::string_view sql, const Facts &facts) {
  std::vector<Mutant> out;
  Text text{.sql = sql, .tokens = Tokenize(sql), .facts = facts, .out = out};
  DropConjuncts(text);
  NeighbourComparisons(text);
  OtherLiterals(text);
  OtherIdColumns(text);
  DropOrderTerms(text);
  SelectedColumns(text);
  LimitsOneLess(text);
  AggregateMutants(text);
  CoalesceDefaults(text);
  DropSetTerms(text);
  DropConflictClauses(text);
  return out;
}

// ---------------------------------------------------------------------------
// What a function can touch, and the rows its databases may have.

// One row a database may have, as the options its cells may take.
struct Slot {
  std::string table;
  std::vector<SqlCells> options;
  std::vector<size_t> references = {};  // columns that name an inode
  size_t id_column = 0;                 // of the inodes table
};

struct Plan {
  // Not copied: the databases made from `empty` name columns that `tables` has.
  Plan() = default;
  ~Plan() = default;
  Plan(const Plan &) = delete;
  Plan(Plan &&) = default;
  Plan &operator=(const Plan &) = delete;
  Plan &operator=(Plan &&) = delete;

  std::vector<TableInfo> tables = {};          // the plan's, inodes first
  absl::btree_set<std::string> deleted = {};   // rows go from these
  absl::btree_set<std::string> triggers = {};  // the program has these in it
  std::vector<Slot> slots = {};
  // The columns, as table.column, that vary: those of a key, those that
  // take all their values, and those of a table that is not enumerated.
  absl::btree_set<std::string> varying = {};
  bool has_stub_rules = false;  // dentries and subvolumes are both in
  SqlDb empty = {};             // the tables with their columns and fixed rows
  Facts facts = {};
  std::vector<int64_t> ids = {};
  std::vector<std::string> names = {};
  // The entry's own lines (SqlEntry::values), by table.column.
  absl::btree_map<std::string, SqlCells> values = {};
  bool symmetric = true;                    // no statement orders ids or names
  bool names_ordered = false;               // one orders by name
  bool rowid_matters = false;               // one orders by rowid
  std::vector<std::string> problems = {};   // of the entry, found building it
  int rows_max = kSqlDefaultRowsMax;        // of this scope
  size_t attribute_tuples = 0;              // of the tuples, the first these
  std::vector<SqlTuple> extra_tuples = {};  // and these, after them
  std::vector<int64_t> limits = {};         // the values of a limit argument
  std::vector<SqlTuple> cache_states = {};  // SqlScopeShape's
  // The tables that may have rows in this scope (all, if none): the others
  // are in the plan, empty, and compared.
  std::vector<std::string> shape_tables = {};
  std::vector<std::string> fixed = {};  // table.column the scope holds still
  std::string arguments = {};           // the kinds of the arguments here
  bool durable = false;                 // the function nests in a kSync one
};

const TableInfo *absl_nullable Find(const std::vector<TableInfo> &tables,
                                    std::string_view name) {
  auto at = absl::c_find_if(tables,
                            [&](const TableInfo &t) { return t.name == name; });
  return at == tables.end() ? nullptr : &*at;
}

// The tables a statement reads or writes (an OP_Clear, which is what a
// `DELETE FROM t` alone is, writes) and, with its triggers and cascades,
// deletes from, and the triggers its program has in it (a trigger no event of
// the statement can set off is not in it).
absl::Status Touches(sqlite3::Connection &conn, std::string_view sql,
                     absl::btree_set<std::string> &touched, Plan &plan) {
  absl::btree_map<int64_t, std::string> by_root;
  ASSIGN_OR_RETURN(sqlite3::Statement * pages,
                   conn.Prepared("SELECT rootpage, tbl_name FROM sqlite_schema "
                                 "WHERE rootpage > 0"));
  RETURN_IF_ERROR(pages->ForEachRow([&](sqlite3::Statement &row) {
    by_root[row.Column<int64_t>(0)] = row.Column<std::string>(1);
    return absl::OkStatus();
  }));
  ASSIGN_OR_RETURN(sqlite3::Statement * explained,
                   conn.Prepared(absl::StrCat("EXPLAIN ", sql)));
  return explained->ForEachRow([&](sqlite3::Statement &row) {
    std::string opcode = row.Column<std::string>(kOpcodeColumn);
    std::string operand = row.Column<std::string>(kOperandColumn);
    std::string_view trigger = operand;
    if (absl::ConsumePrefix(&trigger, "-- TRIGGER ")) {
      plan.triggers.insert(std::string(trigger));
    }
    if (opcode == "Delete") {
      plan.deleted.insert(operand);
    }
    auto table = by_root.find(row.Column<int64_t>(kRootColumn));
    if ((opcode == "OpenRead" || opcode == "OpenWrite") &&
        table != by_root.end()) {
      touched.insert(table->second);
    }
    auto cleared = by_root.find(row.Column<int64_t>(kClearedColumn));
    if (opcode == "Clear" && cleared != by_root.end()) {
      touched.insert(cleared->second);
      plan.deleted.insert(cleared->second);
    }
    return absl::OkStatus();
  });
}

std::vector<uint8_t> Bytes(const std::string &text) {
  return {text.begin(), text.end()};
}

absl::Status BindCell(sqlite3::Statement &stmt, int index,
                      const ColumnInfo &column, const SqlCell &cell) {
  if (const int64_t *number = std::get_if<int64_t>(&cell)) {
    return stmt.Bind(index, *number);
  }
  if (const std::string *text = std::get_if<std::string>(&cell)) {
    return column.blob
               ? stmt.Bind(index, std::span<const uint8_t>(Bytes(*text)))
               : stmt.Bind(index, std::string_view(*text));
  }
  return stmt.Null(index);
}

SqlCells ReadCells(sqlite3::Statement &row, const TableInfo &table) {
  SqlCells cells;
  for (size_t i = 0; i < table.columns.size(); ++i) {
    int index = static_cast<int>(i);
    if (row.ColumnIsNull(index)) {
      cells.emplace_back();
    } else if (table.columns[i].integer) {
      cells.emplace_back(row.Column<int64_t>(index));
    } else {
      cells.emplace_back(row.Column<std::string>(index));
    }
  }
  return cells;
}

absl::StatusOr<std::vector<SqlCells>> ReadRows(sqlite3::Connection &conn,
                                               const TableInfo &table) {
  std::vector<SqlCells> rows;
  ASSIGN_OR_RETURN(sqlite3::Statement * select,
                   conn.Prepared(table.select_sql));
  RETURN_IF_ERROR(select->ForEachRow([&](sqlite3::Statement &row) {
    rows.push_back(ReadCells(row, table));
    return absl::OkStatus();
  }));
  return rows;
}

absl::Status InsertRow(sqlite3::Connection &conn, const TableInfo &table,
                       const SqlCells &cells) {
  ASSIGN_OR_RETURN(sqlite3::Statement * insert,
                   conn.Prepared(table.insert_sql));
  for (size_t i = 0; i < cells.size(); ++i) {
    RETURN_IF_ERROR(
        BindCell(*insert, static_cast<int>(i) + 1, table.columns[i], cells[i]));
  }
  return insert->ExecuteOnce();
}

// Whether SQLite takes the row (its CHECKs; the foreign keys are the scope's).
bool Accepts(sqlite3::Connection &scratch, const TableInfo &table,
             const SqlCells &cells) {
  absl::Status ended = scratch.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(InsertRow(scratch, table, cells));
    return AbortedErrorBuilder() << "rolled back";
  });
  return ended.code() == absl::StatusCode::kAborted;
}

// ---------------------------------------------------------------------------
// The scope: for each table, the rows it may have.

// Moves `pick` to the next of the combinations whose k-th choice is below
// sizes[k]; false once they have all been, with `pick` back at zeros.
bool NextCombination(std::vector<size_t> &pick,
                     const std::vector<size_t> &sizes) {
  for (size_t k = pick.size(); k-- > 0;) {
    if (++pick[k] < sizes[k]) {
      return true;
    }
    pick[k] = 0;
  }
  return false;
}

std::string Show(const SqlCell &cell);
std::string Show(const std::vector<SqlCells> &rows);

// The tuples of a scope: the first of the global ones that it takes, then
// its entry's own.
std::vector<SqlTuple> TuplesOf(const Plan &plan) {
  const std::vector<SqlTuple> &all = SqlAttributeTuples();
  std::vector<SqlTuple> tuples(
      all.begin(), all.begin() + static_cast<std::ptrdiff_t>(std::min(
                                     plan.attribute_tuples, all.size())));
  tuples.insert(tuples.end(), plan.extra_tuples.begin(),
                plan.extra_tuples.end());
  return tuples;
}

// The line of a column: the entry's own, else the values table's.
std::optional<std::vector<SqlCell>> LineOf(const Plan &plan,
                                           std::string_view table,
                                           std::string_view column) {
  auto own = plan.values.find(absl::StrCat(table, ".", column));
  if (own != plan.values.end()) {
    return own->second;
  }
  if (SqlIsAttributeColumn(column) && plan.attribute_tuples > 0 &&
      (plan.attribute_tuples < SqlAttributeTuples().size() ||
       !plan.extra_tuples.empty())) {
    // The values of the tuples the scope takes, each once, in their order.
    std::vector<SqlCell> values;
    for (const SqlTuple &tuple : TuplesOf(plan)) {
      const SqlCell &value = tuple.at(column);
      if (!std::holds_alternative<std::monostate>(value) &&
          !absl::c_linear_search(values, value)) {
        values.push_back(value);
      }
    }
    return values;
  }
  return SqlValuesOf(table, column);
}

// The values a column of a table takes: the ids for a column that names an
// inode or is an integer key, the names for another key, else the line of
// the values table (sql_values.cc), and NULL first where the schema allows it.
// None if the column has no line.
std::optional<std::vector<SqlCell>> ColumnValues(const TableInfo &table,
                                                 const ColumnInfo &column,
                                                 const Plan &plan) {
  std::vector<SqlCell> values;
  if (column.references_inodes || (column.key > 0 && column.integer)) {
    values.assign(plan.ids.begin(), plan.ids.end());
  } else if (column.key > 0) {
    values.assign(plan.names.begin(), plan.names.end());
  } else {
    std::optional<std::vector<SqlCell>> line =
        LineOf(plan, table.name, column.name);
    if (!line.has_value()) {
      return std::nullopt;
    }
    values = *std::move(line);
  }
  if (!column.not_null && column.key == 0) {
    values.insert(values.begin(), SqlCell{});
  }
  return values;
}

// Whether the column takes all its values: a statement or a trigger names it,
// or the entry says so.
bool Varies(const SqlEntry &entry, const Plan &plan, const TableInfo &table,
            const ColumnInfo &column,
            const absl::btree_set<std::string> &words) {
  std::string qualified = absl::StrCat(table.name, ".", column.name);
  if (absl::c_linear_search(plan.fixed, qualified)) {
    return false;
  }
  return words.contains(absl::AsciiStrToLower(column.name)) ||
         absl::c_linear_search(entry.vary, qualified);
}

// One column of a table in a scope: its values and whether it takes them all.
struct ColumnScope {
  std::vector<SqlCell> values;
  bool varies = false;
};

// A cell as the row has it: the row's own key where the line says so.
SqlCell Resolved(const SqlCell &cell, const SqlCells &key) {
  const int64_t *number = std::get_if<int64_t>(&cell);
  if (number != nullptr && *number == kSqlDerivedKey) {
    return std::get<int64_t>(key.front()) + kSqlDerivedOffset;
  }
  if (number != nullptr && *number == kSqlStubKey) {
    const std::string &name = std::get<std::string>(key[1]);
    int64_t first = name.empty() ? 0 : static_cast<unsigned char>(name.front());
    return -((std::get<int64_t>(key.front()) * kSqlStubScale) + first);
  }
  return number != nullptr && *number == kSqlOwnKey ? key.front() : cell;
}

// The columns of a table, by how they take their values in a scope: the ones
// that vary one at a time, and the attribute columns (SqlAttributeTuples),
// which take a tuple together if any of them varies.
struct VaryingColumns {
  std::vector<size_t> single = {};
  std::vector<size_t> attributes = {};
  bool attributes_vary = false;
};

// The columns of `table` by kind; `row` has each at the first of its values.
VaryingColumns ClassifyColumns(const TableInfo &table,
                               const std::vector<ColumnScope> &columns,
                               SqlCells &row) {
  VaryingColumns kinds;
  for (size_t c = 0; c < table.columns.size(); ++c) {
    if (table.columns[c].key > 0) {
      continue;
    }
    if (SqlIsAttributeColumn(table.columns[c].name)) {
      kinds.attributes.push_back(c);
      kinds.attributes_vary = kinds.attributes_vary || columns[c].varies;
    } else if (columns[c].varies) {
      kinds.single.push_back(c);
    }
    row[c] = Resolved(columns[c].values.front(), row);
  }
  return kinds;
}

// The rows of a table for one value of its key that SQLite takes: every
// combination of the values of the columns that vary (the attribute columns
// together), the others at their first.
std::vector<SqlCells> OptionsFor(sqlite3::Connection &scratch,
                                 const TableInfo &table, const SqlCells &key,
                                 const std::vector<ColumnScope> &columns,
                                 const std::vector<SqlTuple> &tuples) {
  SqlCells row = key;
  VaryingColumns kinds = ClassifyColumns(table, columns, row);
  std::vector<size_t> sizes;
  sizes.reserve(kinds.single.size() + 1);
  for (size_t c : kinds.single) {
    sizes.push_back(columns[c].values.size());
  }
  if (kinds.attributes_vary) {
    sizes.push_back(tuples.size());
  }
  std::vector<SqlCells> options;
  std::vector<size_t> pick(sizes.size(), 0);
  do {
    for (size_t v = 0; v < kinds.single.size(); ++v) {
      size_t c = kinds.single[v];
      row[c] = Resolved(columns[c].values[pick[v]], key);
    }
    if (kinds.attributes_vary) {
      const SqlTuple &tuple = tuples[pick[kinds.single.size()]];
      for (size_t c : kinds.attributes) {
        row[c] = tuple.at(table.columns[c].name);
      }
    }
    if (Accepts(scratch, table, row)) {
      options.push_back(row);
    }
  } while (NextCombination(pick, sizes));
  return options;
}

// What is wrong with the options of a table's rows: none at all, or a value
// of a column that varies that stands in no row SQLite takes.
void CheckOptions(const TableInfo &table,
                  const std::vector<ColumnScope> &columns,
                  const std::vector<SqlCells> &options,
                  std::vector<std::string> &problems) {
  if (options.empty()) {
    problems.push_back(absl::StrCat("table ", table.name,
                                    " has no row SQLite takes in the scope"));
    return;
  }
  for (size_t c = 0; c < table.columns.size(); ++c) {
    for (const SqlCell &value : columns[c].values) {
      bool stands = absl::c_any_of(options, [&](const SqlCells &row) {
        // A tuple's value is its own, even where it is a key's marker (an
        // atime_s that is the lowest number: DropAtimeStamp's).
        return row[c] == value || row[c] == Resolved(value, row) ||
               !columns[c].varies;
      });
      if (!stands && table.columns[c].key == 0) {
        problems.push_back(absl::StrCat("the value ", Show(value), " of ",
                                        table.name, ".", table.columns[c].name,
                                        " stands in no row SQLite takes"));
      }
    }
  }
}

// The slot of a table for one value of its key, with the columns that name an
// inode and the one that is the id of an inode.
Slot SlotOf(const TableInfo &table, std::vector<SqlCells> options) {
  Slot slot{.table = table.name, .options = std::move(options)};
  for (size_t c = 0; c < table.columns.size(); ++c) {
    if (table.columns[c].references_inodes) {
      slot.references.push_back(c);
    }
    if (table.name == kInodes && table.columns[c].name == "id") {
      slot.id_column = c;
    }
  }
  return slot;
}

// The scope of each column of a table; a column with no line is a problem.
std::optional<std::vector<ColumnScope>> ColumnsOf(
    const SqlEntry &entry, const TableInfo &table,
    const absl::btree_set<std::string> &words, Plan &plan) {
  std::vector<ColumnScope> columns;
  for (const ColumnInfo &column : table.columns) {
    std::optional<std::vector<SqlCell>> values =
        ColumnValues(table, column, plan);
    if (!values.has_value()) {
      plan.problems.push_back(absl::StrCat(table.name, ".", column.name,
                                           " has no line in the values table"));
      return std::nullopt;
    }
    if (values->empty()) {
      plan.problems.push_back(absl::StrCat(table.name, ".", column.name,
                                           " has no value in the scope: every "
                                           "tuple gives it NULL"));
      return std::nullopt;
    }
    columns.push_back({.values = *std::move(values),
                       .varies = Varies(entry, plan, table, column, words) &&
                                 column.key == 0});
    if (columns.back().varies || column.key > 0) {
      plan.varying.insert(absl::StrCat(table.name, ".", column.name));
    }
  }
  return columns;
}

// The slots of a table: one for each value of its key.
void SlotsOf(const SqlEntry &entry, const TableInfo &table,
             const absl::btree_set<std::string> &words,
             sqlite3::Connection &scratch, Plan &plan) {
  std::optional<std::vector<ColumnScope>> columns =
      ColumnsOf(entry, table, words, plan);
  if (!columns.has_value()) {
    return;
  }
  std::vector<size_t> keys;
  std::vector<size_t> sizes;
  for (size_t c = 0; c < table.columns.size(); ++c) {
    if (table.columns[c].key > 0) {
      keys.push_back(c);
      sizes.push_back((*columns)[c].values.size());
    }
  }
  std::vector<SqlCells> all;
  std::vector<size_t> pick(keys.size(), 0);
  do {
    SqlCells key(table.columns.size());
    for (size_t k = 0; k < keys.size(); ++k) {
      key[keys[k]] = (*columns)[keys[k]].values[pick[k]];
    }
    Slot slot = SlotOf(
        table, OptionsFor(scratch, table, key, *columns, TuplesOf(plan)));
    all.insert(all.end(), slot.options.begin(), slot.options.end());
    if (!slot.options.empty()) {
      plan.slots.push_back(std::move(slot));
    }
  } while (NextCombination(pick, sizes));
  CheckOptions(table, *columns, all, plan.problems);
}

void BuildSlots(const SqlEntry &entry, Plan &plan,
                const absl::btree_set<std::string> &words,
                sqlite3::Connection &scratch) {
  for (const TableInfo &table : plan.tables) {
    bool may_have_rows = plan.shape_tables.empty() ||
                         absl::c_linear_search(plan.shape_tables, table.name);
    if (!table.fixed && may_have_rows) {
      SlotsOf(entry, table, words, scratch, plan);
    }
  }
}

absl::btree_set<std::string> WordsOf(std::string_view sql) {
  absl::btree_set<std::string> words;
  for (const Token &t : Tokenize(sql)) {
    words.insert(absl::AsciiStrToLower(Unqualified(t.text)));
  }
  return words;
}

// The columns of a table that are an inode's id or name one.
std::vector<std::string> IdColumns(const TableInfo &table) {
  std::vector<std::string> id_columns;
  for (const ColumnInfo &c : table.columns) {
    if (c.references_inodes || (table.name == kInodes && c.name == "id")) {
      id_columns.push_back(c.name);
    }
  }
  return id_columns;
}

// For each of two id columns of a table, the other; `ambiguous` gets those
// that another table pairs with a different one.
void NoteOtherIds(const std::vector<std::string> &id_columns, Facts &facts,
                  absl::btree_set<std::string> &ambiguous) {
  if (id_columns.size() < 2) {
    return;
  }
  for (size_t i = 0; i < id_columns.size(); ++i) {
    const std::string &other = id_columns[i == 0 ? 1 : 0];
    auto [at, fresh] = facts.other_id.emplace(id_columns[i], other);
    if (!fresh && at->second != other) {
      ambiguous.insert(id_columns[i]);
    }
  }
}

// For each column of a table, those next to it of its type; `ambiguous` gets
// those that another table gives other neighbours.
void NoteNeighbours(const TableInfo &table, Facts &facts,
                    absl::btree_set<std::string> &ambiguous) {
  for (size_t i = 0; i < table.columns.size(); ++i) {
    std::vector<std::string> next;
    for (size_t other : {i - 1, i + 1}) {
      if (other < table.columns.size() &&
          table.columns[other].integer == table.columns[i].integer &&
          table.columns[other].blob == table.columns[i].blob) {
        next.push_back(table.columns[other].name);
      }
    }
    auto [at, fresh] = facts.neighbours.emplace(table.columns[i].name, next);
    if (!fresh && at->second != next) {
      ambiguous.insert(table.columns[i].name);
    }
  }
}

// The facts the text operators need: the values each CHECK allows, and for
// each id column the other id column of its table (none if two tables differ).
void CollectFacts(Plan &plan) {
  absl::btree_set<std::string> ambiguous;
  absl::btree_set<std::string> ambiguous_neighbours;
  for (const TableInfo &table : plan.tables) {
    for (const ColumnInfo &c : table.columns) {
      std::optional<std::vector<SqlCell>> line =
          LineOf(plan, table.name, c.name);
      if (line.has_value() && !line->empty()) {
        plan.facts.domains[c.name] = *std::move(line);
      }
    }
    NoteOtherIds(IdColumns(table), plan.facts, ambiguous);
    NoteNeighbours(table, plan.facts, ambiguous_neighbours);
  }
  for (const std::string &c : ambiguous) {
    plan.facts.other_id.erase(c);
  }
  for (const std::string &c : ambiguous_neighbours) {
    plan.facts.neighbours.erase(c);
  }
}

// What the statements' orderings and rowids say of the symmetries.
void ReadOrdering(const SqlEntry &entry, Plan &plan) {
  plan.symmetric = !entry.every_argument;
  for (std::string_view sql : entry.statements) {
    bool ordering = false;
    for (const Token &t : Tokenize(sql)) {
      ordering = Is(t, "ORDER") || (ordering && !Is(t, "LIMIT"));
      bool compares = t.text == "<" || t.text == ">" || t.text == "<=" ||
                      t.text == ">=" || Is(t, "BETWEEN");
      plan.symmetric = plan.symmetric && !ordering && !compares;
      plan.names_ordered =
          plan.names_ordered || (ordering && Unqualified(t.text) == "name");
      plan.rowid_matters = plan.rowid_matters || Unqualified(t.text) == "rowid";
    }
  }
}

// The tables the program touches, with those their foreign keys need, the
// inodes first.
absl::StatusOr<std::string> ReadProgram(const SqlEntry &entry,
                                        sqlite3::Connection &base,
                                        const std::vector<TableInfo> &all,
                                        Plan &plan) {
  absl::btree_set<std::string> touched;
  std::string text;
  for (std::string_view sql : entry.statements) {
    RETURN_IF_ERROR(Touches(base, sql, touched, plan));
    absl::StrAppend(&text, sql, " ");
  }
  for (std::string_view name : entry.tables) {
    if (Find(all, name) == nullptr) {
      plan.problems.push_back(
          absl::StrCat("the entry names a table that is not there: ", name));
    } else {
      touched.insert(std::string(name));
    }
  }
  for (const std::string &name :
       std::vector<std::string>(touched.begin(), touched.end())) {
    const TableInfo *table = Find(all, name);
    if (table != nullptr &&
        absl::c_any_of(table->columns, [](const ColumnInfo &c) {
          return c.references_inodes;
        })) {
      touched.insert(std::string(kInodes));
    }
  }
  ASSIGN_OR_RETURN(sqlite3::Statement * triggers,
                   base.Prepared("SELECT name, sql FROM sqlite_schema WHERE "
                                 "type = 'trigger' ORDER BY name"));
  RETURN_IF_ERROR(triggers->ForEachRow([&](sqlite3::Statement &row) {
    if (plan.triggers.contains(row.Column<std::string>(0))) {
      absl::StrAppend(&text, row.Column<std::string>(1), " ");
    }
    return absl::OkStatus();
  }));
  plan.tables.push_back(*Find(all, kInodes));
  for (const std::string &name : touched) {
    // AUTOINCREMENT's upkeep (sqlite_sequence) is no table of the plan: the
    // next id is the greatest there was, plus one, which a specification
    // says.
    if (name != kInodes && Find(all, name) != nullptr) {
      plan.tables.push_back(*Find(all, name));
    }
  }
  return text;
}

// The ids, the names and the lines of values of a scope: the shape's where it
// says, else the entry's, else the defaults.
void SetIdsAndNames(const SqlEntry &entry, const SqlScopeShape &shape,
                    Plan &plan) {
  plan.ids = {kFirstId, kSecondId, kThirdId};
  plan.ids.resize(std::min(plan.ids.size(), static_cast<size_t>(shape.ids)));
  if (!shape.id_values.empty()) {
    plan.ids = shape.id_values;
  } else if (!entry.ids.empty()) {
    plan.ids = entry.ids;
  }
  for (size_t n = 0; n < kMaxNames; ++n) {
    plan.names.emplace_back(1, static_cast<char>('a' + n));
  }
  const std::vector<std::string_view> &names =
      shape.name_values.empty() ? entry.names : shape.name_values;
  if (!names.empty()) {
    plan.names.assign(names.begin(), names.end());
    plan.names_ordered = true;  // they are not alike: no renaming
  }
  if (shape.names > 0 && shape.names < plan.names.size()) {
    plan.names.resize(shape.names);
  }
  for (const auto &own : {&entry.values, &shape.values}) {
    for (const auto &[column, line] : *own) {
      plan.values[std::string(column)] = line;
    }
  }
}

absl::StatusOr<Plan> BuildPlan(const SqlEntry &entry,
                               const SqlScopeShape &shape) {
  Plan plan;
  plan.rows_max = shape.rows_max;
  plan.limits = shape.limits;
  plan.extra_tuples = shape.tuples.empty() ? entry.tuples : shape.tuples;
  plan.attribute_tuples = shape.attribute_tuples == 0
                              ? SqlAttributeTuples().size()
                              : shape.attribute_tuples;
  plan.shape_tables.assign(shape.row_tables.begin(), shape.row_tables.end());
  plan.fixed.assign(shape.fixed.begin(), shape.fixed.end());
  plan.arguments = std::string(shape.arguments.value_or(entry.arguments));
  plan.durable = shape.durable;
  plan.cache_states = shape.cache_states;
  ASSIGN_OR_RETURN(sqlite3::Connection base,
                   EmptyConnection(WithSchema(entry, "")));
  ASSIGN_OR_RETURN(std::vector<TableInfo> all, ReadSchema(base));
  ASSIGN_OR_RETURN(std::string text, ReadProgram(entry, base, all, plan));
  SetIdsAndNames(entry, shape, plan);
  ReadOrdering(entry, plan);
  for (TableInfo &table : plan.tables) {
    SqlTable &out = plan.empty[table.name];
    for (const ColumnInfo &c : table.columns) {
      table.column_names.push_back(c.name);
      if (table.fixed) {
        plan.varying.insert(absl::StrCat(table.name, ".", c.name));
      }
    }
    out.columns = table.column_names;
    if (table.fixed) {
      ASSIGN_OR_RETURN(out.rows, ReadRows(base, table));
    }
  }
  if (!plan.cache_states.empty() &&
      (entry.own_database.empty() || !plan.empty.contains(kCacheState))) {
    plan.problems.emplace_back(
        "a scope gives cache_state rows, and the entry has no database of its "
        "own or does not name the table");
  }
  CollectFacts(plan);
  plan.has_stub_rules = Find(plan.tables, "dentries") != nullptr &&
                        Find(plan.tables, "subvolumes") != nullptr;
  ASSIGN_OR_RETURN(sqlite3::Connection scratch,
                   EmptyConnection(WithSchema(entry, "")));
  RETURN_IF_ERROR(scratch.Exec("PRAGMA foreign_keys = OFF"));
  BuildSlots(entry, plan, WordsOf(text), scratch);
  return plan;
}

// ---------------------------------------------------------------------------
// The databases of the scope: every set of rows of at most `rows_max`, fewest
// first, each in every order its rows may have been inserted in.

class SetWalker {
 public:
  SetWalker(const Plan &plan, int rows_max)
      : plan_(plan), rows_max_(static_cast<size_t>(rows_max)) {}

  // The next database of the scope, or false at the end.
  bool Next(SqlDb &db) {
    while (Advance()) {
      if (Valid()) {
        db = Build();
        return true;
      }
    }
    return false;
  }

  // The rows of the last database, without those every database has.
  size_t Rows() const { return chosen_.size(); }

 private:
  bool Advance() {
    if (!started_) {
      started_ = true;
      return true;
    }
    return BumpOptions() || BumpCombination() || NextSize();
  }

  bool BumpOptions() {
    for (size_t k = chosen_.size(); k-- > 0;) {
      if (++choice_[k] < plan_.slots[chosen_[k]].options.size()) {
        return true;
      }
      choice_[k] = 0;
    }
    return false;
  }

  bool BumpCombination() {
    size_t n = plan_.slots.size();
    for (size_t k = chosen_.size(); k-- > 0;) {
      if (chosen_[k] + (chosen_.size() - k) < n) {
        ++chosen_[k];
        for (size_t j = k + 1; j < chosen_.size(); ++j) {
          chosen_[j] = chosen_[j - 1] + 1;
        }
        return true;
      }
    }
    return false;
  }

  bool NextSize() {
    size_t size = chosen_.size() + 1;
    if (size > rows_max_ || size > plan_.slots.size()) {
      return false;
    }
    chosen_.assign(size, 0);
    for (size_t k = 0; k < size; ++k) {
      chosen_[k] = k;
    }
    choice_.assign(size, 0);
    return true;
  }

  // Whether every inode a chosen row names is a chosen row.
  bool Valid() const {
    auto present = [&](int64_t id) {
      for (size_t k = 0; k < chosen_.size(); ++k) {
        const Slot &slot = plan_.slots[chosen_[k]];
        if (slot.table == kInodes &&
            std::get<int64_t>(slot.options[choice_[k]][slot.id_column]) == id) {
          return true;
        }
      }
      return false;
    };
    for (size_t k = 0; k < chosen_.size(); ++k) {
      const Slot &slot = plan_.slots[chosen_[k]];
      const SqlCells &row = slot.options[choice_[k]];
      bool dangling = absl::c_any_of(slot.references, [&](size_t c) {
        const int64_t *id = std::get_if<int64_t>(&row[c]);
        return id != nullptr && !present(*id);
      });
      if (dangling) {
        return false;
      }
    }
    return true;
  }

  SqlDb Build() const {
    SqlDb db = plan_.empty;
    for (size_t k = 0; k < chosen_.size(); ++k) {
      const Slot &slot = plan_.slots[chosen_[k]];
      db[slot.table].rows.push_back(slot.options[choice_[k]]);
    }
    return db;
  }

  const Plan &plan_;
  size_t rows_max_;
  bool started_ = false;
  std::vector<size_t> chosen_ = {};  // the slots with a row, ascending
  std::vector<size_t> choice_ = {};  // for each, which of its options
};

// The orders the rows of each table of a database may have been inserted in
// (the rows of a table are one order if no statement reads the rowid).
class OrderWalker {
 public:
  OrderWalker(SqlDb &db, bool matters) {
    for (auto &[name, table] : db) {
      if (matters && table.rows.size() > 1) {
        absl::c_sort(table.rows);
        tables_.push_back(&table);
      }
    }
  }

  // Puts the rows in the next order; false once they are back in the first.
  bool Next() {
    for (size_t k = tables_.size(); k-- > 0;) {
      if (std::ranges::next_permutation(tables_[k]->rows).found) {
        return true;
      }
    }
    return false;
  }

 private:
  std::vector<SqlTable *> tables_ = {};
};

// ---------------------------------------------------------------------------
// The arguments of a function: every value, up to a renaming of ids and of
// names where the statements do not tell them apart by order.

constexpr int64_t kBoundsMax = 2;  // the bounds 'b' takes: 0 to this

// The subsets of `items`, each as its members in order, comma between.
std::vector<SqlCell> Subsets(const std::vector<std::string> &items) {
  std::vector<SqlCell> domain;
  for (size_t mask = 0; mask < (size_t{1} << items.size()); ++mask) {
    std::vector<std::string> members;
    members.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
      if (((mask >> i) & 1) != 0) {
        members.push_back(items[i]);
      }
    }
    domain.emplace_back(absl::StrJoin(members, ","));
  }
  return domain;
}

// The rows a batch has: the scope's, else one and two.
std::vector<SqlCell> LimitDomain(const Plan &plan) {
  std::vector<SqlCell> domain(plan.limits.begin(), plan.limits.end());
  if (domain.empty()) {
    domain = {int64_t{1}, int64_t{2}};
  }
  return domain;
}

// The stub ids a scope's rows may have: of each (parent, name), a shared one
// and an absent one.
std::vector<SqlCell> StubDomain(const Plan &plan) {
  std::vector<SqlCell> domain;
  for (int64_t id : plan.ids) {
    for (const std::string &name : plan.names) {
      int64_t first =
          name.empty() ? 0 : static_cast<unsigned char>(name.front());
      domain.emplace_back(-((id * kSqlStubScale) + first));
    }
  }
  domain.emplace_back(kSqlSharedStub);
  domain.emplace_back(kSqlAbsentStub);
  return domain;
}

// Every way of putting each id in none of the sets or in one, as `id:set`
// pairs, comma between.
std::vector<SqlCell> Keepers(const Plan &plan) {
  std::vector<SqlCell> domain;
  std::vector<size_t> pick(plan.ids.size(), 0);
  std::vector<size_t> sizes(plan.ids.size(),
                            static_cast<size_t>(kSqlKeepingSets) + 1);
  do {
    std::vector<std::string> pairs;
    for (size_t i = 0; i < plan.ids.size(); ++i) {
      if (pick[i] > 0) {
        pairs.push_back(absl::StrCat(plan.ids[i], ":", pick[i] - 1));
      }
    }
    domain.emplace_back(absl::StrJoin(pairs, ","));
  } while (NextCombination(pick, sizes));
  return domain;
}

// Every set of the plan's ids, as decimal, comma between.
std::vector<SqlCell> IdSets(const Plan &plan) {
  std::vector<std::string> ids;
  ids.reserve(plan.ids.size());
  for (int64_t id : plan.ids) {
    ids.push_back(absl::StrCat(id));
  }
  return Subsets(ids);
}

// false ('f'), true ('t') or either ('d').
std::vector<SqlCell> FlagDomain(char kind) {
  std::vector<SqlCell> domain;
  if (kind != 't') {
    domain.emplace_back(int64_t{0});
  }
  if (kind != 'f') {
    domain.emplace_back(int64_t{1});
  }
  return domain;
}

// A position among the ids: 'p' below every id, each id, and above all; 'q'
// only above all.
std::vector<SqlCell> PositionDomain(char kind, const Plan &plan) {
  std::vector<SqlCell> domain;
  if (kind == 'p') {
    domain.emplace_back(int64_t{0});
    domain.insert(domain.end(), plan.ids.begin(), plan.ids.end());
  }
  domain.emplace_back(*absl::c_max_element(plan.ids) + 1);
  return domain;
}

// The argument kinds that take their values from the scope's ids and
// bounds, without a separate walk of their own.
std::vector<SqlCell> NumberDomain(char kind, const Plan &plan) {
  std::vector<SqlCell> domain;
  if (kind == 'o') {  // a backing inode number: the rows' and others
    domain.assign(plan.ids.begin(), plan.ids.end());
    domain.emplace_back(kSqlSharedNumber);
    domain.emplace_back(kSqlAbsentNumber);
  } else if (kind == 'u') {  // a stub id: the rows' own, a shared, an absent
    domain = StubDomain(plan);
  } else if (kind == 'l') {  // a limit: a batch's rows
    domain = LimitDomain(plan);
  } else if (kind == 'p' || kind == 'q') {  // a position among the ids
    domain = PositionDomain(kind, plan);
  } else {  // 'b': a bound: a seq a row may be past
    // A letter that is none of the kinds stops the run, not a bound.
    CHECK_EQ(kind, 'b') << "an argument kind that is none of them: " << kind;
    domain.reserve(static_cast<size_t>(kBoundsMax) + 1);
    for (int64_t bound = 0; bound <= kBoundsMax; ++bound) {
      domain.emplace_back(bound);
    }
  }
  return domain;
}

std::vector<SqlCell> ArgumentDomain(char kind, const Plan &plan) {
  std::vector<SqlCell> domain;
  if (kind == 'i') {
    domain.assign(plan.ids.begin(), plan.ids.end());
  } else if (kind == 'n') {  // one name, each of the scope's
    domain.assign(plan.names.begin(), plan.names.end());
  } else if (kind == 'f' || kind == 't' || kind == 'd') {  // a flag
    domain = FlagDomain(kind);
  } else if (kind == 'm') {  // a set of inode ids, as decimal, comma between
    domain = IdSets(plan);
  } else if (kind == 'w') {  // who keeps each id: none, or one of three
    domain = Keepers(plan);
  } else if (kind != 'k') {
    domain = NumberDomain(kind, plan);
  } else {  // 'k': a set of names, as the letters
    std::vector<std::string> letters(plan.names.begin(), plan.names.end());
    for (SqlCell &subset : Subsets(letters)) {
      std::string joined = std::get<std::string>(subset);
      absl::StrReplaceAll({{",", ""}}, &joined);
      domain.emplace_back(joined);
    }
  }
  return domain;
}

// Whether the ids the arguments use come first in the order of the ids: of
// every renaming, one does.
bool FirstUse(std::string_view kinds, const std::vector<size_t> &pick) {
  size_t used = 0;
  for (size_t a = 0; a < kinds.size(); ++a) {
    if (kinds[a] != 'i') {
      continue;
    }
    if (pick[a] > used) {
      return false;
    }
    used = std::max(used, pick[a] + 1);
  }
  return true;
}

std::vector<SqlCells> Arguments(std::string_view kinds, const Plan &plan) {
  std::vector<std::vector<SqlCell>> domains;
  for (char kind : kinds) {
    domains.push_back(ArgumentDomain(kind, plan));
  }
  std::vector<size_t> sizes;
  sizes.reserve(domains.size());
  for (const std::vector<SqlCell> &domain : domains) {
    sizes.push_back(domain.size());
  }
  std::vector<SqlCells> out;
  std::vector<size_t> pick(kinds.size(), 0);
  do {
    if (!plan.symmetric || FirstUse(kinds, pick)) {
      SqlCells args;
      for (size_t a = 0; a < kinds.size(); ++a) {
        args.push_back(domains[a][pick[a]]);
      }
      out.push_back(std::move(args));
    }
  } while (NextCombination(pick, sizes));
  return out;
}

// Whether the names of the database come in the order a, b, ... as its tables
// list them: of every renaming of the names, one does.
bool NamesInFirstUseOrder(const Plan &plan, const SqlDb &db) {
  size_t next = 0;
  for (const auto &[table_name, table] : db) {
    auto column = absl::c_find(table.columns, "name");
    size_t at = static_cast<size_t>(column - table.columns.begin());
    for (const SqlCells &row : table.rows) {
      const std::string *name = column == table.columns.end()
                                    ? nullptr
                                    : std::get_if<std::string>(&row[at]);
      if (name == nullptr) {
        continue;
      }
      size_t rank = static_cast<size_t>(absl::c_find(plan.names, *name) -
                                        plan.names.begin());
      if (rank > next) {
        return false;
      }
      next += rank == next ? 1 : 0;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Running a database through the function, and what it did.

constexpr int kSeedFirst = 4;
constexpr int kSeedSecond = 10;

// The same sequence on every run (absl::BitGen salts its seed with the
// system's entropy; this does not).
std::mt19937_64 FixedGenerator() {
  std::seed_seq seed{kSeedFirst, kSeedSecond};
  return std::mt19937_64(seed);
}

// A fixed sequence for the random bits dcfs draws (a new row's FUSE
// generation): the same on every run.

// What each run of an entry with a database of its own gets a copy of
// (ObserveAlone).
struct Originals {
  std::optional<sqlite3::Connection> blank = std::nullopt;  // it has no row
  // The database that was asked for last, in full, and whether the rules refuse
  // it.
  std::optional<sqlite3::Connection> loaded = std::nullopt;
  SqlDb rows = {};  // of `loaded`
  bool impossible = false;
};

struct Harness {
  explicit Harness(sqlite3::Connection c, std::string s = {})
      : conn(std::move(c)),
        script(std::move(s)),
        context{.db = conn, .mounts = mounts, .rng = bits} {}
  sqlite3::Connection conn;
  std::string script;  // what makes the schema a mutant's
  Originals own = {};
  // Those of another with the same schema, or its own.
  Originals *absl_nonnull originals = &own;
  MountFds mounts = {};
  std::mt19937_64 bits = FixedGenerator();
  Context context;
};

struct Observed {
  absl::StatusCode code = absl::StatusCode::kOk;
  std::vector<SqlCells> rows = {};
  SqlDb after = {};
  bool impossible_before = false;  // the database the rules refuse: skipped
  bool impossible_after = false;   // what the function made of a possible one
};

// Whether the rules of invariant_rules.h find a violation in the database the
// connection holds.
absl::StatusOr<bool> Violates(sqlite3::Connection &conn, const Plan &plan) {
  if (!plan.has_stub_rules) {
    return false;
  }
  ASSIGN_OR_RETURN(sqlite3::Statement * rules,
                   conn.Prepared(kSqlStubRuleViolations));
  ASSIGN_OR_RETURN(bool found, rules->Step());
  RETURN_IF_ERROR(rules->Reset());
  return found;
}

// Whether the rows Migrate leaves are in the database already, or are loaded
// with the others.
enum class FixedRows : uint8_t { kThere, kLoaded };

absl::Status Load(sqlite3::Connection &conn, const Plan &plan, const SqlDb &db,
                  FixedRows fixed = FixedRows::kThere) {
  for (const TableInfo &table : plan.tables) {
    if (table.fixed && fixed == FixedRows::kThere) {
      continue;
    }
    for (const SqlCells &row : db.at(table.name).rows) {
      RETURN_IF_ERROR(InsertRow(conn, table, row));
    }
  }
  return absl::OkStatus();
}

// Every table of the plan, its rows in order.
absl::StatusOr<SqlDb> Dump(sqlite3::Connection &conn, const Plan &plan) {
  SqlDb out;
  for (const TableInfo &table : plan.tables) {
    ASSIGN_OR_RETURN(out[table.name].rows, ReadRows(conn, table));
    absl::c_sort(out[table.name].rows);
  }
  return out;
}

// Whether what the function left is read back, or it only runs.
enum class After : uint8_t { kRead, kLeft };

// Runs the function, and sees what it answered and left.
absl::Status RunAndSee(Harness &h, const Plan &plan, const SqlEntry &entry,
                       std::span<const SqlCell> args, After after,
                       Observed &seen) {
  TheHook().in_function = true;
  absl::StatusOr<std::vector<SqlCells>> result =
      entry.function(h.context, args);
  TheHook().in_function = false;
  seen.code = result.status().code();
  if (result.ok()) {
    seen.rows = *std::move(result);
  }
  if (after == After::kLeft) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(seen.impossible_after, Violates(h.conn, plan));
  ASSIGN_OR_RETURN(seen.after, Dump(h.conn, plan));
  return absl::OkStatus();
}

// Makes the database of `to`, a new connection, that of `from`.
absl::Status Copy(sqlite3::Connection &from, sqlite3::Connection &to) {
  sqlite3_backup *copy =
      sqlite3_backup_init(to.Get(), "main", from.Get(), "main");
  RET_CHECK(copy != nullptr) << sqlite3_errmsg(to.Get());
  constexpr int kEveryPage = -1;
  sqlite3_backup_step(copy, kEveryPage);  // its failure is the finish's too
  return sqlite3::Sqlite3ErrorCodeToStatus(sqlite3_backup_finish(copy));
}

// A new connection, in memory, with the database of `from`.
absl::StatusOr<sqlite3::Connection> CopyOf(sqlite3::Connection &from,
                                           const SqlEntry &entry) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  RETURN_IF_ERROR(Copy(from, conn));
  RETURN_IF_ERROR(conn.ExecScript(entry.pragmas));
  return conn;
}

// Whether two databases of one plan have the same rows.
bool SameRows(const SqlDb &a, const SqlDb &b) {
  return absl::c_equal(a, b, [](const auto &one, const auto &other) {
    return one.first == other.first && one.second.rows == other.second.rows;
  });
}

// `h.originals->loaded`, which it makes the database `db` if it is not.
absl::StatusOr<sqlite3::Connection *absl_nonnull> LoadOriginal(
    Harness &h, const Plan &plan, const SqlEntry &entry, const SqlDb &db) {
  Originals &its = *h.originals;
  if (its.loaded.has_value() && SameRows(its.rows, db)) {
    return &*its.loaded;
  }
  if (!its.blank.has_value()) {
    ASSIGN_OR_RETURN(its.blank,
                     sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    RETURN_IF_ERROR(its.blank->ExecScript(kSchemaSql));
    RETURN_IF_ERROR(its.blank->ExecScript(WithSchema(entry, h.script)));
  }
  ASSIGN_OR_RETURN(sqlite3::Connection conn, CopyOf(*its.blank, entry));
  RETURN_IF_ERROR(Load(conn, plan, db, FixedRows::kLoaded));
  ASSIGN_OR_RETURN(its.impossible, Violates(conn, plan));
  its.rows = db;
  return &its.loaded.emplace(std::move(conn));
}

// Observe, of an entry with a database of its own (SqlEntry::own_database).
absl::StatusOr<Observed> ObserveAlone(Harness &h, const Plan &plan,
                                      const SqlEntry &entry, const SqlDb &db,
                                      std::span<const SqlCell> args,
                                      After after) {
  ASSIGN_OR_RETURN(sqlite3::Connection * loaded,
                   LoadOriginal(h, plan, entry, db));
  Observed seen = {.impossible_before = h.originals->impossible};
  if (!seen.impossible_before) {
    ASSIGN_OR_RETURN(sqlite3::Connection conn, CopyOf(*loaded, entry));
    Harness own(std::move(conn));
    RETURN_IF_ERROR(RunAndSee(own, plan, entry, args, after, seen));
  }
  return seen;
}

absl::StatusOr<Observed> Observe(Harness &h, const Plan &plan,
                                 const SqlEntry &entry, const SqlDb &db,
                                 std::span<const SqlCell> args,
                                 After after = After::kRead) {
  if (!entry.own_database.empty()) {
    return ObserveAlone(h, plan, entry, db, args, after);
  }
  Observed seen;
  absl::Status ended = h.conn.Transaction(
      [&]() -> absl::Status {
        RETURN_IF_ERROR(Load(h.conn, plan, db));
        ASSIGN_OR_RETURN(seen.impossible_before, Violates(h.conn, plan));
        if (seen.impossible_before) {
          return AbortedErrorBuilder() << "rolled back";
        }
        RETURN_IF_ERROR(RunAndSee(h, plan, entry, args, after, seen));
        return AbortedErrorBuilder() << "rolled back";
      },
      plan.durable ? sqlite3::Durability::kSync : sqlite3::Durability::kNormal);
  if (ended.code() != absl::StatusCode::kAborted) {
    return ended;
  }
  return seen;
}

// Whether what the function did is one outcome, whose tables have their rows in
// order: the code, the rows if it was OK, and every table of the plan.
bool SameAnswer(absl::StatusCode code, const std::vector<SqlCells> &rows,
                const SqlDb &after, const Observed &got) {
  if (code != got.code || (code == absl::StatusCode::kOk && rows != got.rows)) {
    return false;
  }
  return absl::c_equal(
      after, got.after, [](const auto &want, const auto &seen) {
        return want.first == seen.first && want.second.rows == seen.second.rows;
      });
}

// Whether what the function did is what the specification says (Specified): its
// outcome or one of its alternatives.
bool Same(const SqlOutcome &want, const Observed &got) {
  return SameAnswer(want.code, want.rows, want.after, got) ||
         absl::c_any_of(want.alternatives, [&](const SqlAnswer &other) {
           return SameAnswer(other.code, other.rows, other.after, got);
         });
}

// What the specification says, the rows of its tables in order, as Dump has
// them.
SqlOutcome Specified(const SqlEntry &entry, const SqlDb &db,
                     std::span<const SqlCell> args) {
  SqlOutcome want = entry.spec(db, args);
  for (auto &[name, table] : want.after) {
    absl::c_sort(table.rows);
  }
  for (SqlAnswer &other : want.alternatives) {
    for (auto &[name, table] : other.after) {
      absl::c_sort(table.rows);
    }
  }
  return want;
}

std::string Show(const SqlCell &cell) {
  if (const int64_t *i = std::get_if<int64_t>(&cell)) {
    return absl::StrCat(*i);
  }
  if (const std::string *s = std::get_if<std::string>(&cell)) {
    return absl::StrCat("'", *s, "'");
  }
  return "NULL";
}

std::string Show(const std::vector<SqlCells> &rows) {
  std::vector<std::string> lines;
  for (const SqlCells &row : rows) {
    std::vector<std::string> cells;
    for (const SqlCell &c : row) {
      cells.push_back(Show(c));
    }
    lines.push_back(absl::StrCat("(", absl::StrJoin(cells, ","), ")"));
  }
  return absl::StrJoin(lines, " ");
}

std::string Show(const SqlDb &db) {
  std::string out;
  for (const auto &[name, table] : db) {
    if (!table.rows.empty()) {
      absl::StrAppend(&out, " ", name, Show(table.rows));
    }
  }
  return out;
}

// What the specification allows besides its main outcome, one by one.
std::string ShowAlternatives(const SqlOutcome &want) {
  std::string out;
  for (const SqlAnswer &other : want.alternatives) {
    absl::StrAppend(&out, "; or ", absl::StatusCodeToString(other.code), " ",
                    Show(other.rows), Show(other.after));
  }
  return out;
}

struct ScopeResult {
  int64_t databases = 0;
  int64_t differing = 0;
  std::string example = {};  // the smallest database that differs
  size_t example_rows = 0;
  std::string spec_problem = {};  // the first thing the specification asked of
                                  // the database that it does not hold
  absl::btree_set<std::string> columns_named = {};  // by the specification
  std::vector<std::string> prepared = {};           // by the function
  // Whether the function ran on every database and prepared nothing of its own.
  bool prepared_nothing = false;
};

// The databases `db` is with each of the scope's rows of cache_state.
std::vector<SqlDb> WithCacheStates(const Plan &plan, const SqlDb &db) {
  std::vector<SqlDb> all;
  all.reserve(plan.cache_states.size());
  for (const SqlTuple &state : plan.cache_states) {
    SqlTable &table = all.emplace_back(db).at(kCacheState);
    for (const auto &[column, cell] : state) {
      auto at = absl::c_find(table.columns, column);
      CHECK(at != table.columns.end()) << "cache_state has no " << column;
      table.rows.front()[static_cast<size_t>(at - table.columns.begin())] =
          cell;
    }
  }
  if (all.empty()) {
    all.push_back(db);
  }
  return all;
}

// Gives `see` those databases, each of `rows` rows, until it says there is no
// more to see: false then.
absl::StatusOr<bool> SeeWithCacheStates(
    const Plan &plan, const SqlDb &db, size_t rows,
    absl::FunctionRef<absl::StatusOr<bool>(const SqlDb &, size_t)> see) {
  for (const SqlDb &one : WithCacheStates(plan, db)) {
    ASSIGN_OR_RETURN(bool more, see(one, rows));
    if (!more) {
      return false;
    }
  }
  return true;
}

// Gives `see` every database of the plan's scope, fewest rows first, and how
// many rows it has, until `see` says there is no more to see.
absl::Status ForEachDatabase(
    const Plan &plan, const SqlEntry &entry,
    absl::FunctionRef<absl::StatusOr<bool>(const SqlDb &, size_t)> see) {
  bool names_renamable = !plan.names_ordered && entry.names.empty() &&
                         !absl::StrContains(entry.arguments, 'k');
  SetWalker sets(plan, plan.rows_max);
  SqlDb db;
  while (sets.Next(db)) {
    if (names_renamable && !NamesInFirstUseOrder(plan, db)) {
      continue;
    }
    if (entry.precondition && !entry.precondition(db)) {
      continue;
    }
    OrderWalker orders(db, plan.rowid_matters);
    do {
      ASSIGN_OR_RETURN(bool more,
                       SeeWithCacheStates(plan, db, sets.Rows(), see));
      if (!more) {
        return absl::OkStatus();
      }
    } while (orders.Next());
  }
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// The mutants of an entry.

absl::StatusOr<std::string> WithoutCascade(sqlite3::Connection &conn,
                                           std::string_view table) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      conn.Prepared("SELECT sql FROM sqlite_schema WHERE tbl_name = ?1 AND "
                    "sql IS NOT NULL ORDER BY rowid"));
  RETURN_IF_ERROR(stmt->Bind(1, table));
  std::string script = absl::StrCat("DROP TABLE ", table, ";");
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    absl::StrAppend(&script,
                    absl::StrReplaceAll(row.Column<std::string>(0),
                                        {{" ON DELETE CASCADE", ""}}),
                    ";");
    return absl::OkStatus();
  }));
  return script;
}

bool Listed(const SqlEntry &entry, std::string_view description) {
  return absl::c_any_of(entry.equivalent, [&](const SqlEquivalent &e) {
    return e.mutant == description;
  });
}

// OK if SQLite takes the schema with `script`, a trigger of `table` in it.
// It looks at a trigger's statements only when it compiles one that fires it.
absl::Status RunsWith(const SqlEntry &entry, std::string_view script,
                      std::string_view table) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   EmptyConnection(WithSchema(entry, script)));
  RETURN_IF_ERROR(
      sqlite3::Statement::Prepare(
          conn, absl::StrCat("INSERT INTO ", table, " DEFAULT VALUES"))
          .status());
  return sqlite3::Statement::Prepare(conn, absl::StrCat("DELETE FROM ", table))
      .status();
}

// Each trigger the program has in it, dropped, and its statements mutated
// (a trigger listed as changing nothing is not, its statements would not).
absl::Status TriggerMutants(const SqlEntry &entry, const Plan &plan,
                            sqlite3::Connection &conn,
                            std::vector<Mutant> &out) {
  ASSIGN_OR_RETURN(sqlite3::Statement * triggers,
                   conn.Prepared("SELECT name, sql, tbl_name FROM "
                                 "sqlite_schema WHERE type = 'trigger' "
                                 "ORDER BY name"));
  return triggers->ForEachRow([&](sqlite3::Statement &row) {
    std::string name = row.Column<std::string>(0);
    if (!plan.triggers.contains(name)) {
      return absl::OkStatus();
    }
    std::string drop = absl::StrCat("DROP TRIGGER ", name, "; ");
    out.push_back(Mutant{.description = absl::StrCat("drop trigger ", name),
                         .script = drop});
    if (Listed(entry, out.back().description)) {
      return absl::OkStatus();
    }
    for (Mutant &m : TextMutants(row.Column<std::string>(1), plan.facts)) {
      m.script = absl::StrCat(drop, m.to);
      m.from.clear();
      m.to.clear();
      if (RunsWith(entry, m.script, row.Column<std::string>(2)).ok()) {
        out.push_back(std::move(m));
      }
    }
    return absl::OkStatus();
  });
}

// The text operators over each statement the function prepares (those that
// SQLite still takes).
void StatementMutants(const SqlEntry &entry, const Plan &plan,
                      sqlite3::Connection &conn, std::vector<Mutant> &out) {
  absl::btree_set<std::string> seen;
  for (std::string_view sql : entry.statements) {
    for (Mutant &m : TextMutants(sql, plan.facts)) {
      if (m.to != m.from && seen.insert(m.to).second &&
          sqlite3::Statement::Prepare(conn, m.to).ok()) {
        out.push_back(std::move(m));
      }
    }
  }
}

absl::StatusOr<std::vector<Mutant>> MutantsOf(const SqlEntry &entry,
                                              const Plan &plan) {
  std::vector<Mutant> out;
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   EmptyConnection(WithSchema(entry, "")));
  StatementMutants(entry, plan, conn, out);
  RETURN_IF_ERROR(TriggerMutants(entry, plan, conn, out));
  for (const TableInfo &table : plan.tables) {
    if (absl::c_any_of(table.cascades_of, [&](const std::string &parent) {
          return plan.deleted.contains(parent);
        })) {
      ASSIGN_OR_RETURN(std::string script, WithoutCascade(conn, table.name));
      out.push_back(Mutant{
          .description = absl::StrCat("drop ON DELETE CASCADE of ", table.name),
          .script = script});
    }
  }
  return out;
}

// The look at the journal mode that a connection opened only to look makes
// (bedrock/sqlite.cc): a PRAGMA, read through its table.
constexpr std::string_view kLookAtJournalMode =
    "SELECT journal_mode FROM pragma_journal_mode";

// The statements of a transaction and of the connection, which no entry
// declares.
bool Infrastructure(const std::string &text) {
  return absl::c_any_of(
      std::initializer_list<std::string_view>{"SAVEPOINT", "RELEASE", "BEGIN",
                                              "COMMIT", "ROLLBACK", "PRAGMA",
                                              kLookAtJournalMode},
      [&](std::string_view prefix) { return absl::StartsWith(text, prefix); });
}

// The texts the baseline prepared against those the entry declares.
void CheckPrepared(const SqlEntry &entry,
                   const std::vector<std::string> &prepared,
                   std::vector<std::string> &problems) {
  absl::btree_set<std::string> declared(entry.statements.begin(),
                                        entry.statements.end());
  absl::btree_set<std::string> ran;
  for (const std::string &text : prepared) {
    if (!Infrastructure(text)) {
      ran.insert(text);
    }
  }
  for (const std::string &text : ran) {
    if (!declared.contains(text)) {
      problems.push_back(absl::StrCat("prepares, undeclared: ", text));
    }
  }
  for (const std::string &text : declared) {
    if (!ran.contains(text)) {
      problems.push_back(absl::StrCat("declares, never prepares: ", text));
    }
  }
}

// A mutant, and what the scopes have made of it so far.
struct MutantRun {
  const Mutant *absl_nonnull mutant;
  bool listed = false;  // as changing nothing
  bool found = false;   // a run differed from the specification
  int64_t swaps = 0;    // times the mutant's text was the one prepared
};

// While it lives, the function prepares the mutant's text in place of the
// original's; the times it did are added to the run's.
class MutantInPlace {
 public:
  explicit MutantInPlace(MutantRun &run) : run_(run) {
    TheHook().from = run.mutant->from;
    TheHook().to = run.mutant->to;
    TheHook().swaps = 0;
  }
  ~MutantInPlace() {
    run_.swaps += TheHook().swaps;
    TheHook().from = {};
    TheHook().to = {};
  }
  MutantInPlace(const MutantInPlace &) = delete;
  MutantInPlace(MutantInPlace &&) = delete;
  MutantInPlace &operator=(const MutantInPlace &) = delete;
  MutantInPlace &operator=(MutantInPlace &&) = delete;

 private:
  MutantRun &run_;
};

// Whether a part checks the function itself against its specification, or only
// its mutants.
enum class Baseline : uint8_t { kChecked, kElsewhere };

// The function and each mutant that no scope has found yet through a scope, a
// mutant up to the first database that finds it. Each database is made, and its
// specification asked, once for all of them: that is most of the time.
//
// A mutant waits until the function first prepares its text: until then the two
// do the same. Where the baseline is checked elsewhere, the function runs only
// while a mutant waits. A mutant listed as changing nothing is run on the
// default bound of rows, not the scope's raised one.
class ScopeRun {
 public:
  ScopeRun(const Plan &plan, const SqlEntry &entry, Baseline baseline,
           sqlite3::Connection conn)
      : plan_(plan),
        entry_(entry),
        baseline_(baseline),
        harness_(std::move(conn)),
        arguments_(Arguments(plan.arguments, plan)) {}

  absl::StatusOr<ScopeResult> Run(std::vector<MutantRun> &runs) {
    for (MutantRun &run : runs) {
      if (run.found) {
        continue;
      }
      if (run.mutant->from.empty()) {  // of the schema: it waits for no text
        RETURN_IF_ERROR(GoLive(run));
      } else {
        waiting_.push_back(&run);
      }
    }
    RETURN_IF_ERROR(ForEachDatabase(
        plan_, entry_,
        [&](const SqlDb &db, size_t rows) { return See(db, rows); }));
    result_.prepared_nothing =
        FunctionRuns() && absl::c_all_of(result_.prepared, Infrastructure);
    return std::move(result_);
  }

 private:
  // A mutant that no database has told from the original yet.
  struct Live {
    MutantRun *absl_nonnull run;
    // Its own, so that a statement is prepared once.
    absl_nonnull std::unique_ptr<Harness> harness;
  };

  bool FunctionRuns() const {
    return baseline_ == Baseline::kChecked || !waiting_.empty();
  }

  // Runs `db`, which has `rows` rows; whether there is more to see.
  absl::StatusOr<bool> See(const SqlDb &db, size_t rows) {
    if (rows > static_cast<size_t>(kSqlDefaultRowsMax)) {
      std::erase_if(waiting_, [](const MutantRun *absl_nonnull run) {
        return run->listed;
      });
      std::erase_if(live_, [](const Live &one) { return one.run->listed; });
    }
    wants_.assign(arguments_.size(), std::nullopt);
    if (FunctionRuns()) {
      TheHook().record = &result_.prepared;
      absl::Status ran = RunFunction(db);
      TheHook().record = nullptr;
      RETURN_IF_ERROR(ran);
      RETURN_IF_ERROR(WakeWaiting());
    }
    RETURN_IF_ERROR(TryMutants(db));
    return FunctionRuns() || !live_.empty();
  }

  absl::Status RunFunction(const SqlDb &db) {
    for (size_t a = 0; a < arguments_.size(); ++a) {
      if (baseline_ == Baseline::kElsewhere) {
        RETURN_IF_ERROR(
            Observe(harness_, plan_, entry_, db, arguments_[a], After::kLeft)
                .status());
        continue;
      }
      ASSIGN_OR_RETURN(Observed got,
                       Observe(harness_, plan_, entry_, db, arguments_[a]));
      if (got.impossible_before) {
        continue;
      }
      ++result_.databases;
      SqlOutcome want = Specified(entry_, db, arguments_[a]);
      NoteSpecProblem();
      if (!Same(want, got) || got.impossible_after) {
        Differs(db, arguments_[a], want, got);
      }
      wants_[a] = std::move(want);
    }
    return absl::OkStatus();
  }

  absl::Status GoLive(MutantRun &run) {
    ASSIGN_OR_RETURN(sqlite3::Connection conn,
                     EmptyConnection(WithSchema(entry_, run.mutant->script)));
    live_.push_back(Live{.run = &run,
                         .harness = std::make_unique<Harness>(
                             std::move(conn), run.mutant->script)});
    if (run.mutant->script.empty()) {
      live_.back().harness->originals = &harness_.own;
    }
    return absl::OkStatus();
  }

  // The waiting mutants whose text the function has prepared by now go live.
  absl::Status WakeWaiting() {
    std::vector<MutantRun *absl_nonnull> still;
    for (MutantRun *run : waiting_) {
      if (absl::c_linear_search(result_.prepared, run->mutant->from)) {
        RETURN_IF_ERROR(GoLive(*run));
      } else {
        still.push_back(run);
      }
    }
    waiting_ = std::move(still);
    return absl::OkStatus();
  }

  // Runs the live mutants on `db`; those it finds live no longer.
  absl::Status TryMutants(const SqlDb &db) {
    std::vector<Live> left;
    for (Live &one : live_) {
      ASSIGN_OR_RETURN(one.run->found, Finds(db, one));
      if (!one.run->found) {
        left.push_back(std::move(one));
      }
    }
    live_ = std::move(left);
    // (What it asked and named is noted when the function itself runs.)
    SqlSpecProblems().clear();
    SqlSpecColumns().clear();
    return absl::OkStatus();
  }

  // Whether the function with the mutant in place differs from what the
  // specification says on `db` for any of the arguments.
  absl::StatusOr<bool> Finds(const SqlDb &db, Live &one) {
    MutantInPlace in_place(*one.run);
    for (size_t a = 0; a < arguments_.size(); ++a) {
      ASSIGN_OR_RETURN(Observed got,
                       Observe(*one.harness, plan_, entry_, db, arguments_[a]));
      if (got.impossible_before) {
        continue;
      }
      std::optional<SqlOutcome> &want = wants_[a];
      if (!want.has_value()) {
        want = Specified(entry_, db, arguments_[a]);
      }
      if (!Same(*want, got) || got.impossible_after) {
        return true;
      }
    }
    return false;
  }

  void NoteSpecProblem() {
    std::vector<std::string> &problems = SqlSpecProblems();
    if (result_.spec_problem.empty() && !problems.empty()) {
      result_.spec_problem = problems.front();
    }
    problems.clear();
    result_.columns_named.insert(SqlSpecColumns().begin(),
                                 SqlSpecColumns().end());
    SqlSpecColumns().clear();
  }

  void Differs(const SqlDb &db, const SqlCells &args, const SqlOutcome &want,
               const Observed &got) {
    ++result_.differing;
    size_t rows = 0;
    for (const auto &[name, table] : db) {
      rows += table.rows.size();
    }
    if (result_.differing > 1 && rows >= result_.example_rows) {
      return;
    }
    result_.example_rows = rows;
    result_.example = absl::StrCat(
        "database", Show(db), "; arguments ", Show(std::vector<SqlCells>{args}),
        "; got ", absl::StatusCodeToString(got.code), " ", Show(got.rows),
        Show(got.after),
        got.impossible_after ? " (a database the invariant rules refuse)" : "",
        "; specification says ", absl::StatusCodeToString(want.code), " ",
        Show(want.rows), Show(want.after), ShowAlternatives(want));
  }

  const Plan &plan_;
  const SqlEntry &entry_;
  Baseline baseline_;
  Harness harness_;  // the function's own
  std::vector<SqlCells> arguments_;
  std::vector<MutantRun *absl_nonnull> waiting_ = {};
  std::vector<Live> live_ = {};
  // What the specification says of the database, for each of the arguments it
  // was asked for.
  std::vector<std::optional<SqlOutcome>> wants_ = {};
  ScopeResult result_ = {};
};

// What is wrong with what the scopes made of a mutant, if anything.
std::optional<std::string> ProblemOf(const MutantRun &run) {
  const Mutant &mutant = *run.mutant;
  // (A mutant of the schema has no text to swap: it is the connection's.)
  if (run.swaps == 0 && !mutant.from.empty()) {
    return absl::StrCat(mutant.description,
                        ": the mutant never ran: its text was not prepared "
                        "in the scope (or was in the connection's cache "
                        "already), so nothing tells it from the original");
  }
  if (run.found && run.listed) {
    return absl::StrCat(mutant.description,
                        " is listed as changing nothing, and the scope "
                        "finds it");
  }
  if (!run.found && !run.listed) {
    return absl::StrCat(mutant.description,
                        ": no database of the scope tells it from the "
                        "original: list it as equivalent with the reason, or "
                        "the scope is too small");
  }
  return std::nullopt;
}

}  // namespace

namespace {

// What is wrong with the function over a scope, by a run that checked it.
void CheckBaseline(const Plan &plan, const ScopeResult &base,
                   std::vector<std::string> &problems) {
  if (!base.spec_problem.empty()) {
    problems.push_back(base.spec_problem);
  }
  for (const std::string &column : base.columns_named) {
    if (!plan.varying.contains(column) &&
        !absl::c_linear_search(plan.fixed, column)) {
      problems.push_back(absl::StrCat(
          "the specification names ", column,
          ", which does not vary in the scope: name it in .vary, hold it "
          "still in .fixed (another scope then varies it), or the "
          "specification says only what the program under test left"));
    }
  }
  if (base.differing > 0) {
    problems.push_back(absl::StrCat(
        base.differing, " of ", base.databases,
        " runs differ from the specification; the smallest: ", base.example));
  }
}

// What is wrong with the mutants as a whole: a statement no operator changes,
// a listed equivalent that names no mutant.
void CheckMutantList(const SqlEntry &entry, const std::vector<Mutant> &mutants,
                     std::vector<std::string> &problems) {
  for (std::string_view sql : entry.statements) {
    if (!absl::c_any_of(mutants,
                        [&](const Mutant &m) { return m.from == sql; })) {
      problems.push_back(absl::StrCat(
          "no operator changes ", sql,
          ": a statement with no mutant is no test of it; add the operator "
          "that does"));
    }
  }
  absl::btree_set<std::string_view> names;
  for (const Mutant &m : mutants) {
    if (!names.insert(m.description).second) {
      problems.push_back(
          absl::StrCat("two mutants have the same name: ", m.description));
    }
  }
  for (const SqlEquivalent &e : entry.equivalent) {
    if (!absl::c_any_of(mutants, [&](const Mutant &m) {
          return m.description == e.mutant;
        })) {
      problems.push_back(
          absl::StrCat("the listed equivalent names no mutant: ", e.mutant));
    }
  }
}

// The scopes of an entry: its own, and its second if it has one.
absl::StatusOr<std::vector<Plan>> PlansOf(const SqlEntry &entry,
                                          SqlEntryReport &report) {
  std::vector<SqlScopeShape> shapes = {entry.first.value_or(
      SqlScopeShape{.row_tables = entry.row_tables,
                    .rows_max = entry.rows_max,
                    .attribute_tuples = entry.attribute_tuples,
                    .limits = entry.limits})};
  if (entry.second.has_value()) {
    shapes.push_back(*entry.second);
  }
  shapes.insert(shapes.end(), entry.more_scopes.begin(),
                entry.more_scopes.end());
  std::vector<Plan> plans;
  for (const SqlScopeShape &shape : shapes) {
    ASSIGN_OR_RETURN(Plan plan, BuildPlan(entry, shape));
    report.problems.insert(report.problems.end(), plan.problems.begin(),
                           plan.problems.end());
    if (shape.rows_max < 1) {
      report.problems.emplace_back("the scope is empty: no database has a row");
    }
    plans.push_back(std::move(plan));
  }
  return plans;
}

// The databases of all the entry's scopes are over the limit exactly when it
// says why.
void CheckScopeSize(const SqlEntry &entry, SqlEntryReport &report) {
  if (report.databases > kSqlDatabasesMax && entry.large_scope.empty()) {
    report.problems.push_back(absl::StrCat(
        "the scopes have ", report.databases, " databases, over the ",
        kSqlDatabasesMax,
        " an entry has without a reason: make a scope smaller (rows_max, "
        ".vary, .ids, .second), or say in .large_scope what the larger "
        "scope finds that a smaller one does not"));
  }
  if (report.databases <= kSqlDatabasesMax && !entry.large_scope.empty()) {
    report.problems.emplace_back(
        "the scopes are within the limit of databases: take .large_scope "
        "off");
  }
}

// Whether a scope other than `at` varies `column`.
bool VariesElsewhere(const std::vector<Plan> &plans, size_t at,
                     const std::string &column) {
  for (size_t other = 0; other < plans.size(); ++other) {
    if (other != at && plans[other].varying.contains(column)) {
      return true;
    }
  }
  return false;
}

// What is wrong with the scopes as a whole: a column a scope holds still
// (.fixed) that no other scope varies (what is held still in each scope is
// checked in none).
void CheckScopes(const std::vector<Plan> &plans,
                 std::vector<std::string> &problems) {
  for (size_t at = 0; at < plans.size(); ++at) {
    for (const std::string &column : plans[at].fixed) {
      if (!VariesElsewhere(plans, at, column)) {
        problems.push_back(absl::StrCat(
            "scope ", at, " holds ", column,
            " still (.fixed), and no other scope varies it: what is held "
            "still in each scope is checked in none"));
      }
    }
  }
}

// The columns, as table.column, that have more than one value in the rows of
// the scope.
absl::btree_set<std::string> ColumnsThatVary(const Plan &plan) {
  absl::btree_map<std::string, SqlCell> first;
  absl::btree_set<std::string> vary;
  for (const Slot &slot : plan.slots) {
    std::span<const std::string> names = plan.empty.at(slot.table).columns;
    for (const SqlCells &row : slot.options) {
      for (size_t c = 0; c < names.size(); ++c) {
        std::string column = absl::StrCat(slot.table, ".", names[c]);
        if (first.try_emplace(column, row[c]).first->second != row[c]) {
          vary.insert(std::move(column));
        }
      }
    }
  }
  return vary;
}

// SqlEntryReport::never_together.
std::vector<std::string> PairsNeverTogether(const std::vector<Plan> &plans) {
  std::vector<absl::btree_set<std::string>> scopes;
  absl::btree_set<std::string> all;
  scopes.reserve(plans.size());
  for (const Plan &plan : plans) {
    scopes.push_back(ColumnsThatVary(plan));
    all.insert(scopes.back().begin(), scopes.back().end());
  }
  std::vector<std::string> pairs;
  for (auto a = all.begin(); a != all.end(); ++a) {
    for (auto b = std::next(a); b != all.end(); ++b) {
      bool together = absl::c_any_of(scopes, [&](const auto &scope) {
        return scope.contains(*a) && scope.contains(*b);
      });
      if (!together) {
        pairs.push_back(absl::StrCat(*a, " and ", *b));
      }
    }
  }
  return pairs;
}

// The mutants of the part. The listed ones, which live to the end of every
// scope and cost the most, are dealt one to a part, and the others after
// them: no part has two of them while another has none.
std::vector<MutantRun> Dealt(const SqlEntry &entry,
                             const std::vector<Mutant> &mutants, SqlPart part) {
  std::vector<MutantRun> runs;
  size_t listed_seen = 0;
  size_t others_seen = static_cast<size_t>(absl::c_count_if(
      mutants, [&](const Mutant &m) { return Listed(entry, m.description); }));
  for (const Mutant &mutant : mutants) {
    bool listed = Listed(entry, mutant.description);
    size_t &seen = listed ? listed_seen : others_seen;
    if (seen++ % part.count == part.index) {
      runs.push_back(MutantRun{.mutant = &mutant, .listed = listed});
    }
  }
  return runs;
}

absl::Status CheckEntry(const SqlEntry &entry, SqlPart part,
                        SqlEntryReport &report) {
  if (part.count == 0 || part.index >= part.count) {
    report.problems.push_back(
        absl::StrCat("part ", part.index, " of ", part.count,
                     " is no part: the mutants it would run are run by none"));
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::vector<Plan> plans, PlansOf(entry, report));
  if (!report.problems.empty()) {
    return absl::OkStatus();
  }
  CheckScopes(plans, report.problems);
  ASSIGN_OR_RETURN(std::vector<Mutant> mutants,
                   MutantsOf(entry, plans.front()));
  CheckMutantList(entry, mutants, report.problems);
  report.mutants_total = static_cast<int>(mutants.size());
  std::vector<MutantRun> runs = Dealt(entry, mutants, part);
  for (const MutantRun &run : runs) {
    report.ran.emplace_back(run.mutant->description);
  }
  Baseline baseline =
      part.index == 0 ? Baseline::kChecked : Baseline::kElsewhere;
  std::vector<std::string> prepared;  // by the function in all the scopes
  for (size_t at = 0; at < plans.size(); ++at) {
    ASSIGN_OR_RETURN(sqlite3::Connection conn,
                     EmptyConnection(WithSchema(entry, "")));
    ASSIGN_OR_RETURN(
        ScopeResult scope,
        ScopeRun(plans[at], entry, baseline, std::move(conn)).Run(runs));
    report.databases += scope.databases;
    prepared.insert(prepared.end(), scope.prepared.begin(),
                    scope.prepared.end());
    if (scope.prepared_nothing) {
      report.problems.push_back(
          absl::StrCat("the function prepares nothing in scope ", at,
                       ": no mutant of a statement runs there"));
    }
    CheckBaseline(plans[at], scope, report.problems);
  }
  if (baseline == Baseline::kChecked) {
    CheckPrepared(entry, prepared, report.problems);
    CheckScopeSize(entry, report);
    report.never_together = PairsNeverTogether(plans);
  }
  for (const MutantRun &run : runs) {
    ++report.mutants;
    if (std::optional<std::string> problem = ProblemOf(run)) {
      report.problems.push_back(*std::move(problem));
    } else if (run.found) {
      ++report.found;
    }
  }
  return absl::OkStatus();
}

}  // namespace

std::string_view SqlGroupName(SqlGroup group) {
  switch (group) {
    case SqlGroup::kCore:
      return "core";
    case SqlGroup::kDirty:
      return "dirty";
    case SqlGroup::kXattrs:
      return "xattrs";
    case SqlGroup::kHeldMounts:
      return "held_mounts";
    case SqlGroup::kXattrWrites:
      return "xattr_writes";
    case SqlGroup::kIdentity:
      return "identity";
    case SqlGroup::kNames:
      return "names";
    case SqlGroup::kMarks:
      return "marks";
    case SqlGroup::kInodeRows:
      return "inode_rows";
    case SqlGroup::kUpsert:
      return "upsert";
    case SqlGroup::kRecover:
      return "recover";
    case SqlGroup::kCoveredNew:
      return "covered_new";
    case SqlGroup::kSweep:
      return "sweep";
    case SqlGroup::kFailures:
      return "failures";
    case SqlGroup::kLinks:
      return "links";
    case SqlGroup::kStart:
      return "start";
    case SqlGroup::kFsck:
      return "fsck";
    case SqlGroup::kCount:
      break;
  }
  return "";
}

std::optional<SqlGroup> SqlGroupNamed(std::string_view name) {
  for (size_t i = 0; i < kSqlGroupCount; ++i) {
    if (SqlGroupName(static_cast<SqlGroup>(i)) == name) {
      return static_cast<SqlGroup>(i);
    }
  }
  return std::nullopt;
}

SqlEntryReport SqlCheckEntry(const SqlEntry &entry, SqlPart part) {
  SqlEntryReport report;
  absl::Status failed = CheckEntry(entry, part, report);
  if (!failed.ok()) {
    report.problems.push_back(failed.ToString());
  }
  return report;
}
}  // namespace dcfs

extern "C" int __wrap_sqlite3_prepare_v3(sqlite3 *absl_nonnull db,
                                         const void *absl_nonnull sql, int size,
                                         unsigned int flags,
                                         sqlite3_stmt **absl_nonnull stmt,
                                         const void **absl_nullable tail) {
  dcfs::PrepareHook &hook = dcfs::TheHook();
  std::string_view text(static_cast<const char *>(sql),
                        static_cast<size_t>(size));
  if (hook.record != nullptr && hook.in_function) {
    hook.record->emplace_back(text);
  }
  if (!hook.in_function || hook.from.empty() || text != hook.from) {
    return __real_sqlite3_prepare_v3(db, sql, size, flags, stmt, tail);
  }
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "sqlite3_prepare_v3"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  ++hook.swaps;
  int rc = __real_sqlite3_prepare_v3(
      db, hook.to.data(), static_cast<int>(hook.to.size()), flags, stmt, tail);
  // The caller checks that the whole text was one statement: say it was.
  if (rc == 0 && tail != nullptr) {
    *tail = std::to_address(text.end());
  }
  return rc;
}
