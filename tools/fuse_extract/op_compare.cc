// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/op_compare.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// The numbers of a dotted version, nullopt when a part is not one.
std::optional<std::vector<int64_t>> VersionParts(std::string_view version) {
  std::vector<int64_t> parts;
  for (std::string_view part : absl::StrSplit(version, '.')) {
    int64_t number = 0;
    if (!absl::SimpleAtoi(part, &number)) {
      return std::nullopt;
    }
    parts.push_back(number);
  }
  return parts;
}

// Version order: by the numbers of the parts (6.9 before 6.12), and as text
// when either is not dotted numbers.
struct VersionLess {
  bool operator()(const std::string &a, const std::string &b) const {
    std::optional<std::vector<int64_t>> left = VersionParts(a);
    std::optional<std::vector<int64_t>> right = VersionParts(b);
    if (left.has_value() && right.has_value()) {
      return *left < *right;
    }
    return a < b;
  }
};

// The fields of an op row, `KERNEL op VALUE NAME | ...`, by space.
constexpr size_t kKernelField = 0;
constexpr size_t kWordField = 1;
constexpr size_t kValueField = 2;
constexpr size_t kNameField = 3;
constexpr size_t kOpRowFields = 4;

// The names of each value of one kernel's op rows.
using Names = absl::btree_map<int64_t, absl::btree_set<std::string>>;
using Kernels = absl::btree_map<std::string, Names, VersionLess>;

// The op rows (`KERNEL op VALUE NAME | ...`, opcodes.h) of the texts.
Kernels KernelsOf(std::span<const std::string> texts) {
  Kernels kernels;
  for (const std::string &text : texts) {
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> fields =
          absl::StrSplit(line, ' ', absl::SkipEmpty());
      if (fields.size() < kOpRowFields || fields[kWordField] != "op") {
        continue;
      }
      int64_t value = 0;
      if (absl::SimpleAtoi(fields[kValueField], &value)) {
        kernels[std::string(fields[kKernelField])][value].emplace(
            fields[kNameField]);
      }
    }
  }
  return kernels;
}

std::string ListOf(const std::vector<std::string> &entries) {
  return entries.empty() ? "none" : absl::StrJoin(entries, " ");
}

// What `after` adds to, takes from and renames in `before`:
//   added: NAME(N) ... | removed: NAME(N) ... | renamed: N:OLD>NEW ...
std::string DeltaText(const Names &before, const Names &after) {
  std::vector<std::string> added;
  std::vector<std::string> removed;
  std::vector<std::string> renamed;
  for (const auto &[value, names] : after) {
    auto found = before.find(value);
    if (found == before.end()) {
      for (const std::string &name : names) {
        added.push_back(absl::StrCat(name, "(", value, ")"));
      }
    } else if (found->second != names) {
      renamed.push_back(absl::StrCat(value, ":",
                                     absl::StrJoin(found->second, ","), ">",
                                     absl::StrJoin(names, ",")));
    }
  }
  for (const auto &[value, names] : before) {
    if (!after.contains(value)) {
      for (const std::string &name : names) {
        removed.push_back(absl::StrCat(name, "(", value, ")"));
      }
    }
  }
  return absl::StrCat("added: ", ListOf(added), " | removed: ", ListOf(removed),
                      " | renamed: ", ListOf(renamed));
}

}  // namespace

std::vector<std::string> OpCompareRows(std::span<const std::string> texts) {
  std::vector<std::string> rows;
  const std::string *previous = nullptr;
  const Names *previous_names = nullptr;
  Kernels kernels = KernelsOf(texts);
  for (const auto &[kernel, names] : kernels) {
    if (previous == nullptr) {
      rows.push_back(
          absl::StrCat(kernel, " ops compared with -: no predecessor"));
    } else {
      rows.push_back(absl::StrCat(kernel, " ops compared with ", *previous,
                                  " | ", DeltaText(*previous_names, names)));
    }
    previous = &kernel;
    previous_names = &names;
  }
  return rows;
}

std::string OpChanges(std::string_view old_table, std::string_view new_table) {
  Kernels before = KernelsOf(std::vector<std::string>{std::string(old_table)});
  Kernels after = KernelsOf(std::vector<std::string>{std::string(new_table)});
  if (before.empty()) {
    return "op changes: the checked-in table has no op rows\n";
  }
  if (after.empty()) {
    return "op changes: the regenerated table has no op rows\n";
  }
  const auto &[old_kernel, old_names] = *before.rbegin();
  const auto &[new_kernel, new_names] = *after.rbegin();
  std::string delta = DeltaText(old_names, new_names);
  std::vector<std::string_view> parts = absl::StrSplit(delta, " | ");
  return absl::StrCat("op changes, ", old_kernel, " (checked in) to ",
                      new_kernel, " (regenerated):\n  ",
                      absl::StrJoin(parts, "\n  "), "\n");
}

}  // namespace dcfs
