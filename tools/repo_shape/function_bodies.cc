// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/function_bodies.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/repo_shape/code_search.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

// Whether a parenthesis after `word` opens something else than the parameters
// of a function of that name.
bool IsKeyword(std::string_view word) {
  static constexpr std::array<std::string_view, 12> kWords = {
      "requires", "decltype", "alignas", "noexcept", "sizeof", "__attribute__",
      "if",       "for",      "while",   "switch",   "catch",  "return"};
  return absl::c_contains(kWords, word);
}

// The name of the function whose body follows `header`, or empty.
std::string FunctionNamedIn(std::string_view header) {
  static const absl::NoDestructor<RE2> kNamespace(
      R"(\b(?:namespace|extern)\b[^()]*$)");
  static const absl::NoDestructor<RE2> kName(R"((~?[A-Za-z_][\w:~]*)\s*\()");
  if (RE2::PartialMatch(header, *kNamespace)) return "";
  for (const CodeMatch &match : MatchesOf(header, *kName)) {
    if (!IsKeyword(match.name)) return std::string(match.name);
  }
  return "";
}

// The name of the class whose body follows `header`, or empty.
std::string ClassNamedIn(std::string_view header) {
  static const absl::NoDestructor<RE2> kClass(
      R"(\b(?:class|struct|union)\s+(?:\w+\s+)*?(\w+)\s*(?:final\s*)?)"
      R"((?::[^{]*)?$)");
  std::string name;
  RE2::PartialMatch(absl::StripAsciiWhitespace(header), *kClass, &name);
  return name;
}

class BodyReader {
 public:
  explicit BodyReader(std::string_view code) : code_(WithoutDirectives(code)) {}

  std::vector<FunctionBody> Read() {
    constexpr std::string_view kStops = "{};";
    size_t at = code_.find_first_of(kStops);
    while (at != std::string::npos) {
      header_from_ = code_[at] == '{' ? Open(at) : Close(at);
      at = code_.find_first_of(kStops, header_from_);
    }
    return std::move(bodies_);
  }

 private:
  // Each returns the offset to go on from.
  size_t Close(size_t at) {
    if (code_[at] == '}' && !classes_.empty()) classes_.pop_back();
    constructor_.clear();
    return at + 1;
  }

  size_t Open(size_t at) {
    std::string_view header =
        std::string_view(code_).substr(header_from_, at - header_from_);
    std::string name =
        constructor_.empty() ? QualifiedName(header) : constructor_;
    if (name.empty()) {
      classes_.push_back(ClassNamedIn(header));
      return at + 1;
    }
    std::optional<size_t> end = ClosingOffset(code_, at, '{', '}');
    if (!end.has_value()) return code_.size();
    bodies_.push_back({.begin = at, .end = *end, .name = name});
    std::string_view rest = absl::StripLeadingAsciiWhitespace(
        std::string_view(code_).substr(*end + 1));
    bool goes_on = rest.starts_with(',') || rest.starts_with('{');
    constructor_ = goes_on ? name : "";
    return *end + 1;
  }

  std::string QualifiedName(std::string_view header) const {
    std::string name = FunctionNamedIn(header);
    if (name.empty() || absl::StrContains(name, "::")) return name;
    std::string qualified;
    for (const std::string &outer : classes_) {
      if (!outer.empty()) absl::StrAppend(&qualified, outer, "::");
    }
    return absl::StrCat(qualified, name);
  }

  std::string code_;
  size_t header_from_ = 0;
  // The class of each open brace around, or empty for one of no class.
  std::vector<std::string> classes_;
  // The constructor whose initializers go on, or empty.
  std::string constructor_;
  std::vector<FunctionBody> bodies_;
};

}  // namespace

std::vector<FunctionBody> FunctionBodies(std::string_view code) {
  return BodyReader(code).Read();
}

std::string FunctionAround(const std::vector<FunctionBody> &bodies,
                           size_t offset) {
  for (const FunctionBody &body : bodies) {
    if (body.begin < offset && offset < body.end) return body.name;
  }
  return "";
}

}  // namespace dcfs
