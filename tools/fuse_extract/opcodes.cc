// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/opcodes.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

// The largest value a row can show: rows are sorted bytewise on four digits.
constexpr int64_t kLargestValue = 9999;

// The text of a hand-built request's row (survey.h, HandBuiltRows).
constexpr std::string_view kHandBuilt = " not modelled: hand-built request";

// The enumerators of `enum fuse_opcode` the unit defines, in source order;
// nullopt when it does not define it.
std::optional<std::vector<Opcode>> EnumOf(clang::ASTContext &unit) {
  for (const clang::Decl *decl : unit.getTranslationUnitDecl()->decls()) {
    const auto *definition = llvm::dyn_cast<clang::EnumDecl>(decl);
    if (definition == nullptr || !definition->isCompleteDefinition() ||
        definition->getName() != "fuse_opcode") {
      continue;
    }
    std::vector<Opcode> opcodes;
    for (const clang::EnumConstantDecl *constant : definition->enumerators()) {
      opcodes.push_back({.name = constant->getName().str(),
                         .value = constant->getInitVal().getSExtValue()});
    }
    return opcodes;
  }
  return std::nullopt;
}

bool SameEnumerators(const std::vector<Opcode> &a,
                     const std::vector<Opcode> &b) {
  return std::ranges::equal(a, b, [](const Opcode &x, const Opcode &y) {
    return x.name == y.name && x.value == y.value;
  });
}

// What a row says of the opcode it names.
enum class Send { kNone, kDerived, kRefused, kHandBuilt };

Send SendOf(std::string_view row) {
  if (absl::StrContains(row, kHandBuilt)) {
    return Send::kHandBuilt;
  }
  if (KindOf(row) == RowKind::kRefusal) {
    return Send::kRefused;
  }
  return absl::StrContains(row, " derived | via=") ? Send::kDerived
                                                   : Send::kNone;
}

// The value a row's `op=N[TEXT]` names; nullopt when it names none.
std::optional<int64_t> NamedValue(std::string_view row) {
  constexpr std::string_view kOp = " | op=";
  size_t at = row.find(kOp);
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view op = row.substr(at + kOp.size());
  op = op.substr(0, op.find(" | "));
  int64_t value = 0;
  if (!absl::SimpleAtoi(op.substr(0, op.find('[')), &value)) {
    return std::nullopt;
  }
  return value;
}

std::string_view StatusOf(const std::array<int, 3> &counts) {
  int others = counts[1] + counts[2];
  if (counts[0] > 0) {
    return others > 0 ? "derived and others" : "derived only";
  }
  return others > 0 ? "none derived" : "no sender identified";
}

}  // namespace

absl::StatusOr<std::vector<Opcode>> DeclaredOpcodes(
    std::string_view kernel, std::span<clang::ASTContext *const> units) {
  std::optional<std::vector<Opcode>> agreed;
  for (clang::ASTContext *unit : units) {
    std::optional<std::vector<Opcode>> opcodes = EnumOf(*unit);
    if (!opcodes.has_value()) {
      continue;
    }
    if (agreed.has_value() && !SameEnumerators(*agreed, *opcodes)) {
      return absl::FailedPreconditionError(
          absl::StrCat(kernel, ": the units disagree about enum fuse_opcode"));
    }
    agreed = std::move(opcodes);
  }
  if (!agreed.has_value()) {
    return absl::FailedPreconditionError(absl::StrCat(
        kernel, ": no unit defines enum fuse_opcode (include/uapi/linux/"
                "fuse.h)"));
  }
  for (const Opcode &opcode : *agreed) {
    if (opcode.value < 0 || opcode.value > kLargestValue) {
      return absl::FailedPreconditionError(
          absl::StrCat(kernel, ": ", opcode.name, " = ", opcode.value,
                       " is outside 0 to ", kLargestValue));
    }
  }
  std::ranges::sort(*agreed, [](const Opcode &a, const Opcode &b) {
    return a.value != b.value ? a.value < b.value : a.name < b.name;
  });
  return *std::move(agreed);
}

absl::StatusOr<std::vector<std::string>> OpRows(
    std::string_view kernel, std::span<const Opcode> declared,
    std::span<const std::string> rows) {
  // For each declared value: derived, refused and hand-built rows naming it.
  absl::btree_map<int64_t, std::array<int, 3>> counts;
  for (const Opcode &opcode : declared) {
    counts[opcode.value] = {0, 0, 0};
  }
  for (const std::string &row : rows) {
    Send send = SendOf(row);
    std::optional<int64_t> value = NamedValue(row);
    if (send == Send::kNone || !value.has_value()) {
      continue;
    }
    auto found = counts.find(*value);
    if (found == counts.end()) {
      return absl::FailedPreconditionError(absl::StrCat(
          kernel, ": a row names opcode ", *value,
          ", which is not declared by enum fuse_opcode: ", row));
    }
    ++found->second[static_cast<size_t>(send) - 1];
  }
  std::vector<std::string> out;
  for (const Opcode &opcode : declared) {
    const std::array<int, 3> &count = counts[opcode.value];
    std::vector<std::string_view> same;
    for (const Opcode &other : declared) {
      if (other.value == opcode.value && other.name != opcode.name) {
        same.push_back(other.name);
      }
    }
    std::string row = absl::StrFormat(
        "%s op %04d %s | derived=%d refused=%d hand-built=%d | %s", kernel,
        opcode.value, opcode.name, count[0], count[1], count[2],
        StatusOf(count));
    if (!same.empty()) {
      absl::StrAppend(&row, " | same value as ", absl::StrJoin(same, ", "));
    }
    out.push_back(std::move(row));
  }
  return out;
}

}  // namespace dcfs
