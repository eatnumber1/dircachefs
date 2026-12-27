// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/waiting_loops.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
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
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

bool HasAttemptName(std::string_view code) {
  static const absl::NoDestructor<RE2> kIdentifier(R"(([A-Za-z_]\w*))");
  std::string_view identifier;
  while (RE2::FindAndConsume(&code, *kIdentifier, &identifier)) {
    if (IsNamedForAttempts(identifier)) return true;
  }
  return false;
}

// The loops of `loops` that sleep or count attempts, by their first lines.
std::vector<WaitingLoop> Waiting(const std::vector<WaitingLoop> &loops) {
  std::vector<WaitingLoop> waiting;
  absl::c_copy_if(loops, std::back_inserter(waiting),
                  [](const WaitingLoop &loop) {
                    return loop.sleeps || loop.counts_attempts;
                  });
  absl::c_stable_sort(waiting, [](const WaitingLoop &a, const WaitingLoop &b) {
    return a.first_line < b.first_line;
  });
  return waiting;
}

size_t AfterSpace(std::string_view code, size_t at) {
  while (at < code.size() &&
         absl::ascii_isspace(static_cast<unsigned char>(code[at]))) {
    ++at;
  }
  return at;
}

// Where the statement of C++ that starts at `start` ends: at its `;`, or at the
// `}` of its block if no `else` follows.
size_t StatementEnd(std::string_view code, size_t start) {
  int depth = 0;
  for (size_t at = start; at < code.size(); ++at) {
    char c = code[at];
    if (absl::StrContains("({[", c)) {
      ++depth;
    } else if (absl::StrContains(")}]", c)) {
      --depth;
      bool ends_a_block =
          depth == 0 && c == '}' &&
          !code.substr(AfterSpace(code, at + 1)).starts_with("else");
      if (depth < 0 || ends_a_block) return at;
    } else if (c == ';' && depth == 0) {
      return at;
    }
  }
  return code.size();
}

struct CxxLoop {
  size_t begin = 0;
  size_t body = 0;
  size_t end = 0;
  std::string_view header;  // what its parentheses hold
  bool sleeps = false;
};

// What the parentheses that start at `open` hold, or nullopt if none do.
std::optional<std::string_view> InParentheses(std::string_view code,
                                              size_t open) {
  if (!code.substr(open).starts_with('(')) return std::nullopt;
  size_t close = ClosingOffset(code, open, '(', ')').value_or(code.size());
  return code.substr(open + 1, close - open - 1);
}

size_t BodyEnd(std::string_view code, size_t body) {
  if (!code.substr(body).starts_with('{')) return StatementEnd(code, body);
  return ClosingOffset(code, body, '{', '}').value_or(code.size());
}

// The loop whose keyword `word` is at `begin`. The `while` of a do-while is no
// loop of its own, and `tail` is set to where it is.
std::optional<CxxLoop> CxxLoopAt(std::string_view code, std::string_view word,
                                 size_t begin, size_t &tail) {
  CxxLoop loop = {.begin = begin};
  size_t after = AfterSpace(code, begin + word.size());
  if (word == "do") {
    loop.body = after;
    loop.end = BodyEnd(code, loop.body);
    size_t next = AfterSpace(code, std::min(loop.end + 1, code.size()));
    constexpr std::string_view kWhile = "while";
    if (code.substr(next).starts_with(kWhile)) {
      tail = next;
      loop.header = InParentheses(code, AfterSpace(code, next + kWhile.size()))
                        .value_or("");
    }
    return loop;
  }
  std::optional<std::string_view> header = InParentheses(code, after);
  if (!header.has_value()) return std::nullopt;
  loop.header = *header;
  loop.body =
      AfterSpace(code, std::min(after + header->size() + 2, code.size()));
  loop.end = BodyEnd(code, loop.body);
  return loop;
}

std::vector<CxxLoop> CxxLoops(std::string_view code) {
  static const absl::NoDestructor<RE2> kLoop(R"(\b(for|while|do)\b)");
  std::vector<CxxLoop> loops;
  std::vector<size_t> tails;
  std::string_view rest = code;
  std::string_view word;
  while (RE2::FindAndConsume(&rest, *kLoop, &word)) {
    size_t begin = code.size() - rest.size() - word.size();
    if (absl::c_linear_search(tails, begin)) continue;
    size_t tail = code.size();
    std::optional<CxxLoop> loop = CxxLoopAt(code, word, begin, tail);
    tails.push_back(tail);
    if (loop.has_value()) loops.push_back(*loop);
  }
  return loops;
}

// Marks the innermost of `loops` around each call that sleeps.
void MarkSleeps(std::string_view code, std::vector<CxxLoop> &loops) {
  static const absl::NoDestructor<RE2> kSleep(
      R"(\b(usleep|nanosleep|clock_nanosleep|(?:\w*_)?sleep(?:_\w*)?|)"
      R"(\w*Sleep(?:[A-Z0-9_]\w*)?)\s*\()");
  std::string_view rest = code;
  while (RE2::FindAndConsume(&rest, *kSleep)) {
    size_t at = code.size() - rest.size();
    // A loop stands behind the loops that it is in.
    auto innermost =
        std::find_if(loops.rbegin(), loops.rend(), [at](const CxxLoop &loop) {
          return loop.body <= at && at <= loop.end;
        });
    if (innermost != loops.rend()) innermost->sleeps = true;
  }
}

int LineOf(std::string_view code, size_t at) {
  return static_cast<int>(absl::c_count(code.substr(0, at), '\n')) + 1;
}

// A statement of Python: its lines, joined, without the indentation.
struct PythonStatement {
  int first_line = 0;
  int last_line = 0;
  size_t indent = 0;
  std::string text;
};

// Whether `line` ends in a string of three quotes that goes on, where the line
// before it did if `in_string`.
bool EndsInString(std::string_view line, bool in_string) {
  static const absl::NoDestructor<RE2> kThreeQuotes(R"re("""|''')re");
  while (RE2::FindAndConsume(&line, *kThreeQuotes)) in_string = !in_string;
  return in_string;
}

// The statements of `code`, a compound one without its body.
std::vector<PythonStatement> PythonStatements(std::string_view code) {
  std::vector<PythonStatement> statements;
  int number = 0;
  int depth = 0;
  bool goes_on = false;
  bool in_string = false;
  for (std::string_view line : TextLines(code)) {
    ++number;
    std::string_view text = absl::StripAsciiWhitespace(line);
    if (text.empty()) continue;
    if (!goes_on) {
      statements.push_back(
          {.first_line = number, .indent = line.find_first_not_of(" \t")});
    }
    absl::StrAppend(&statements.back().text, text, " ");
    statements.back().last_line = number;
    for (char c : text) {
      if (absl::StrContains("([{", c)) ++depth;
      if (absl::StrContains(")]}", c)) --depth;
    }
    in_string = EndsInString(text, in_string);
    goes_on = depth > 0 || in_string || text.ends_with('\\');
  }
  return statements;
}

// `statement` up to the colon that ends its header, which no bracket holds.
std::string_view PythonHeader(std::string_view statement) {
  int depth = 0;
  for (size_t at = 0; at < statement.size(); ++at) {
    char c = statement[at];
    if (absl::StrContains("([{", c)) ++depth;
    if (absl::StrContains(")]}", c)) --depth;
    if (c == ':' && depth == 0) return statement.substr(0, at);
  }
  return statement;
}

// Whether the `for` or the `while` that `statement` starts with counts
// attempts. A `for` does so over a range() or a count().
bool PythonCountsAttempts(std::string_view statement) {
  static const absl::NoDestructor<RE2> kFor(
      R"(^(?:async\s+)?for\b(.*?)\bin\s+(?:[\w.]+\.)?(?:range|count)\s*)"
      R"((\(.*\))\s*$)");
  static const absl::NoDestructor<RE2> kWhile(R"(^while\b(.*))");
  static const absl::NoDestructor<RE2> kComparison(
      R"([<>]|[=!]=|\b(?:in|is)\b)");
  std::string_view header = PythonHeader(statement);
  std::string_view target;
  std::string_view counted;
  if (RE2::PartialMatch(header, *kFor, &target, &counted)) {
    return HasAttemptName(target) || HasAttemptName(counted);
  }
  return RE2::PartialMatch(header, *kWhile, &counted) &&
         RE2::PartialMatch(counted, *kComparison) && HasAttemptName(counted);
}

// Reads the loops of Python by the indentation of its statements.
class PythonLoops {
 public:
  std::vector<WaitingLoop> Read(std::string_view code) && {
    for (const PythonStatement &statement : PythonStatements(code)) {
      Add(statement);
    }
    CloseTo(0);
    return Waiting(loops_);
  }

 private:
  // A loop, or a function or a class, whose calls are not those of the loop it
  // is in.
  struct Block {
    size_t indent = 0;
    bool is_loop = false;
    WaitingLoop loop;
  };

  void Add(const PythonStatement &statement) {
    static const absl::NoDestructor<RE2> kElse(R"(^else\s*:)");
    static const absl::NoDestructor<RE2> kLoop(
        R"(^(?:(?:async\s+)?for|while)\b)");
    static const absl::NoDestructor<RE2> kScope(
        R"(^(?:(?:async\s+)?def|class)\b)");
    static const absl::NoDestructor<RE2> kSleep(R"(\bsleep\s*\()");
    size_t open = blocks_.size();
    while (open > 0 && statement.indent <= blocks_[open - 1].indent) --open;
    bool is_else = RE2::PartialMatch(statement.text, *kElse);
    if (is_else && open < blocks_.size() && blocks_[open].is_loop &&
        blocks_[open].indent == statement.indent) {
      ++open;
    }
    CloseTo(open);
    bool is_loop = RE2::PartialMatch(statement.text, *kLoop);
    if (is_loop || RE2::PartialMatch(statement.text, *kScope)) {
      bool counts = is_loop && PythonCountsAttempts(statement.text);
      blocks_.push_back({.indent = statement.indent,
                         .is_loop = is_loop,
                         .loop = {.first_line = statement.first_line,
                                  .counts_attempts = counts}});
    }
    if (blocks_.empty()) return;
    WaitingLoop &loop = blocks_.back().loop;
    loop.last_line = statement.last_line;
    if (RE2::PartialMatch(statement.text, *kSleep)) loop.sleeps = true;
  }

  // Ends the blocks behind the first `open`.
  void CloseTo(size_t open) {
    while (blocks_.size() > open) {
      Block block = blocks_.back();
      blocks_.pop_back();
      if (block.is_loop) loops_.push_back(block.loop);
      if (!blocks_.empty()) {
        blocks_.back().loop.last_line = block.loop.last_line;
      }
    }
  }

  std::vector<Block> blocks_;  // the innermost last
  std::vector<WaitingLoop> loops_;
};

// Reads the loops of shell by the words that start a command.
class ShellLoops {
 public:
  std::vector<WaitingLoop> Read(std::string_view code,
                                std::string_view text) && {
    std::vector<std::string_view> lines = TextLines(code);
    std::vector<std::string_view> texts = TextLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
      ReadLine(lines[i], texts[i], static_cast<int>(i) + 1);
    }
    return Waiting(loops_);
  }

 private:
  struct Loop {
    bool is_for = false;
    bool in_body = false;
    std::string header;
    WaitingLoop loop;
  };

  // Whether a command starts behind `before`, the start of a line.
  static bool StartsACommand(std::string_view before) {
    static const absl::NoDestructor<RE2> kStart(
        R"((?:^|[;&|({`]|(?:^|\s)(?:then|else|elif|do|!))\s*$)");
    return RE2::PartialMatch(before, *kStart);
  }

  void ReadLine(std::string_view code, std::string_view text, int number) {
    static const absl::NoDestructor<RE2> kWord(
        R"(\b(while|until|for|select|done|do|sleep)\b)");
    static const absl::NoDestructor<RE2> kEnd(R"re(^(?:[\s"';&|)}`]|$))re");
    std::string_view rest = code;
    std::string_view word;
    size_t read = 0;
    while (RE2::FindAndConsume(&rest, *kWord, &word)) {
      size_t end = code.size() - rest.size();
      size_t begin = end - word.size();
      if (!StartsACommand(code.substr(0, begin)) ||
          !RE2::PartialMatch(rest, *kEnd)) {
        continue;
      }
      AddToHeader(text.substr(read, begin - read));
      read = end;
      ReadWord(word, number);
    }
    AddToHeader(text.substr(read));
  }

  void AddToHeader(std::string_view text) {
    if (open_.empty() || open_.back().in_body) return;
    absl::StrAppend(&open_.back().header, text, " ");
  }

  void ReadWord(std::string_view word, int number) {
    if (word == "sleep" || word == "do" || word == "done") {
      if (open_.empty()) return;
      if (word == "sleep") open_.back().loop.sleeps = true;
      if (word == "do") open_.back().in_body = true;
      if (word == "done") Close(number);
      return;
    }
    open_.push_back({.is_for = word == "for", .loop = {.first_line = number}});
  }

  void Close(int number) {
    static const absl::NoDestructor<RE2> kVariable(R"(^\s*([A-Za-z_]\w*))");
    static const absl::NoDestructor<RE2> kComparison(
        R"(-(?:lt|le|gt|ge|eq|ne)|[<>]|[=!]=)");
    Loop loop = std::move(open_.back());
    open_.pop_back();
    loop.loop.last_line = number;
    std::string_view variable;
    if (loop.is_for) {
      loop.loop.counts_attempts =
          RE2::PartialMatch(loop.header, *kVariable, &variable) &&
          IsNamedForAttempts(variable);
    } else {
      loop.loop.counts_attempts =
          RE2::PartialMatch(loop.header, *kComparison) &&
          HasAttemptName(loop.header);
    }
    loops_.push_back(loop.loop);
  }

  std::vector<Loop> open_;  // the innermost last
  std::vector<WaitingLoop> loops_;
};

}  // namespace

bool IsNamedForAttempts(std::string_view identifier) {
  // `kMaxTries` is k, Max and Tries, and `HTTPRetries` is HTTP and Retries. A
  // digit stays with its word.
  static const absl::NoDestructor<RE2> kLastCapital(R"(([A-Z])([A-Z][a-z]))");
  static const absl::NoDestructor<RE2> kWord(R"(([A-Z]?[a-z0-9]+|[A-Z]+))");
  static const absl::NoDestructor<RE2> kAttempt(
      R"((?i)^(?:attempts?|retry|retries|tries)$)");
  std::string words(identifier);
  RE2::GlobalReplace(&words, *kLastCapital, R"(\1_\2)");
  std::string_view rest = words;
  std::string_view word;
  while (RE2::FindAndConsume(&rest, *kWord, &word)) {
    if (RE2::FullMatch(word, *kAttempt)) return true;
  }
  return false;
}

std::vector<WaitingLoop> CxxWaitingLoops(std::string_view code) {
  static const absl::NoDestructor<RE2> kCounting(R"([<>]|[=!]=|\+\+|--)");
  std::vector<CxxLoop> loops = CxxLoops(code);
  MarkSleeps(code, loops);
  std::vector<WaitingLoop> waiting;
  waiting.reserve(loops.size());
  for (const CxxLoop &loop : loops) {
    waiting.push_back(
        {.first_line = LineOf(code, loop.begin),
         .last_line = LineOf(code, loop.end),
         .sleeps = loop.sleeps,
         .counts_attempts = RE2::PartialMatch(loop.header, *kCounting) &&
                            HasAttemptName(loop.header)});
  }
  return Waiting(waiting);
}

std::vector<WaitingLoop> PythonWaitingLoops(std::string_view code) {
  return PythonLoops().Read(code);
}

std::vector<WaitingLoop> ShellWaitingLoops(std::string_view code,
                                           std::string_view text) {
  return ShellLoops().Read(code, text);
}

}  // namespace dcfs
