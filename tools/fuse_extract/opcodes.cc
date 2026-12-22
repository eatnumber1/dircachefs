// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/opcodes.h"

#include <algorithm>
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
#include "clang/AST/DeclBase.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

// The largest value a row can show: the rows are sorted bytewise, so the value
// is right-aligned in a field of ten characters (a space sorts before a digit,
// and the header declares values up to 436207616, FUSE_INIT_BSWAP_RESERVED).
constexpr int64_t kLargestValue = 9999999999;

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

// The rows of one value, by kind.
struct Counts {
  int derived = 0;
  int refused = 0;
  int hand_built = 0;
};

std::string_view StatusOf(const Counts &counts) {
  int others = counts.refused + counts.hand_built;
  if (counts.derived > 0) {
    return others > 0 ? "derived and others" : "derived only";
  }
  return others > 0 ? "none derived" : "no sender identified";
}

// The counts of each declared value, from the rows that name it; fails,
// naming the row, on one that names a value that is not declared.
absl::StatusOr<absl::btree_map<int64_t, Counts>> CountRows(
    std::string_view kernel, std::span<const Opcode> declared,
    std::span<const std::string> rows) {
  absl::btree_map<int64_t, Counts> counts;
  for (const Opcode &opcode : declared) {
    counts[opcode.value] = Counts();
  }
  for (const std::string &row : rows) {
    Send send = SendOf(row);
    std::optional<int64_t> value = NamedValue(row);
    if (send == Send::kNone || !value.has_value()) {
      continue;
    }
    auto found = counts.find(*value);
    if (found == counts.end()) {
      return absl::FailedPreconditionError(
          absl::StrCat(kernel, ": a row names opcode ", *value,
                       ", which is not declared by enum fuse_opcode: ", row));
    }
    switch (send) {
      case Send::kDerived:
        ++found->second.derived;
        break;
      case Send::kRefused:
        ++found->second.refused;
        break;
      case Send::kHandBuilt:
        ++found->second.hand_built;
        break;
      case Send::kNone:
        break;
    }
  }
  return counts;
}

// The row of `opcode`, with the other enumerators of its value named.
std::string RowOf(std::string_view kernel, const Opcode &opcode,
                  std::span<const Opcode> declared, const Counts &counts) {
  std::vector<std::string_view> same;
  for (const Opcode &other : declared) {
    if (other.value == opcode.value && other.name != opcode.name) {
      same.push_back(other.name);
    }
  }
  std::string row = absl::StrFormat(
      "%s op %10d %s | derived=%d refused=%d hand-built=%d | %s", kernel,
      opcode.value, opcode.name, counts.derived, counts.refused,
      counts.hand_built, StatusOf(counts));
  if (!same.empty()) {
    absl::StrAppend(&row, " | same value as ", absl::StrJoin(same, ", "));
  }
  return row;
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
    return absl::FailedPreconditionError(
        absl::StrCat(kernel,
                     ": no unit defines enum fuse_opcode (include/uapi/linux/"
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
  absl::StatusOr<absl::btree_map<int64_t, Counts>> counts =
      CountRows(kernel, declared, rows);
  if (!counts.ok()) {
    return counts.status();
  }
  std::vector<std::string> out;
  for (const Opcode &opcode : declared) {
    out.push_back(RowOf(kernel, opcode, declared, counts->at(opcode.value)));
  }
  return out;
}

}  // namespace dcfs
