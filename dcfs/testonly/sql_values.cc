// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The values the columns take in the exhaustive scopes (sql_exhaustive.h): a
// line for each column that is not a key and names no inode, of its table or
// of every table (`*`). A line is a choice of the cases the code tells apart
// (a directory's mode and a file's, a flag of 2, a state of each kind): the
// first is the one a column takes where no statement names it, and an empty
// line is a column that is only ever NULL (NULL is added, first, where the
// schema allows it). A column with no line is a problem of the entry.
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {
namespace {

constexpr int64_t kDirectoryMode = 040755;
constexpr int64_t kFileMode = 0100644;
constexpr int64_t kStubId = -1;  // a stub's id is below zero (schema.sql)
constexpr int64_t kEio = 5;      // EIO (asm-generic/errno-base.h)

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

const absl::btree_map<std::string_view, SqlCells> &Lines() {
  static const absl::NoDestructor<absl::btree_map<std::string_view, SqlCells>>
      kLines(absl::btree_map<std::string_view, SqlCells>{
          // The row's own key, where a UNIQUE wants each row's distinct.
          {"inodes.backing_ino", Numbers({kSqlOwnKey})},
          {"inodes.backing_gen", Numbers({0})},
          {"*.fuse_gen", Numbers({1})},
          {"inodes.handle_type", {}},
          {"inodes.handle", {}},
          {"*.attrs_valid", Numbers({0, 1})},
          {"*.mode", Numbers({kDirectoryMode, kFileMode})},
          {"*.nlink", Numbers({1, 0})},
          {"*.uid", Numbers({0})},
          {"*.gid", Numbers({0})},
          {"*.rdev", Numbers({0})},
          {"*.size", Numbers({0})},
          {"*.blocks", Numbers({0})},
          {"*.blksize", Numbers({0})},
          {"*.atime_s", Numbers({0})},
          {"*.atime_ns", Numbers({0})},
          {"*.mtime_s", Numbers({0})},
          {"*.mtime_ns", Numbers({0})},
          {"*.ctime_s", Numbers({0})},
          {"*.ctime_ns", Numbers({0})},
          {"*.btime_s", {}},
          {"*.btime_ns", {}},
          {"inodes.xattrs_complete", Numbers({0, 1})},
          {"inodes.removing_only_link", Numbers({0, 1, 2})},
          {"dentries.state",
           Texts({"present", "absent", "unknown", "refused"})},
          {"subvolumes.id", Numbers({kStubId})},
          {"directories.children_complete", Numbers({0, 1, 2})},
          {"directories.epoch", Numbers({0, 1})},
          {"symlinks.target", Texts({"x"})},
          {"xattrs.state", Texts({"present", "absent", "unknown"})},
          {"xattrs.value", Texts({"x"})},
          {"xattrs.recorded", Numbers({0, 1})},
          {"dirty.reason", Texts({"mutation", "atime", "store"})},
          {"dirty.seq", Numbers({0, 1, 2})},
          {"dirty.carried", Numbers({0, 1})},
          {"dirty.needs", Numbers({0, 1, 2, 3})},
          // An errno of a failed write nobody has been told of, or none.
          {"dirty.untold", Numbers({0, kEio})},
          {"held_inodes.copied", Numbers({0, 1})},
          {"held_inodes.written", Numbers({0, 1})},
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

std::optional<std::vector<SqlCell>> SqlValuesOf(std::string_view table,
                                                std::string_view column) {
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
