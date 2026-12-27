// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/one_line.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {
namespace {

std::vector<std::string_view> TlaTokens(std::string_view text) {
  static const absl::NoDestructor<RE2> kToken(
      R"re(("[^"]*"|\\[A-Za-z]+|\w+|/\\|\\/|<=>|=>|<=|>=|==|<<|>>|\|->|->|\S))re");
  std::vector<std::string_view> tokens;
  std::string_view found;
  while (RE2::FindAndConsume(&text, *kToken, &found)) tokens.push_back(found);
  return tokens;
}

bool IsWord(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// C++ tokens with a space only between two words.
std::string JoinCpp(std::span<const std::string_view> tokens) {
  std::string out;
  for (std::string_view token : tokens) {
    if (!out.empty() && IsWord(out.back()) && IsWord(token.front())) {
      out.push_back(' ');
    }
    absl::StrAppend(&out, token);
  }
  return out;
}

}  // namespace

std::string OneLine(std::string_view text, size_t limit) {
  constexpr std::string_view kCut = "...";
  std::string line = OneSpaced(text);
  if (line.size() <= limit) return line;
  return absl::StrCat(line.substr(0, limit - kCut.size()), kCut);
}

std::pair<std::string, std::string> TokenDiff(MutantLanguage language,
                                              std::string_view before,
                                              std::string_view after) {
  bool tla = language == MutantLanguage::kTla;
  std::vector<std::string_view> old_tokens =
      tla ? TlaTokens(before) : CppTokens(before);
  std::vector<std::string_view> new_tokens =
      tla ? TlaTokens(after) : CppTokens(after);
  std::span<const std::string_view> a = old_tokens;
  std::span<const std::string_view> b = new_tokens;
  while (!a.empty() && !b.empty() && a.front() == b.front()) {
    a = a.subspan(1);
    b = b.subspan(1);
  }
  while (!a.empty() && !b.empty() && a.back() == b.back()) {
    a = a.first(a.size() - 1);
    b = b.first(b.size() - 1);
  }
  if (tla) return {absl::StrJoin(a, " "), absl::StrJoin(b, " ")};
  return {JoinCpp(a), JoinCpp(b)};
}

}  // namespace dcfs
