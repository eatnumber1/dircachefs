// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/shell_text.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

bool IsComment(std::string_view line) {
  return absl::StripLeadingAsciiWhitespace(line).starts_with('#');
}

// `n=$(count) || n=0`: the same name on both sides. `[ -e f ] || ok=0` is a
// verdict and no default.
bool AssignsDefaultAfterFailure(std::string_view line) {
  static const absl::NoDestructor<RE2> kAssignment(R"(\b(\w+)=\$\()");
  static const absl::NoDestructor<RE2> kFallback(R"(\)[ \t]*\|\|[ \t]*(\w+)=)");
  std::string_view rest = line;
  std::string_view name;
  while (RE2::FindAndConsume(&rest, *kAssignment, &name)) {
    std::string_view after = rest;
    std::string_view fallback;
    while (RE2::FindAndConsume(&after, *kFallback, &fallback)) {
      if (fallback == name) return true;
    }
  }
  return false;
}

bool HasAbsentDefault(std::string_view line) {
  static const absl::NoDestructor<RE2> kDefault(
      R"re(\|\|[ \t]*echo(?:[ \t]+(?:0|"0?"|'0?'))?[ \t]*(?:$|[;)`}&|]))re"
      R"re(|:[-=]0\})re"
      R"re(|\bprintf?\b.*\+ ?0(?:[^\w.]|$))re");
  return RE2::PartialMatch(line, *kDefault) || AssignsDefaultAfterFailure(line);
}

// The text of one quoted string, without what the shell reads as text in it. A
// command substitution still runs between double quotes, so `$(` and a backtick
// stay there.
std::string WithoutQuotedSeparators(std::string_view segment, char quote) {
  std::string kept;
  for (size_t i = 0; i < segment.size(); ++i) {
    if (quote == '\'') {
      if (!absl::StrContains(";|&`()$", segment[i])) kept += segment[i];
    } else if (segment.substr(i).starts_with("$(")) {
      kept += "$(";
      ++i;
    } else if (!absl::StrContains(";|&()", segment[i])) {
      kept += segment[i];
    }
  }
  return kept;
}

// The quoted text that `rest` starts with, after the quote that opens it, and
// takes it and the quote that closes it from `rest`.
struct QuotedText {
  std::string text;
  bool closed = false;
};

QuotedText TakeQuoted(std::string_view &rest, char quote) {
  QuotedText quoted;
  size_t i = 0;
  while (i < rest.size() && rest[i] != quote) {
    if (quote == '"' && rest[i] == '\\' && i + 1 < rest.size()) ++i;
    quoted.text += rest[i++];
  }
  quoted.closed = i < rest.size();
  rest.remove_prefix(quoted.closed ? i + 1 : i);
  return quoted;
}

// `line` without its quotes and without the separators that are quoted or
// escaped, so that each separator left starts another command. An unterminated
// quote leaves the rest as it is.
std::string UnquotedLine(std::string_view line) {
  std::string out;
  while (!line.empty()) {
    char c = line.front();
    line.remove_prefix(1);
    if (c == '\\' && !line.empty()) {
      line.remove_prefix(1);
    } else if (c == '\'' || c == '"') {
      QuotedText quoted = TakeQuoted(line, c);
      absl::StrAppend(&out, quoted.closed
                                ? WithoutQuotedSeparators(quoted.text, c)
                                : quoted.text);
    } else {
      out += c;
    }
  }
  return out;
}

// Whether the newline after `line` is escaped, so that its command goes on.
bool ContinuesOnNextLine(std::string_view line) {
  size_t end = line.find_last_not_of('\\');
  size_t backslashes =
      end == std::string_view::npos ? line.size() : line.size() - end - 1;
  return backslashes % 2 == 1;
}

// The last command line of `text`, with the lines it is continued on joined to
// it. A comment ends a continued line.
std::string LastCommandLine(std::string_view text) {
  std::string last;
  std::string pending;
  bool continuing = false;
  for (std::string_view raw : TextLines(text)) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    bool comment = line.starts_with('#');
    if (!continuing && (line.empty() || comment)) continue;
    if (!comment) absl::StrAppend(&pending, line);
    continuing = !comment && ContinuesOnNextLine(raw);
    if (continuing) {
      pending.pop_back();
      continue;
    }
    if (!pending.empty()) last = pending;
    pending.clear();
  }
  return continuing ? pending : last;
}

// Splits a line into its simple commands.
class CommandSplitter {
 public:
  std::vector<std::vector<std::string>> Split(std::string_view line) && {
    while (!line.empty() && !(line.starts_with('#') && word_.empty())) {
      line.remove_prefix(Take(line));
    }
    EndCommand();
    return std::move(commands_);
  }

 private:
  static constexpr char kNone = '\0';

  // A command substitution: what closes it, and the quote it stands in.
  struct Substitution {
    char closer = kNone;
    char quote = kNone;
  };

  // Reads the start of `rest`, and returns how much of it was read.
  size_t Take(std::string_view rest) {
    char c = rest.front();
    char closer = substitutions_.empty() ? kNone : substitutions_.back().closer;
    if (c == '\\' && quote_ != '\'') {
      std::string_view escaped = rest.substr(0, 2);
      word_ += escaped;
      return escaped.size();
    }
    bool is_dollar = rest.starts_with("$(");
    if (quote_ != '\'' && (is_dollar || (c == '`' && closer != '`'))) {
      EndCommand();
      substitutions_.push_back(
          {.closer = is_dollar ? ')' : '`', .quote = quote_});
      quote_ = kNone;
      return is_dollar ? 2 : 1;
    }
    if (quote_ == kNone && c == closer) {
      EndCommand();
      quote_ = substitutions_.back().quote;
      substitutions_.pop_back();
    } else {
      TakeCharacter(c);
    }
    return 1;
  }

  void TakeCharacter(char c) {
    if (quote_ != kNone) {
      word_ += c;
      if (c == quote_) quote_ = kNone;
    } else if (absl::StrContains(";&|()", c)) {
      EndCommand();
    } else if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      EndWord();
    } else {
      word_ += c;
      if (c == '\'' || c == '"') quote_ = c;
    }
  }

  void EndWord() {
    if (!word_.empty()) words_.push_back(std::exchange(word_, ""));
  }

  void EndCommand() {
    EndWord();
    if (!words_.empty()) commands_.push_back(std::exchange(words_, {}));
  }

  std::vector<std::vector<std::string>> commands_;
  std::vector<std::string> words_;  // of the command that is being read
  std::string word_;
  char quote_ = kNone;
  std::vector<Substitution> substitutions_;  // the innermost last
};

}  // namespace

std::vector<std::vector<std::string>> SimpleCommands(std::string_view line) {
  return CommandSplitter().Split(line);
}

bool IsShellShebang(std::string_view line) {
  static const absl::NoDestructor<RE2> kShell(
      R"(\b(?:busybox[ \t]+sh|zsh|ksh|dash|ash|bash|sh)\b)");
  return line.starts_with("#!") && RE2::PartialMatch(line, *kShell);
}

int CountShebangLiterals(std::string_view text) {
  static const absl::NoDestructor<RE2> kShebang(
      R"(#![ \t]*(?:(?:/[\w.+-]+)*/env[ \t]+)"
      R"((?:[^ \t"'\\\n]+[ \t]+)*?(?:(?:/[\w.+-]+)*/)?|(?:/[\w.+-]*)*/)?)"
      R"((?:busybox[ \t]+a?sh|zsh|ksh|dash|ash|bash|sh)\b)");
  int count = 0;
  while (RE2::FindAndConsume(&text, *kShebang)) {
    // `/bin/sh-x` is another program.
    if (!text.starts_with('-')) ++count;
  }
  return count;
}

int CountShellCodeLines(std::string_view text) {
  return static_cast<int>(
      absl::c_count_if(TextLines(text), [](std::string_view line) {
        return !absl::StripAsciiWhitespace(line).empty() && !IsComment(line);
      }));
}

int CountSleeps(std::string_view text) {
  static const absl::NoDestructor<RE2> kSleep(
      R"((?:^|[\s;&|(`])sleep\s+["$0-9])");
  return static_cast<int>(
      absl::c_count_if(TextLines(text), [](std::string_view line) {
        return !IsComment(line) &&
               RE2::PartialMatch(line.substr(0, line.find(" #")), *kSleep);
      }));
}

int CountAbsentDefaults(std::string_view text) {
  return static_cast<int>(
      absl::c_count_if(TextLines(text), [](std::string_view line) {
        return !IsComment(line) && HasAbsentDefault(line);
      }));
}

bool SourcesLibSh(std::string_view text) {
  static const absl::NoDestructor<RE2> kSourced(
      R"re((?m)^\s*\.\s+"\$\(dirname "\$0"\)/lib\.sh")re");
  return RE2::PartialMatch(text, *kSourced);
}

bool DefinesFunction(std::string_view text) {
  static const absl::NoDestructor<RE2> kFunction(
      R"((?m)^[ \t]*(?:function[ \t]+[A-Za-z_]\w*(?:[ \t]*\(\))?\s*\{)"
      R"(|[A-Za-z_]\w*[ \t]*\(\)\s*\{))");
  return RE2::PartialMatch(text, *kFunction);
}

bool EndsByRunningOneBinary(std::string_view text) {
  // The target of a redirection ends at the next separator. The `&` of `2>&1`
  // is none.
  static const absl::NoDestructor<RE2> kRedirection(R"(\d*[<>]&?[^\s;&|()]*)");
  static const absl::NoDestructor<RE2> kSecondCommand(R"([;|&`()])");
  std::string line = UnquotedLine(LastCommandLine(text));
  RE2::GlobalReplace(&line, *kRedirection, " ");
  std::vector<std::string_view> words =
      absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  if (!words.empty() && words.front() == "exec") words.erase(words.begin());
  return !words.empty() && words.front().starts_with('/') &&
         !RE2::PartialMatch(line, *kSecondCommand);
}

}  // namespace dcfs
