// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/licence_use/notice.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

std::string_view TakeUntil(std::string_view end, std::string_view &text) {
  size_t at = text.find(end);
  std::string_view taken = text.substr(0, at);
  text.remove_prefix(at == std::string_view::npos ? text.size()
                                                  : at + end.size());
  return taken;
}

// The comments at the top of `text`, one after another.
std::string CommentsAtTop(std::string_view text) {
  std::string comments;
  for (text = absl::StripLeadingAsciiWhitespace(text); !text.empty();
       text = absl::StripLeadingAsciiWhitespace(text)) {
    if (absl::ConsumePrefix(&text, "//")) {
      absl::StrAppend(&comments, TakeUntil("\n", text), "\n");
    } else if (absl::ConsumePrefix(&text, "/*")) {
      absl::StrAppend(&comments, TakeUntil("*/", text), "\n");
    } else if (absl::StartsWith(text, "#")) {
      std::vector<std::string_view> words =
          absl::StrSplit(text.substr(1, text.find('\n')),
                         absl::ByAnyChar(" \t\r\n"), absl::SkipEmpty());
      bool is_guard =
          !words.empty() &&
          (words[0] == "ifndef" || words[0] == "pragma" ||
           (words[0] == "define" &&
            (words.size() <= 2 || absl::StartsWith(words[2], "/"))));
      if (!is_guard) return comments;
      TakeUntil("\n", text);
    } else {
      return comments;
    }
  }
  return comments;
}

Notice OfWords(std::string_view words) {
  if (absl::StrContainsIgnoreCase(words, "part of the GNU C Library") ||
      absl::StrContainsIgnoreCase(words, "GNU C Library is free software")) {
    return Notice::kGlibc;
  }
  if (absl::StrContains(words, "LGPL") ||
      absl::StrContainsIgnoreCase(words, "Lesser General Public") ||
      absl::StrContainsIgnoreCase(words, "Library General Public")) {
    return Notice::kLgpl;
  }
  if (absl::StrContains(words, "GPL") ||
      absl::StrContainsIgnoreCase(words, "General Public License")) {
    return Notice::kGpl;
  }
  return Notice::kOther;
}

// An expression with alternatives gives the freest one: `OR` in SPDX is the
// user's choice. One with `AND` binds by each of its parts.
Notice OfSpdx(std::string_view expression) {
  std::string plain = absl::StrReplaceAll(expression, {{"(", " "}, {")", " "}});
  Notice freest = Notice::kGpl;
  for (std::string_view choice : absl::StrSplit(plain, " OR ")) {
    Notice strictest = Notice::kOther;
    for (std::string_view part : absl::StrSplit(choice, " AND ")) {
      if (absl::StrContains(part, "WITH Linux-syscall-note")) continue;
      strictest = std::max(strictest, OfWords(part));
    }
    freest = std::min(freest, strictest);
  }
  return freest;
}

}  // namespace

Notice NoticeAtTop(std::string_view text) {
  std::string comments = CommentsAtTop(text);
  std::string_view rest = comments;
  size_t tag = rest.find("SPDX-License-Identifier:");
  if (tag != std::string_view::npos) {
    rest.remove_prefix(tag);
    absl::ConsumePrefix(&rest, "SPDX-License-Identifier:");
    return OfSpdx(rest.substr(0, rest.find('\n')));
  }
  // A phrase may go over the end of a line, and past the `*` of the next.
  std::vector<std::string_view> words =
      absl::StrSplit(rest, absl::ByAnyChar(" \t\r\n*"), absl::SkipEmpty());
  return OfWords(absl::StrJoin(words, " "));
}

}  // namespace dcfs
