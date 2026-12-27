// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/module_text.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kDots = "...) ";
constexpr size_t kSlot = 8;         // of a variable argument
constexpr size_t kLongDouble = 16;  // a long double's

// The brackets and commas of a text that are outside of quotes.
class Marks {
 public:
  Marks(std::string_view text, size_t from) : text_(text), at_(from) {}

  // The index of the next one; npos after the last.
  size_t Next() {
    for (; at_ < text_.size(); ++at_) {
      char c = text_[at_];
      if (c == '"') quoted_ = !quoted_;
      if (!quoted_ && absl::StrContains(",([{<)]}>", c)) return at_++;
    }
    return std::string_view::npos;
  }

 private:
  std::string_view text_;
  size_t at_;
  bool quoted_ = false;
};

int DepthOf(char mark) {
  if (absl::StrContains("([{<", mark)) return 1;
  return absl::StrContains(")]}>", mark) ? -1 : 0;
}

std::string WithUnsetValuesAny(std::string line) {
  static const absl::NoDestructor<RE2> kInsert(
      R"((insertvalue \{[^}]*\}) poison,)");
  static const absl::NoDestructor<RE2> kField(
      R"((insertvalue \{[^}]*\} \{[^}]*) poison( \}))");
  static const absl::NoDestructor<RE2> kVectorOrCall(
      R"(= (insertelement|shufflevector)|^ .*call )");
  static const absl::NoDestructor<RE2> kPoison(R"(\bpoison\b)");
  if (!absl::StrContains(line, "poison")) return line;
  RE2::Replace(&line, *kInsert, R"(\1 undef,)");
  RE2::Replace(&line, *kField, R"(\1 undef\2)");
  if (RE2::PartialMatch(line, *kVectorOrCall)) {
    RE2::GlobalReplace(&line, *kPoison, "undef");
  }
  return line;
}

std::string WithoutBarrier(std::string line) {
  static const absl::NoDestructor<RE2> kBarrier(
      R"re(= (?:tail )?call noundef (i[0-9]+) asm "", "=r,0,[^"]*"\(i[0-9]+ (%[\w.]+)\).*)re");
  if (absl::StrContains(line, " asm \"\"")) {
    RE2::Replace(&line, *kBarrier, R"(= or \1 \2, 0)");
  }
  return line;
}

// Steps 1 and 2 of TextForCrux: what one line needs.
std::string WithKnownValues(std::string_view line) {
  static const absl::NoDestructor<RE2> kAlign(R"re( \[ "align"\([^)]*\) \])re");
  std::string known = WithoutBarrier(WithUnsetValuesAny(std::string(line)));
  if (absl::StrContains(known, "[ \"align\"(")) {
    RE2::Replace(&known, *kAlign, "");
  }
  return absl::StrReplaceAll(known,
                             {{"inttoptr (i64 -1 to ptr)", "@proof_minus_one"},
                              {" = lshr exact i8 ", " = lshr i8 "}});
}

// The first line of `function` after its `define` and the label of its first
// block.
size_t FirstInstruction(const std::vector<std::string> &function) {
  size_t first = 1;
  while (!function[first].starts_with("  ")) ++first;
  return first;
}

// A variable argument: its type and its value, without the attributes between.
struct Argument {
  std::string type;
  std::string value;
  size_t size = kSlot;
};

absl::StatusOr<Argument> ParseArgument(std::string_view text) {
  static const absl::NoDestructor<RE2> kAttribute(
      R"(^(?:noundef|nonnull|signext|zeroext|readonly|nofree|returned|align \d+|(?:range|dereferenceable|dereferenceable_or_null|captures)\([^)]*(?:\([^)]*\)[^)]*)*\)) )");
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(text, absl::MaxSplits(' ', 1));
  constexpr std::array<std::string_view, 5> kKnown = {"ptr", "i32", "i64",
                                                      "double", "x86_fp80"};
  if (!absl::c_linear_search(kKnown, parts.first)) {
    return InvalidArgumentErrorBuilder()
           << "a variable argument of an unknown type: " << text;
  }
  std::string_view value = parts.second;
  while (RE2::Consume(&value, *kAttribute)) {
  }
  size_t size = parts.first == "x86_fp80" ? kLongDouble : kSlot;
  return Argument{.type = std::string(parts.first),
                  .value = std::string(value),
                  .size = size};
}

// Step 3 of TextForCrux.
class VariableArguments {
 public:
  explicit VariableArguments(absl::flat_hash_set<std::string> defined)
      : defined_(std::move(defined)) {}

  absl::Status Rewrite(std::vector<std::string> &function) {
    buffer_ = 0;
    std::vector<std::string> lines;
    for (const std::string &line : function) {
      if (IsOurCall(line)) {
        RETURN_IF_ERROR(RewriteCall(line, lines));
      } else if (absl::StrContains(line, "@llvm.va_start.p0(")) {
        StartList(line, lines);
      } else if (!absl::StrContains(line, "@llvm.va_end")) {
        lines.push_back(line);
      }
    }
    if (absl::StrContains(lines[0], "...)")) {
      lines[0] = absl::StrReplaceAll(lines[0], {{"...)", "ptr %proof.va)"}});
    }
    if (buffer_ != 0) {
      lines.insert(
          lines.begin() + static_cast<ptrdiff_t>(FirstInstruction(lines)),
          absl::StrCat("  %proof.va.buf = alloca [", buffer_,
                       " x i8], align 16"));
    }
    function = std::move(lines);
    return absl::OkStatus();
  }

 private:
  // A call through a pointer, or of a function the module defines: one of the
  // C library keeps the ABI it was built with.
  bool IsOurCall(std::string_view line) const {
    size_t dots = line.find(kDots);
    if (dots == std::string_view::npos || !absl::StrContains(line, "call ")) {
      return false;
    }
    std::string_view callee = line.substr(dots + kDots.size());
    return !callee.starts_with('@') ||
           defined_.contains(callee.substr(0, callee.find('(')));
  }

  // The arguments after the fixed ones go to a buffer of the caller's.
  absl::Status RewriteCall(const std::string &line,
                           std::vector<std::string> &lines) {
    static const absl::NoDestructor<RE2> kTail(R"(\b(?:musttail|tail) call )");
    std::string_view view = line;
    size_t dots = view.find(kDots);
    size_t open = view.substr(0, dots).rfind(" (") + 1;
    ASSIGN_OR_RETURN(std::vector<std::string> types,
                     SplitAtCommas(view.substr(open + 1, dots - open - 1)));
    size_t callee = dots + kDots.size();
    size_t list = view.find('(', callee);
    ASSIGN_OR_RETURN(size_t end, ClosingBracket(view, list));
    ASSIGN_OR_RETURN(std::vector<std::string> arguments,
                     SplitAtCommas(view.substr(list + 1, end - list - 1)));
    size_t at = 0;
    for (size_t i = types.size(); i < arguments.size(); ++i) {
      ASSIGN_OR_RETURN(Argument argument, ParseArgument(arguments[i]));
      at = (at + argument.size - 1) / argument.size * argument.size;
      Store(absl::StrCat(argument.type, " ", argument.value), "%proof.va.buf",
            at, lines);
      at += argument.size;
    }
    buffer_ = std::max({buffer_, at, kSlot});
    arguments.resize(types.size());
    arguments.emplace_back("ptr %proof.va.buf");
    std::string head(view.substr(0, open));
    RE2::Replace(&head, *kTail, "call ");
    lines.push_back(absl::StrCat(head, view.substr(callee, list - callee), "(",
                                 absl::StrJoin(arguments, ", "),
                                 view.substr(end)));
    return absl::OkStatus();
  }

  // The va_list of x86-64: no register is left, all is in the overflow area.
  void StartList(std::string_view line, std::vector<std::string> &lines) {
    constexpr std::array<std::pair<size_t, std::string_view>, 4> kFields = {
        {{0, "i32 48"},
         {4, "i32 176"},
         {8, "ptr %proof.va"},
         {16, "ptr null"}}};
    size_t from = line.rfind('%', line.rfind(')'));
    std::string_view list = line.substr(from, line.find(')', from) - from);
    for (auto [offset, value] : kFields) Store(value, list, offset, lines);
  }

  void Store(std::string_view value, std::string_view base, size_t offset,
             std::vector<std::string> &lines) {
    std::string at = absl::StrCat("%proof.at", next_++);
    lines.push_back(absl::StrCat("  ", at, " = getelementptr i8, ptr ", base,
                                 ", i64 ", offset));
    lines.push_back(absl::StrCat("  store ", value, ", ptr ", at, ", align 4"));
  }

  absl::flat_hash_set<std::string> defined_;
  size_t buffer_ = 0;
  size_t next_ = 0;
};

// How often each local name is in `function`.
absl::flat_hash_map<std::string, int> CountNames(
    const std::vector<std::string> &function) {
  static const absl::NoDestructor<RE2> kName(R"((%[\w.]+))");
  absl::flat_hash_map<std::string, int> count;
  for (std::string_view rest : function) {
    std::string_view name;
    while (RE2::FindAndConsume(&rest, *kName, &name)) ++count[name];
  }
  return count;
}

// Step 4 of TextForCrux.
void DropPrefetches(std::vector<std::string> &function) {
  static const absl::NoDestructor<RE2> kAddress(
      R"(  (%[\w.]+) = getelementptr .*)");
  size_t dropped = std::erase_if(function, [](std::string_view line) {
    return absl::StrContains(line, "call void @llvm.prefetch.p0(");
  });
  while (dropped != 0) {
    dropped = 0;
    absl::flat_hash_map<std::string, int> count = CountNames(function);
    for (std::string &line : function) {
      std::string name;
      if (!RE2::FullMatch(line, *kAddress, &name) || count[name] != 1) continue;
      // The number of an unnamed value cannot be left out.
      line = absl::StrCat("  ", name, " = add i64 0, 0");
      ++dropped;
    }
  }
}

// Step 5 of TextForCrux for one line, `addresses` being the names of numbers so
// far that are of an address, with that. SQLite compares both.
std::string WithOrderAsked(
    std::string line,
    const absl::flat_hash_map<std::string, std::string> &addresses) {
  static const absl::NoDestructor<RE2> kOrder(
      R"(  (%[\w.]+) = icmp (uge|ugt|ule|ult) (ptr|i64) (%[\w.]+), (%[\w.]+)(, !.*)?)");
  std::string result;
  std::string order;
  std::string type;
  std::string left;
  std::string right;
  std::string rest;
  if (!RE2::FullMatch(line, *kOrder, &result, &order, &type, &left, &right,
                      &rest)) {
    return line;
  }
  if (type == "i64") {
    auto of_left = addresses.find(left);
    auto of_right = addresses.find(right);
    if (of_left == addresses.end() || of_right == addresses.end()) return line;
    left = of_left->second;
    right = of_right->second;
  }
  if (order.starts_with("ul")) std::swap(left, right);
  return absl::StrCat("  ", result, " = call i1 @proof_address_",
                      order.ends_with('e') ? "from" : "above", "(ptr ", left,
                      ", ptr ", right, ")", rest);
}

void OrderAddresses(std::vector<std::string> &function) {
  static const absl::NoDestructor<RE2> kNumber(
      R"(  (%[\w.]+) = ptrtoint ptr (%[\w.]+) to i64(?:, !.*)?)");
  if (absl::StrContains(function[0], "@proof_address_")) return;
  absl::flat_hash_map<std::string, std::string> addresses;
  for (std::string &line : function) {
    std::string number;
    std::string address;
    if (RE2::FullMatch(line, *kNumber, &number, &address)) {
      addresses[number] = address;
    }
    line = WithOrderAsked(std::move(line), addresses);
  }
}

// Step 6 of TextForCrux.
void AskForCopies(std::vector<std::string> &function) {
  static const absl::NoDestructor<RE2> kCopy(
      R"(@llvm\.mem(cpy|move)\.p0\.p0\.i64(\(.*, i64 %[\w.]+, i1 false\)))");
  for (std::string &line : function) {
    RE2::Replace(&line, *kCopy, R"(@proof_mem\1\2)");
  }
}

}  // namespace

absl::StatusOr<size_t> ClosingBracket(std::string_view text, size_t open) {
  Marks marks(text, open);
  int depth = 0;
  for (size_t at = marks.Next(); at != std::string_view::npos;
       at = marks.Next()) {
    depth += DepthOf(text[at]);
    if (depth == 0) return at;
  }
  return InvalidArgumentErrorBuilder() << "an open bracket: " << text;
}

absl::StatusOr<std::vector<std::string>> SplitAtCommas(std::string_view list) {
  std::vector<std::string> parts;
  Marks marks(list, 0);
  size_t begin = 0;
  int depth = 0;
  for (size_t at = marks.Next(); at != std::string_view::npos;
       at = marks.Next()) {
    depth += DepthOf(list[at]);
    if (list[at] != ',' || depth != 0) continue;
    parts.emplace_back(
        absl::StripAsciiWhitespace(list.substr(begin, at - begin)));
    begin = at + 1;
  }
  if (depth != 0) {
    return InvalidArgumentErrorBuilder() << "an open bracket: " << list;
  }
  // None after the comma before `...`, or in an empty list.
  std::string_view last = absl::StripAsciiWhitespace(list.substr(begin));
  if (!last.empty()) parts.emplace_back(last);
  return parts;
}

absl::StatusOr<std::string> RewriteFunctions(
    std::string_view text,
    absl::FunctionRef<absl::Status(std::vector<std::string> &)> rewrite) {
  std::string out;
  std::vector<std::string> function;
  for (std::string_view line :
       absl::StrSplit(absl::StripSuffix(text, "\n"), '\n')) {
    if (function.empty() && !line.starts_with("define ")) {
      absl::StrAppend(&out, line, "\n");
      continue;
    }
    function.emplace_back(line);
    if (line != "}") continue;
    RETURN_IF_ERROR(rewrite(function));
    absl::StrAppend(&out, absl::StrJoin(function, "\n"), "\n");
    function.clear();
  }
  if (!function.empty()) {
    return InvalidArgumentErrorBuilder() << "no end of " << function[0];
  }
  return out;
}

std::string_view FunctionName(std::string_view line) {
  static const absl::NoDestructor<RE2> kName(R"re((@"[^"]*"|@[\w.$\-]+)\()re");
  std::string_view name;
  RE2::PartialMatch(line, *kName, &name);
  return name;
}

absl::StatusOr<std::string> TextForCrux(std::string_view module) {
  std::string known;
  absl::flat_hash_set<std::string> defined;
  for (std::string_view line :
       absl::StrSplit(absl::StripSuffix(module, "\n"), '\n')) {
    if (line.starts_with("define ")) defined.emplace(FunctionName(line));
    absl::StrAppend(&known, WithKnownValues(line), "\n");
  }
  VariableArguments variable(std::move(defined));
  return RewriteFunctions(
      known, [&](std::vector<std::string> &function) -> absl::Status {
        RETURN_IF_ERROR(variable.Rewrite(function));
        DropPrefetches(function);
        OrderAddresses(function);
        AskForCopies(function);
        return absl::OkStatus();
      });
}

}  // namespace dcfs
