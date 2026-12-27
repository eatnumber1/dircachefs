// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a check tool under tools/ refuses (F1618; russ, 2026-12-17: "WHAT;
// fix: FIX; see RULE"). A refusal is a Refusal: what is wrong, what the
// author changes, and the file of the tree that states the requirement. A
// converted tool's checks return std::vector<Refusal>, so a bare string
// does not compile there. Not seen: whether the fix is specific, or what
// the rule file says: that is the reviewer's. That the file exists is the
// tool's unit test's (tools/refusal_testonly.h). Starlark:
// test/qemu/refusals.bzl; Python: tools/repo_shape.py problem().
#ifndef DCFS_TOOLS_REFUSAL_H_
#define DCFS_TOOLS_REFUSAL_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"

namespace dcfs {

// Declared, never defined, and not constexpr: a Literal or a Rule that
// reaches it does not compile, which is how a bad part is refused.
void RefusalPartIsMalformed();

// Whether `head` can start a phrase: not empty, and not blank at its start.
constexpr bool IsUsableHead(std::string_view head) {
  return !head.empty() && head.front() != ' ';
}

// Whether `path` can name a file of the tree: not empty, not absolute, one
// or more `/`, no space. That the file exists is the unit test's.
constexpr bool IsPathOfTheTree(std::string_view path) {
  if (path.empty() || path.front() == '/') return false;
  bool slash = false;
  for (char c : path) {
    if (c == ' ') return false;
    if (c == '/') slash = true;
  }
  return slash;
}

// A string literal that is a usable head (IsUsableHead), checked when it is
// compiled. The constructor reads the text, so an array that is not a
// constant (a char array that is not const, a pointer) is no Literal.
class Literal {
 public:
  template <size_t kSize>
  // NOLINTNEXTLINE(google-explicit-constructor): a literal is a Literal.
  consteval Literal(const char (&text)[kSize]) : text_(text, kSize - 1) {
    static_assert(kSize > 1, "a refusal has no empty part");
    if (text[kSize - 1] != '\0' || !IsUsableHead(text_)) {
      RefusalPartIsMalformed();
    }
  }

  [[nodiscard]] std::string_view view() const { return text_; }

 private:
  std::string_view text_;
};

// Words of a refusal: a literal head, then anything StrCat joins (the
// label, the count, the subject the refusal is about).
class Phrase {
 public:
  template <typename... Rest>
  explicit Phrase(Literal head, const Rest &...rest)
      : text_(absl::StrCat(head.view(), rest...)) {}

  // "PATH: WHAT...", for a refusal that opens with the file it is about.
  template <typename... Rest>
  static Phrase About(std::string_view path, Literal what,
                      const Rest &...rest) {
    Phrase phrase(what, rest...);
    phrase.text_ = absl::StrCat(path, ": ", phrase.text_);
    return phrase;
  }

  [[nodiscard]] const std::string &text() const { return text_; }

 private:
  std::string text_;
};

// The file of the tree that states the requirement: a rule under
// docs/rules or another file that does (a BUILD comment, a tool's own
// header), as a path from the root of the tree (IsPathOfTheTree), checked
// when it is compiled.
class Rule {
 public:
  template <size_t kSize>
  explicit consteval Rule(const char (&path)[kSize]) : path_(path, kSize - 1) {
    static_assert(kSize > 1, "a refusal cites a rule");
    if (path[kSize - 1] != '\0' || !IsPathOfTheTree(path_)) {
      RefusalPartIsMalformed();
    }
  }

  [[nodiscard]] std::string_view path() const { return path_; }

 private:
  std::string_view path_;
};

// "WHAT; fix: FIX; see RULE".
class Refusal {
 public:
  Refusal(const Phrase &what, const Phrase &fix, Rule rule)
      : text_(absl::StrCat(what.text(), "; fix: ", fix.text(), "; see ",
                           rule.path())),
        rule_(rule.path()) {}

  [[nodiscard]] const std::string &text() const { return text_; }
  [[nodiscard]] std::string_view rule() const { return rule_; }

 private:
  std::string text_;
  std::string_view rule_;  // a literal's, which lives for the whole program
};

// The refusals one to a line, each ended by a newline: what a tool prints.
std::string Report(const std::vector<Refusal> &refusals);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REFUSAL_H_
