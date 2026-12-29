// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The values the columns take in the exhaustive scopes (sql_exhaustive.h): a
// line for each column that is not a key and names no inode, of its table or
// of every table (`*`). A line is a choice of the cases the code tells apart
// (a directory's mode and a file's, a flag of 2, a state of each kind): the
// first is the one a column takes where no statement names it, and an empty
// line is a column that is only ever NULL (NULL is added, first, where the
// schema allows it). A column with no line is a problem of the entry.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {
namespace {

constexpr int64_t kDirectoryMode = 040755;
constexpr int64_t kFileMode = 0100644;
constexpr int64_t kLinkMode = 0120777;
// What a directory says of a listed name: an inode of nobody's, a file.
constexpr int64_t kListedIno = 90;
constexpr int64_t kListedType = 0100000;
constexpr int64_t kEio = 5;  // EIO (asm-generic/errno-base.h)

SqlCells Numbers(std::initializer_list<int64_t> numbers) {
  return {numbers.begin(), numbers.end()};
}

SqlCells Texts(std::initializer_list<std::string_view> texts) {
  SqlCells cells;
  for (std::string_view text : texts) {
    cells.emplace_back(std::string(text));
  }
  return cells;
}

// The attribute columns, which a row has all of or none (statx's): they take
// a tuple of values together, never one column's and another's, and each
// column has a number of its own in a tuple, so that a function that reads
// uid for gid is told from one that does not. The first tuple that a column
// of the table allows is the one a column takes where no statement names it
// (NULL for a table that allows it).

const std::vector<SqlTuple> &Tuples() {
  static const absl::NoDestructor<std::vector<SqlTuple>> kTuples([] {
    // The columns, in the order of the numbers each takes.
    constexpr std::array<std::string_view, 16> kColumns = {
        "mode",    "nlink",    "uid",     "gid",      "rdev",    "size",
        "blocks",  "blksize",  "atime_s", "atime_ns", "mtime_s", "mtime_ns",
        "ctime_s", "ctime_ns", "btime_s", "btime_ns"};
    std::vector<SqlTuple> tuples;
    // None: a row whose attributes are not known.
    SqlTuple none;
    for (std::string_view column : kColumns) {
      none[column] = SqlCell{};
    }
    tuples.push_back(none);
    // A directory's, a file's, a file that has no name any more (nlink 0, the
    // row of an unlinked file), and a symlink's; the last has the birth time of
    // the epoch, a reported one that is no time.
    struct Kind {
      int64_t mode;
      int64_t nlink;
      int64_t base;  // the first of the numbers of the other columns
      bool has_btime;
    };
    constexpr std::array<Kind, 4> kKinds = {
        Kind{
            .mode = kDirectoryMode, .nlink = 2, .base = 10, .has_btime = false},
        Kind{.mode = kFileMode, .nlink = 3, .base = 30, .has_btime = true},
        Kind{.mode = kFileMode, .nlink = 0, .base = 50, .has_btime = true},
        Kind{.mode = kLinkMode, .nlink = 1, .base = 70, .has_btime = true}};
    for (const Kind &kind : kKinds) {
      SqlTuple tuple;
      tuple["mode"] = kind.mode;
      tuple["nlink"] = kind.nlink;
      int64_t number = kind.base;
      for (std::string_view column : kColumns) {
        if (column == "mode" || column == "nlink") {
          continue;
        }
        tuple[column] = SqlCell{number++};
      }
      if (!kind.has_btime) {
        tuple["btime_s"] = SqlCell{};
        tuple["btime_ns"] = SqlCell{};
      }
      tuples.push_back(std::move(tuple));
    }
    return tuples;
  }());
  return *kTuples;
}

const absl::btree_map<std::string_view, SqlCells> &Lines() {
  static const absl::NoDestructor<absl::btree_map<std::string_view, SqlCells>>
      kLines(absl::btree_map<std::string_view, SqlCells>{
          // The row's own key, where a UNIQUE wants each row's distinct.
          {"inodes.backing_ino", Numbers({kSqlOwnKey, kSqlSharedNumber})},
          {"inodes.backing_gen", Numbers({kSqlDerivedKey})},
          {"*.fuse_gen", Numbers({1})},
          {"inodes.handle_type", {}},
          {"inodes.handle", {}},
          {"*.attrs_valid", Numbers({0, 1})},
          {"inodes.xattrs_complete", Numbers({0, 1})},
          {"inodes.removing_only_link", Numbers({0, 1, 2})},
          {"dentries.state",
           Texts({"present", "absent", "unknown", "refused"})},
          {"dentries.d_ino", Numbers({kListedIno})},
          {"dentries.d_type", Numbers({kListedType})},
          {"subvolumes.id", Numbers({kSqlStubKey})},
          {"directories.children_complete", Numbers({0, 1, 2})},
          {"directories.epoch", Numbers({0, 1})},
          {"symlinks.target", Texts({"x"})},
          {"xattrs.state", Texts({"present", "absent", "unknown"})},
          {"xattrs.value", Texts({"x", "y"})},
          {"xattrs.recorded", Numbers({0, 1})},
          {"dirty.reason", Texts({"mutation", "atime", "store"})},
          {"dirty.seq", Numbers({0, 1, 2})},
          {"dirty.carried", Numbers({0, 1})},
          {"dirty.needs", Numbers({0, 1, 2, 3})},
          // An errno of a failed write nobody has been told of, or none.
          {"dirty.untold", Numbers({0, kEio})},
          {"held_inodes.copied", Numbers({0, 1})},
          {"held_inodes.written", Numbers({0, 1})},
          // A key, and what is too short for one.
          {"hidden_name_key.key", Texts({"0123456789abcdef", "0"})},
          {"noted_directories.handle_type", Numbers({1, 2})},
          {"noted_directories.handle", Texts({"a", "b"})},
          {"noted_directories.connection", Numbers({kSqlOwnKey})},
          {"taken_name.handle_type", Numbers({1})},
          {"taken_name.handle", Texts({"a"})},
          {"taken_name.name", Texts({"b"})},
          {"taken_name.hidden_name", Texts({"h"})},
          {"late_objects.handle_type", Numbers({1, 2})},
          {"late_objects.handle", Texts({"a", "b"})},
          {"late_objects.ino", Numbers({1, 2})},
          {"late_objects.changed", Numbers({0, 1})},
          // Of the tables above and of late_objects.
          {"*.boot_id", Texts({"1", "2"})},
      });
  return *kLines;
}

}  // namespace

std::vector<std::string> &SqlSpecProblems() {
  static absl::NoDestructor<std::vector<std::string>> problems;
  return *problems;
}

absl::btree_set<std::string> &SqlSpecColumns() {
  static absl::NoDestructor<absl::btree_set<std::string>> columns;
  return *columns;
}

const std::vector<SqlTuple> &SqlAttributeTuples() { return Tuples(); }

bool SqlIsAttributeColumn(std::string_view column) {
  return Tuples().front().contains(column);
}

std::optional<std::vector<SqlCell>> SqlValuesOf(std::string_view table,
                                                std::string_view column) {
  if (SqlIsAttributeColumn(column)) {
    // The values the column takes in the tuples, each once, in their order.
    std::vector<SqlCell> values;
    for (const SqlTuple &tuple : Tuples()) {
      const SqlCell &value = tuple.at(column);
      if (!std::holds_alternative<std::monostate>(value) &&
          !absl::c_linear_search(values, value)) {
        values.push_back(value);
      }
    }
    return values;
  }
  const auto &lines = Lines();
  for (const std::string &key : {std::string(table) + "." + std::string(column),
                                 "*." + std::string(column)}) {
    auto line = lines.find(key);
    if (line != lines.end()) {
      return line->second;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
