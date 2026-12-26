// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/function_listing.h"

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/style/cxx_text.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

enum class EventKind : uint8_t { kWithBody, kBody, kBodiless };

// One diagnostic of the listing, in the order the reader takes them.
struct Event {
  int line = 0;
  int column = 0;
  EventKind kind = EventKind::kWithBody;
  std::string printed;  // the source line clang-tidy printed

  friend auto operator<=>(const Event &, const Event &) = default;
};

std::optional<Event> EventOf(const StyleFinding &finding) {
  std::pair<std::string_view, std::string_view> split =
      absl::StrSplit(finding.message, absl::MaxSplits(':', 1));
  Event event{.line = finding.line,
              .column = finding.column,
              .kind = EventKind::kWithBody,
              .printed = std::string(split.second)};
  if (split.first == "function_body") {
    event.kind = EventKind::kBody;
  } else if (split.first == "function_bodiless") {
    event.kind = EventKind::kBodiless;
  } else if (split.first != "function_with_body") {
    return std::nullopt;
  }
  return event;
}

// `Backing::Open` for `absl::Status Backing::Open(const Path &p) {`.
std::string FunctionName(std::string_view first_line) {
  static const absl::NoDestructor<RE2> kCallee(
      R"(((?:operator\W+|~?\w+)(?:::(?:operator\W+|~?\w+))*)\s*\()");
  std::string name;
  if (RE2::PartialMatch(first_line, *kCallee, &name)) {
    return name;
  }
  return std::string(absl::StripAsciiWhitespace(first_line));
}

// The text of one file, by line and by offset.
class SourceLines {
 public:
  explicit SourceLines(std::string_view text)
      : lines_(absl::StrSplit(text, '\n')), code_(CodeText(text)) {
    size_t start = 0;
    for (std::string_view line : lines_) {
      starts_.push_back(start);
      start += line.size() + 1;
    }
  }

  int Count() const { return static_cast<int>(lines_.size()); }

  size_t Offset(int line, int column) const {
    return line <= Count() ? Start(line) + static_cast<size_t>(column) - 1
                           : code_.size();
  }

  int LineOf(size_t offset) const {
    return static_cast<int>(absl::c_upper_bound(starts_, offset) -
                            starts_.begin());
  }

  // The name of the function whose definition begins on `line`: read from the
  // source, else from the line clang-tidy printed.
  std::string Named(int line, std::string_view printed) const {
    return FunctionName(line <= Count()
                            ? lines_[static_cast<size_t>(line) - 1]
                            : printed);
  }

  // The line of the `}` that closes the `{` at `offset`, if one is there.
  std::optional<int> BodyEnd(size_t offset) const {
    if (offset >= code_.size() || code_[offset] != '{') {
      return std::nullopt;
    }
    return LineOfClosing(offset, '{', '}');
  }

  // The line of the `)` that closes the macro invocation `NAME(` at `offset`,
  // if one is there.
  std::optional<int> MacroEnd(size_t offset) const {
    static const absl::NoDestructor<RE2> kInvocation(R"([A-Za-z_]\w*\s*\()");
    if (offset >= code_.size()) {
      return std::nullopt;
    }
    std::string_view rest = std::string_view(code_).substr(offset);
    size_t before = rest.size();
    if (!RE2::Consume(&rest, *kInvocation)) {
      return std::nullopt;
    }
    return LineOfClosing(offset + (before - rest.size()) - 1, '(', ')');
  }

  // The last line of a definition with no `{` where it begins: a macro's, one
  // the compiler makes (a class's line), or a `= default;` or `= delete;`,
  // whose `;` may be a few lines on.
  int DeclarationEnd(int line, int column) const {
    constexpr int kFarthestSemicolon = 3;
    static const absl::NoDestructor<RE2> kClassHead(
        R"([ \t]*(?:template\s*<[^>\n]*>\s*)?)"
        R"((?:(?:const|static|constexpr|inline|typedef)\s+)*)"
        R"((?:class|struct|union)\b)");
    size_t offset = Offset(line, column);
    std::optional<int> macro = MacroEnd(offset);
    if (macro.has_value()) {
      return *macro;
    }
    if (line > Count()) {
      return line;
    }
    std::string_view rest = std::string_view(code_).substr(Start(line));
    if (RE2::Consume(&rest, *kClassHead)) {
      return line;
    }
    size_t semicolon = code_.find(';', offset);
    if (semicolon == std::string::npos ||
        LineOf(semicolon) > line + kFarthestSemicolon) {
      return line;
    }
    return LineOf(semicolon);
  }

 private:
  size_t Start(int line) const {
    return starts_[static_cast<size_t>(line) - 1];
  }

  std::optional<int> LineOfClosing(size_t offset, char opener,
                                   char closer) const {
    std::optional<size_t> close = ClosingOffset(code_, offset, opener, closer);
    return close.has_value() ? std::optional<int>(LineOf(*close))
                             : std::nullopt;
  }

  std::vector<std::string_view> lines_;
  std::string code_;
  std::vector<size_t> starts_;
};

// Takes the events of one file in order.
class ExtentReader {
 public:
  explicit ExtentReader(std::string_view text) : source_(text) {}

  void Take(const Event &event) {
    switch (event.kind) {
      case EventKind::kWithBody:
        Begin(event);
        break;
      case EventKind::kBody:
        TakeBody(event);
        break;
      case EventKind::kBodiless:
        begun_.push_back({.line = event.line,
                          .column = event.column,
                          .name = source_.Named(event.line, event.printed),
                          .last = source_.DeclarationEnd(event.line,
                                                         event.column),
                          .has_body = true,
                          .takes_body = false});
        break;
    }
  }

  std::vector<FunctionExtent> Extents() const {
    absl::btree_set<int> firsts;
    for (const Begun &begun : begun_) {
      firsts.insert(begun.line);
    }
    absl::btree_set<FunctionExtent> extents;
    for (const Begun &begun : begun_) {
      auto next = firsts.upper_bound(begun.line);
      int last = next == firsts.end() ? source_.Count() : *next - 1;
      extents.insert({.first = begun.line,
                      .last = std::max(begun.last.value_or(last), begun.line),
                      .name = begun.name});
    }
    return {extents.begin(), extents.end()};
  }

 private:
  struct Begun {
    int line = 0;
    int column = 0;
    std::string name;
    std::optional<int> last;
    bool has_body = false;
    bool takes_body = true;  // not `= default` or `= delete`
  };
  struct Lines {
    int first = 0;
    int last = 0;
  };

  void Begin(const Event &event) {
    Begun begun{.line = event.line,
                .column = event.column,
                .name = source_.Named(event.line, event.printed),
                .last = std::nullopt,
                .has_body = false,
                .takes_body = true};
    // A function a macro spells begins at a name in the macro's arguments,
    // after the diagnostic of its body, which is at the macro's name.
    auto body = absl::c_find_if(macro_bodies_, [&event](const Lines &lines) {
      return lines.first <= event.line && event.line <= lines.last;
    });
    if (body != macro_bodies_.end()) {
      begun.last = body->last;
      begun.has_body = true;
      macro_bodies_.erase(body);
    }
    begun_.push_back(std::move(begun));
  }

  void TakeBody(const Event &event) {
    size_t offset = source_.Offset(event.line, event.column);
    std::optional<size_t> owner = OwnerOfBody(event);
    if (!owner.has_value()) {
      std::optional<int> macro = source_.MacroEnd(offset);
      if (macro.has_value()) {
        macro_bodies_.push_back({.first = event.line, .last = *macro});
      }
      return;
    }
    Begun &begun = begun_[*owner];
    begun.has_body = true;
    std::optional<int> close = source_.BodyEnd(offset);
    int last = close.has_value()
                   ? *close
                   : source_.DeclarationEnd(begun.line, begun.column);
    begun.last = std::max(begun.last.value_or(0), last);
  }

  // The function that the body at `event` belongs to: the last one begun
  // before it that has no body yet, or has one that the same macro invocation
  // spells (clang-tidy prints one diagnostic for the functions of one
  // location: a TEST_P is two, the generated one and the test's own).
  std::optional<size_t> OwnerOfBody(const Event &event) const {
    constexpr int kFarthestOwner = 8;
    int seen = 0;
    for (size_t at = begun_.size(); at > 0 && seen < kFarthestOwner; --at) {
      const Begun &begun = begun_[at - 1];
      if (!begun.takes_body) {
        continue;
      }
      ++seen;
      if (std::pair(begun.line, begun.column) <=
              std::pair(event.line, event.column) &&
          (!begun.has_body || event.line <= InvocationEnd(begun))) {
        return at - 1;
      }
    }
    return std::nullopt;
  }

  int InvocationEnd(const Begun &begun) const {
    return source_.MacroEnd(source_.Offset(begun.line, begun.column))
        .value_or(begun.line);
  }

  SourceLines source_;
  std::vector<Begun> begun_;
  // The invocations of macros whose body came before the function's name.
  std::vector<Lines> macro_bodies_;
};

}  // namespace

FunctionListing ListFunctions(
    std::span<const StyleFinding> findings,
    const absl::btree_map<std::string, std::string> &sources) {
  absl::btree_map<std::string, absl::btree_set<Event>> events;
  for (const StyleFinding &finding : findings) {
    if (finding.rule != kFunctionRule || !sources.contains(finding.file)) {
      continue;
    }
    std::optional<Event> event = EventOf(finding);
    if (event.has_value()) {
      events[finding.file].insert(*std::move(event));
    }
  }
  FunctionListing listing;
  for (const auto &[path, of_file] : events) {
    ExtentReader reader(sources.at(path));
    for (const Event &event : of_file) {
      reader.Take(event);
    }
    listing.try_emplace(path, reader.Extents());
  }
  return listing;
}

std::string EnclosingFunction(const FunctionListing &functions,
                              std::string_view path, int line) {
  auto file = functions.find(path);
  if (file == functions.end()) {
    return std::string(kFileScope);
  }
  // The extents are in the order of their first lines, so the last one that
  // spans the line is the innermost.
  const std::vector<FunctionExtent> &extents = file->second;
  auto found = std::find_if(extents.rbegin(), extents.rend(),
                            [line](const FunctionExtent &extent) {
                              return extent.first <= line &&
                                     line <= extent.last;
                            });
  return found == extents.rend() ? std::string(kFileScope) : found->name;
}

}  // namespace dcfs
