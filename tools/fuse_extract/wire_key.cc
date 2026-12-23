// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/wire_key.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The value of the field `name=` of a row's `|`-separated fields, or "".
std::string_view Field(const std::vector<std::string_view> &fields,
                       std::string_view name) {
  for (std::string_view field : fields) {
    if (absl::ConsumePrefix(&field, name)) {
      return field;
    }
  }
  return "";
}

// The items of an in side, `A;B`: a `;` inside brackets belongs to an item.
std::vector<std::string_view> Items(std::string_view in) {
  std::vector<std::string_view> items;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i <= in.size(); ++i) {
    if (i < in.size() && in[i] == '[') {
      ++depth;
    } else if (i < in.size() && in[i] == ']') {
      --depth;
    } else if (i == in.size() || (in[i] == ';' && depth == 0)) {
      items.push_back(in.substr(start, i - start));
      start = i + 1;
    }
  }
  return items;
}

// The size an item stands for, `N` or `N[text]`, if it is one.
bool SizeOf(std::string_view item, uint64_t &size) {
  return absl::SimpleAtoi(item.substr(0, item.find('[')), &size);
}

// The words before the first `|` of a derived row: kernel, site, `derived`.
constexpr size_t kHeadWords = 3;
// The fields of a derived row: the head, via, op, in, out, flags, compat, and
// the guard.
constexpr size_t kMinFields = 8;

// What the items of an in side add up to, in the order the wire has them.
struct Layout {
  uint64_t fixed = 0;
  int strings = 0;
  // What counts the payload: a field, `*` for one that is not named, or
  // nothing when there is no payload.
  std::string_view rest;

  // Whether the last item was a string's bytes without its NUL, which the next
  // must be.
  bool open = false;

  // Takes the next item; false when it is not where the keys can say it is
  // (anything after a payload, a size after a string) or is not an item.
  bool Add(std::string_view item) {
    uint64_t size = 0;
    bool nul = absl::StartsWith(item, "nul[");
    if (!rest.empty() || nul != open) {
      return false;
    }
    open = absl::StartsWith(item, "chars[");
    if (nul || open) {
      strings += nul ? 1 : 0;
      return true;
    }
    if (SizeOf(item, size)) {
      fixed += size;
      return strings == 0;
    }
    if (absl::StartsWith(item, "cstr[")) {
      ++strings;
      return true;
    }
    std::string_view count = item;
    if (absl::ConsumePrefix(&count, "bytes[len == arg0.") &&
        absl::ConsumeSuffix(&count, "]")) {
      rest = count;
    } else if (absl::StartsWith(item, "eq[")) {
      rest = "*";
    }
    return !rest.empty();
  }
};

}  // namespace

absl::StatusOr<DerivedRow> ParseDerivedRow(std::string_view line) {
  std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
  std::vector<std::string_view> head =
      absl::StrSplit(fields.front(), ' ', absl::SkipEmpty());
  if (head.size() != kHeadWords || head[kHeadWords - 1] != "derived" ||
      fields.size() < kMinFields) {
    return absl::InvalidArgumentError(
        absl::StrCat("not a derived row: ", line));
  }
  std::string_view op = Field(fields, "op=");
  size_t open = op.find('[');
  if (open == std::string_view::npos || op.back() != ']') {
    return absl::InvalidArgumentError(absl::StrCat("no opcode name: ", line));
  }
  op = op.substr(open + 1, op.size() - open - 2);
  absl::ConsumePrefix(&op, "FUSE_");
  return DerivedRow{.kernel = std::string(head[0]),
                    .site = std::string(head[1]),
                    .opcode = std::string(op),
                    .in = std::string(Field(fields, "in=")),
                    .compat = std::string(Field(fields, "compat="))};
}

std::string WireDevKey(const DerivedRow &row) {
  Layout layout;
  if (row.in != "-") {
    for (std::string_view item : Items(row.in)) {
      if (!layout.Add(item)) {
        return "";
      }
    }
  }
  if (layout.open) {
    return "";
  }
  if (layout.rest.empty() && layout.strings == 0) {
    return absl::StrCat(row.opcode, " len=", layout.fixed);
  }
  return absl::StrCat(
      row.opcode, " fixed=", layout.fixed,
      layout.strings == 0 ? "" : absl::StrCat(" cstr=", layout.strings),
      layout.rest.empty() ? "" : absl::StrCat(" rest == ", layout.rest));
}

bool Explains(std::string_view wire_key, std::string_view observed) {
  if (wire_key.empty()) {
    return false;
  }
  constexpr std::string_view kRest = "rest == ";
  constexpr std::string_view kAnyField = "rest == *";
  if (absl::EndsWith(wire_key, kAnyField)) {
    std::string_view prefix =
        wire_key.substr(0, wire_key.size() - kAnyField.size());
    return absl::StartsWith(observed, absl::StrCat(prefix, kRest)) &&
           observed.size() > prefix.size() + kRest.size();
  }
  return wire_key == observed;
}

}  // namespace dcfs
