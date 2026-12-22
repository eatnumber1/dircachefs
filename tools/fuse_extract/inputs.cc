// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/inputs.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// The words of a line as a POSIX shell reads them: blanks separate, and
// single quotes, double quotes and a backslash quote.
class ShellLexer {
 public:
  explicit ShellLexer(std::string_view line) : line_(line) {}

  absl::StatusOr<std::vector<std::string>> Words() {
    for (position_ = 0; position_ < line_.size(); ++position_) {
      char c = line_[position_];
      if (quote_ != 0) {
        InQuote(c);
      } else {
        Unquoted(c);
      }
    }
    if (quote_ != 0) {
      return absl::InvalidArgumentError("a quote is not closed");
    }
    EndWord();
    return std::move(words_);
  }

 private:
  void InQuote(char c) {
    if (c == quote_) {
      quote_ = 0;
    } else if (quote_ == '"' && c == '\\' && Escapes(Next())) {
      word_ += line_[++position_];
    } else {
      word_ += c;
    }
  }

  void Unquoted(char c) {
    if (c == '\'' || c == '"') {
      quote_ = c;
      in_word_ = true;
    } else if (c == '\\' && position_ + 1 < line_.size()) {
      word_ += line_[++position_];
      in_word_ = true;
    } else if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      EndWord();
    } else {
      word_ += c;
      in_word_ = true;
    }
  }

  // The character after the current one, or NUL at the end.
  char Next() const {
    return position_ + 1 < line_.size() ? line_[position_ + 1] : '\0';
  }

  // Inside double quotes a backslash quotes these only.
  static bool Escapes(char c) { return c == '"' || c == '\\' || c == '$'; }

  void EndWord() {
    if (in_word_) {
      words_.push_back(std::move(word_));
      word_.clear();
      in_word_ = false;
    }
  }

  std::string_view line_;
  size_t position_ = 0;
  std::vector<std::string> words_;
  std::string word_;
  bool in_word_ = false;
  char quote_ = 0;
};

bool IsDroppedOption(const std::string &word) {
  return word == "-c" || absl::StartsWith(word, "-Wp,");
}

}  // namespace

std::vector<std::string> ListLines(std::string_view text) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && line.front() != '#') {
      lines.emplace_back(line);
    }
  }
  return lines;
}

absl::StatusOr<std::vector<std::string>> CompileArguments(
    std::string_view log, std::string_view source) {
  std::string suffix = absl::StrCat("/", source);
  std::vector<std::string> arguments;
  bool found = false;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    absl::StatusOr<std::vector<std::string>> words = ShellLexer(line).Words();
    // A line of make's other output may have a quote that is not closed.
    if (!words.ok() || words->size() < 2 ||
        !absl::EndsWith(words->back(), suffix) ||
        !absl::EndsWith(words->front(), "clang")) {
      continue;
    }
    if (found) {
      return absl::FailedPreconditionError(
          absl::StrCat("two compile commands of ", source, " in the log"));
    }
    found = true;
    arguments.clear();
    for (size_t i = 1; i + 1 < words->size(); ++i) {
      const std::string &word = (*words)[i];
      if (word == "-o") {
        ++i;
      } else if (!IsDroppedOption(word)) {
        arguments.push_back(word);
      }
    }
  }
  if (!found) {
    return absl::NotFoundError(
        absl::StrCat("no compile command of ", source, " in the log"));
  }
  return arguments;
}

}  // namespace dcfs
