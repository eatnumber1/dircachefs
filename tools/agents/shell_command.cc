// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/shell_command.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

enum class TokenKind : uint8_t {
  kWord,
  kRedirect,  // the next word is its target
  kJoint,
  kNewline,
  kOpen,
  kOpenSubstitution,  // `<(` or `>(`
  kClose,
};

struct Token {
  TokenKind kind = TokenKind::kWord;
  Joint joint = Joint::kSequence;
  std::string word = {};
};

struct Operator {
  std::string_view text;
  TokenKind kind = TokenKind::kRedirect;
  Joint joint = Joint::kSequence;
};

constexpr std::string_view kOperatorCharacters = ";&|()<>\n";
// A longer one before those that it begins with.
constexpr auto kOperators = std::to_array<Operator>({
    {.text = "&>>"},
    {.text = "<<<"},
    {.text = "&&", .kind = TokenKind::kJoint, .joint = Joint::kAnd},
    {.text = "||", .kind = TokenKind::kJoint, .joint = Joint::kOr},
    {.text = "|&", .kind = TokenKind::kJoint, .joint = Joint::kPipe},
    {.text = ";;", .kind = TokenKind::kJoint},
    {.text = "<(", .kind = TokenKind::kOpenSubstitution},
    {.text = ">(", .kind = TokenKind::kOpenSubstitution},
    {.text = "&>"},
    {.text = "<&"},
    {.text = ">&"},
    {.text = "<>"},
    {.text = "<<"},
    {.text = ">>"},
    {.text = ">|"},
    {.text = "<"},
    {.text = ">"},
    {.text = ";", .kind = TokenKind::kJoint},
    {.text = "&", .kind = TokenKind::kJoint},
    {.text = "|", .kind = TokenKind::kJoint, .joint = Joint::kPipe},
    {.text = "(", .kind = TokenKind::kOpen},
    {.text = ")", .kind = TokenKind::kClose},
    {.text = "\n", .kind = TokenKind::kNewline},
});

struct HereDocument {
  bool strips_tabs = false;
  std::string delimiter;
};

// Splits a command into words and operators.
class Lexer {
 public:
  explicit Lexer(std::string_view text) : rest_(text) {}

  // The tokens, or nullopt if a quote or a here-document does not end.
  std::optional<std::vector<Token>> Tokens() {
    while (!rest_.empty()) {
      if (!Step()) return std::nullopt;
    }
    EndWord();
    if (!documents_.empty()) return std::nullopt;
    return std::move(tokens_);
  }

 private:
  // Reads what comes next. False if it does not end.
  bool Step() {
    char c = rest_.front();
    if (absl::StrContains(kOperatorCharacters, c)) return ReadOperator();
    if (c == '#' && !word_.has_value()) {
      rest_.remove_prefix(std::min(rest_.find('\n'), rest_.size()));
      return true;
    }
    rest_.remove_prefix(1);
    if (c == '\\') return ReadEscaped();
    if (c == '\'' || c == '"') return ReadQuoted(c);
    if (c == ' ' || c == '\t' || c == '\r') {
      EndWord();
    } else {
      Append(c);
    }
    return true;
  }

  // Reads what follows a backslash outside of quotes.
  bool ReadEscaped() {
    if (rest_.empty()) return false;
    is_plain_ = false;
    // A backslash at the end of a line joins it to the next.
    if (!absl::ConsumePrefix(&rest_, "\n")) TakeCharacter();
    return true;
  }

  // Reads the rest of a string in the quote `quote`.
  bool ReadQuoted(char quote) {
    is_plain_ = false;
    if (!word_.has_value()) word_.emplace();
    while (!rest_.empty() && rest_.front() != quote) {
      bool escapes = quote == '"' &&
                     (rest_.starts_with("\\\"") || rest_.starts_with("\\\\"));
      if (escapes) rest_.remove_prefix(1);
      TakeCharacter();
    }
    if (rest_.empty()) return false;
    rest_.remove_prefix(1);
    return true;
  }

  bool ReadOperator() {
    // The number before a redirection is a file descriptor and no word.
    bool redirects = rest_.front() == '<' || rest_.front() == '>';
    if (redirects && is_plain_ && word_.has_value() &&
        word_->find_first_not_of("0123456789") == std::string::npos) {
      word_.reset();
    }
    EndWord();
    if (redirects && ReadHereDocument()) return true;
    const Operator &found = *std::ranges::find_if(
        kOperators,
        [&](const Operator &known) { return rest_.starts_with(known.text); });
    rest_.remove_prefix(found.text.size());
    tokens_.push_back({.kind = found.kind, .joint = found.joint});
    return found.text != "\n" || SkipDocuments();
  }

  // Reads the `<<` of a here-document and its delimiter, if they are next.
  bool ReadHereDocument() {
    static const absl::NoDestructor<RE2> kStart(
        R"re(<<(-?)[ \t]*((?:'[^']*'|"[^"]*"|\\.|[^\s;&|()<>'"\\])+))re");
    std::string_view dash;
    std::string_view delimiter;
    if (rest_.starts_with("<<<") ||
        !RE2::Consume(&rest_, *kStart, &dash, &delimiter)) {
      return false;
    }
    documents_.push_back({.strips_tabs = !dash.empty(),
                          .delimiter = absl::StrReplaceAll(
                              delimiter, {{"'", ""}, {"\"", ""}, {"\\", ""}})});
    return true;
  }

  // Skips the bodies of the here-documents of the line that has just ended.
  bool SkipDocuments() {
    for (const HereDocument &document : documents_) {
      std::string_view line;
      do {
        if (rest_.empty()) return false;
        line = rest_.substr(0, rest_.find('\n'));
        rest_.remove_prefix(std::min(line.size() + 1, rest_.size()));
        while (document.strips_tabs && absl::ConsumePrefix(&line, "\t")) {
        }
      } while (line != document.delimiter);
    }
    documents_.clear();
    return true;
  }

  void Append(char c) {
    if (!word_.has_value()) word_.emplace();
    word_->push_back(c);
  }

  void TakeCharacter() {
    Append(rest_.front());
    rest_.remove_prefix(1);
  }

  void EndWord() {
    if (word_.has_value()) tokens_.push_back({.word = *std::move(word_)});
    word_.reset();
    is_plain_ = true;
  }

  std::string_view rest_;
  std::vector<Token> tokens_;
  std::vector<HereDocument> documents_;
  // The word that is being read, if one is.
  std::optional<std::string> word_;
  // Whether it has no quote and no backslash.
  bool is_plain_ = true;
};

// A program that runs the rest of its command line as a command.
struct Launcher {
  // Its options whose value is the next word.
  absl::flat_hash_set<std::string_view> with_value = {};
  // The number of its arguments before the command.
  int arguments = 0;
};

using Launchers = absl::flat_hash_map<std::string_view, Launcher>;

const Launchers &Prefixes() {
  static const absl::NoDestructor<Launchers> kPrefixes({
      {"time", {}},
      {"command", {}},
      {"nohup", {}},
      {"!", {}},
      {"builtin", {}},
      {"busybox", {}},
      {"setsid", {}},
      {"chrt", {.arguments = 1}},
      {"taskset", {.arguments = 1}},
      {"exec", {.with_value = {"-a"}}},
      {"env", {.with_value = {"-u", "-C", "--unset", "--chdir"}}},
      {"sudo",
       {.with_value = {"-u", "-g", "-h", "-p", "-C", "-D", "-R", "-T", "-U",
                       "--user", "--group", "--host", "--prompt", "--chdir",
                       "--chroot", "--other-user"}}},
      {"timeout",
       {.with_value = {"-s", "-k", "--signal", "--kill-after"},
        .arguments = 1}},
      {"nice", {.with_value = {"-n", "--adjustment"}}},
      {"ionice",
       {.with_value = {"-c", "-n", "-p", "-P", "-u", "--class",
                       "--classdata"}}},
      {"stdbuf",
       {.with_value = {"-i", "-o", "-e", "--input", "--output", "--error"}}},
      {"flock",
       {.with_value = {"-w", "-E", "--timeout", "--conflict-exit-code"},
        .arguments = 1}},
  });
  return *kPrefixes;
}

// Programs that complete a command line from their standard input.
const Launchers &Completers() {
  static const absl::NoDestructor<Launchers> kCompleters({
      {"xargs",
       {.with_value = {"-n", "-I", "-L", "-P", "-s", "-d", "-E", "-a", "-l",
                       "--max-args", "--max-procs", "--delimiter"}}},
      {"parallel",
       {.with_value = {"-j", "-n", "-N", "-S", "-a", "-I", "--jobs"}}},
  });
  return *kCompleters;
}

using Words = std::span<const std::string>;

// `words` from its `count`th on, or none if it has fewer.
Words After(Words words, size_t count) {
  return words.subspan(std::min(count, words.size()));
}

// `words`, those of `launcher`, without its name, options and arguments.
Words WithoutLauncher(Words words, const Launcher &launcher) {
  words = After(words, 1);
  while (!words.empty() && words.front().starts_with('-')) {
    words = After(words, launcher.with_value.contains(words.front()) ? 2 : 1);
  }
  return After(words, static_cast<size_t>(launcher.arguments));
}

bool IsAssignment(std::string_view word) {
  static const absl::NoDestructor<RE2> kAssignment("[A-Za-z_][A-Za-z0-9_]*=");
  return RE2::Consume(&word, *kAssignment);
}

// Whether `word` may come before a command in a compound one.
bool IsReserved(std::string_view word) {
  return IsOneOf(word,
                 {"do", "then", "else", "elif", "{", "if", "while", "until"});
}

std::vector<std::string> Copy(Words words) {
  return {words.begin(), words.end()};
}

// The number of words before the first of `words` that is among `ends`.
size_t CountBefore(Words words, std::initializer_list<std::string_view> ends) {
  return static_cast<size_t>(absl::c_find_if(words,
                                             [&](std::string_view word) {
                                               return absl::c_linear_search(
                                                   ends, word);
                                             }) -
                             words.begin());
}

// The commands of find's -exec, -execdir, -ok and -okdir. Each ends at `;` or
// `+`.
std::vector<Words> ExecutedByFind(Words words) {
  auto count_before_command = [](Words rest) {
    return CountBefore(rest, {"-exec", "-execdir", "-ok", "-okdir"});
  };
  std::vector<Words> found;
  for (size_t option = count_before_command(words); option < words.size();
       option = count_before_command(words)) {
    words = words.subspan(option + 1);
    size_t size = CountBefore(words, {";", "+"});
    found.push_back(words.first(size));
    words = words.subspan(size);
  }
  return found;
}

void MoveInto(std::vector<SimpleCommand> &to,
              std::vector<SimpleCommand> &from) {
  absl::c_move(from, std::back_inserter(to));
  from.clear();
}

// Makes simple commands of tokens.
class CommandReader {
 public:
  void Read(Token token) {
    switch (token.kind) {
      case TokenKind::kWord:
        AddWord(std::move(token.word));
        break;
      case TokenKind::kRedirect:
        Now().has_redirect = Now().is_target = true;
        break;
      case TokenKind::kJoint:
        if (!EndCommand(token.joint)) Now().command.joint = token.joint;
        if (token.joint == Joint::kSequence) EndChain();
        break;
      case TokenKind::kNewline:
        EndCommand(Joint::kSequence);
        // After a `&&` or a pipe, the chain goes on in the next line.
        if (Now().command.joint == Joint::kSequence) EndChain();
        break;
      case TokenKind::kOpen:
        EndCommand(Joint::kSequence);
        ++Now().parentheses;
        break;
      case TokenKind::kOpenSubstitution:
        lists_.emplace_back();
        break;
      case TokenKind::kClose:
        if (lists_.size() > 1 && Now().parentheses == 0) {
          EndSubstitution();
          break;
        }
        EndCommand(Joint::kSequence);
        --Now().parentheses;
        break;
    }
  }

  std::vector<SimpleCommand> Finish() {
    while (lists_.size() > 1) EndSubstitution();
    return EndList();
  }

 private:
  // The commands of the text, or of a substitution.
  struct List {
    std::vector<SimpleCommand> commands = {};
    // Those of the substitutions of the chain that is being read. They come
    // after it, so that they part no pipeline.
    std::vector<SimpleCommand> substituted = {};
    SimpleCommand command = {};
    bool has_redirect = false;
    bool is_target = false;  // whether the next word is that of a redirection
    int parentheses = 0;
  };

  List &Now() { return lists_.back(); }

  void AddWord(std::string word) {
    if (!std::exchange(Now().is_target, false)) {
      Now().command.words.push_back(std::move(word));
    }
  }

  // Ends the command, if there is one. The next follows it by `joint`.
  bool EndCommand(Joint joint) {
    List &list = Now();
    list.is_target = false;
    if (list.command.words.empty() && !list.has_redirect) return false;
    list.commands.push_back(
        std::exchange(list.command, {.words = {}, .joint = joint}));
    list.has_redirect = false;
    return true;
  }

  void EndChain() { MoveInto(Now().commands, Now().substituted); }

  std::vector<SimpleCommand> EndList() {
    EndCommand(Joint::kSequence);
    EndChain();
    std::vector<SimpleCommand> commands = std::move(Now().commands);
    lists_.pop_back();
    return commands;
  }

  void EndSubstitution() {
    std::vector<SimpleCommand> commands = EndList();
    MoveInto(Now().substituted, commands);
    AddWord("<()");  // the shell puts the name of a pipe there
  }

  // The innermost last.
  std::vector<List> lists_ = std::vector<List>(1);
};

}  // namespace

std::optional<std::vector<SimpleCommand>> ParseShellCommand(
    std::string_view text) {
  std::optional<std::vector<Token>> tokens = Lexer(text).Tokens();
  if (!tokens.has_value()) return std::nullopt;
  CommandReader reader;
  for (Token &token : *tokens) reader.Read(std::move(token));
  return reader.Finish();
}

bool IsOneOf(std::string_view word,
             std::initializer_list<std::string_view> words) {
  return absl::c_linear_search(words, word);
}

std::string_view ProgramName(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

std::vector<std::string> RealCommand(std::span<const std::string> words) {
  while (!words.empty()) {
    const std::string &word = words.front();
    std::string_view name = ProgramName(word);
    if (word == "function") {
      words = After(words, 2);  // and the name it defines
      continue;
    }
    if (IsAssignment(word) || IsReserved(word)) {
      words = After(words, 1);
      continue;
    }
    auto launcher = Prefixes().find(name);
    if (launcher == Prefixes().end()) return Copy(words);
    words = WithoutLauncher(words, launcher->second);
    if (name == "flock" && words.size() > 1 &&
        (words[0] == "-c" || words[0] == "--command")) {
      return {"sh", "-c", words[1]};
    }
  }
  return {};
}

bool IsShell(std::string_view name) {
  return IsOneOf(name, {"sh", "bash", "zsh", "dash"});
}

std::optional<std::string> ScriptOf(std::span<const std::string> command) {
  std::string_view name = ProgramName(command.front());
  Words arguments = After(command, 1);
  if (name == "eval") return absl::StrJoin(arguments, " ");
  if (!IsShell(name)) return std::nullopt;
  // `-c` may stand in a cluster, as in `-ec`.
  auto option = std::ranges::find_if(arguments, [](std::string_view word) {
    return word.starts_with('-') && !word.starts_with("--") &&
           absl::StrContains(word, 'c');
  });
  if (option == arguments.end() || option + 1 == arguments.end()) {
    return std::nullopt;
  }
  return *(option + 1);
}

std::vector<RunCommand> CommandsRunBy(const RunCommand &command) {
  std::vector<RunCommand> run;
  auto add = [&](Words words, Joint joint, std::string completed_by) {
    std::vector<std::string> real = RealCommand(words);
    if (real.empty()) return;
    run.push_back({.words = std::move(real),
                   .joint = joint,
                   .completed_by = std::move(completed_by)});
  };
  if (std::optional<std::string> script = ScriptOf(command.words)) {
    for (const SimpleCommand &inner :
         ParseShellCommand(*script).value_or(std::vector<SimpleCommand>())) {
      add(inner.words, inner.joint, "");
    }
  }
  std::string_view name = ProgramName(command.words.front());
  if (auto completer = Completers().find(name);
      completer != Completers().end()) {
    add(WithoutLauncher(command.words, completer->second), command.joint,
        absl::StrJoin(command.words, " "));
  }
  if (name == "find") {
    for (Words words : ExecutedByFind(command.words)) {
      add(words, command.joint, "");
    }
  }
  return run;
}

std::vector<RunCommand> AllCommandsOf(const SimpleCommand &command) {
  std::vector<RunCommand> all;
  std::vector<std::string> real = RealCommand(command.words);
  if (real.empty()) return all;
  all.push_back({.words = std::move(real), .joint = command.joint});
  // Ends: what a command runs is shorter than the command.
  for (size_t next = 0; next < all.size(); ++next) {
    for (RunCommand &inner : CommandsRunBy(all[next])) {
      all.push_back(std::move(inner));
    }
  }
  return all;
}

}  // namespace dcfs
