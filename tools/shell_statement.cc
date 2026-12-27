// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/shell_statement.h"

#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// What of `text` is in no quotes, and any backtick outside single ones. A
// `$( )` inside quotes is outside them again.
std::string Unquoted(std::string_view text) {
  static const absl::NoDestructor<RE2> kEscaped(R"(\\.)");
  static const absl::NoDestructor<RE2> kSingleQuoted("'[^']*'");
  std::string unquoted;
  // The open `"` and `$(`, the innermost last.
  std::string open;
  while (!text.empty()) {
    bool quoted = open.ends_with('"');
    if (RE2::Consume(&text, *kEscaped)) continue;
    if (absl::ConsumePrefix(&text, "$(")) {
      open.push_back('(');
    } else if (text.front() == (quoted ? '"' : ')') && !open.empty()) {
      open.pop_back();
      text.remove_prefix(1);
    } else if (absl::ConsumePrefix(&text, "\"")) {
      open.push_back('"');
    } else if (quoted && text.front() != '`') {
      text.remove_prefix(1);
    } else if (quoted || !RE2::Consume(&text, *kSingleQuoted)) {
      unquoted.push_back(text.front());
      text.remove_prefix(1);
    }
  }
  return unquoted;
}

}  // namespace

bool IsOneShellStatement(std::string_view shell) {
  // The `&` of `>&2` and `2>&1` names a descriptor.
  static const absl::NoDestructor<RE2> kOperator(R"([;|`\n]|(?:^|[^>])&)");
  std::string text = absl::StrReplaceAll(shell, {{"\\\n", " "}});
  return !RE2::PartialMatch(Unquoted(absl::StripAsciiWhitespace(text)),
                            *kOperator);
}

}  // namespace dcfs
