// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every command a host script runs by name is an applet that
// //test/qemu:host_tools links (row F1523): its PATH is that directory alone.
// A missing command is exit 127, which `cmd || true`, `if ! cmd`, `$(cmd)` in a
// condition and `command -v` swallow, so the text is read: a line's first word
// and the one after | & ; && || ( { $( then do. Not seen: commands built at
// run time, $(( )), backticks, a sourced library's commands, a here-document's
// body. Variables and paths as words are the caller's. A host_sh_test's script
// has its PATH made by host_sh_launcher, and sets none.
// Environment: HOST_SCRIPTS, HOST_SH_ENTRIES, DCFS_HOST_TOOLS, the *_LIB files.
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using testing::ElementsAre;
using testing::IsEmpty;

const absl::btree_set<std::string_view> &Builtins() {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kWords(
      absl::btree_set<std::string_view>{
          ":",     ".",      "[",        "echo",  "printf",  "cd",    "pwd",
          "exit",  "return", "set",      "shift", "eval",    "exec",  "export",
          "unset", "read",   "wait",     "kill",  "trap",    "times", "true",
          "false", "test",   "continue", "break", "command", "local"});
  return (*kWords);
}

const absl::btree_set<std::string_view> &Keywords() {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kWords(
      absl::btree_set<std::string_view>{"if", "then", "elif", "else", "fi",
                                        "for", "while", "until", "do", "done",
                                        "case", "esac", "!", "{", "}"});
  return (*kWords);
}

bool IsAssignment(std::string_view word) {
  size_t i = 0;
  while (i < word.size() &&
         ((std::isalnum(static_cast<unsigned char>(word[i])) != 0) ||
          word[i] == '_')) {
    ++i;
  }
  return i > 0 && i < word.size() && word[i] == '=' &&
         (std::isdigit(static_cast<unsigned char>(word[0])) == 0);
}

bool IsRedirection(std::string_view word) {
  size_t i = 0;
  while (i < word.size() &&
         (std::isdigit(static_cast<unsigned char>(word[i])) != 0)) {
    ++i;
  }
  return i < word.size() && (word[i] == '<' || word[i] == '>');
}

// A token of the script: a word (as written, quotes and all) or one operator.
struct Token {
  std::string text;
  bool word;
  bool cont = false;  // A word that goes on after a $( ) with no blank.
};

// Lexes a script into words and operators. Single-quoted text and comments
// are skipped whole; a "$(" inside double quotes or a word opens a command
// whose words are lexed as the script's own.
class Lexer {
 public:
  explicit Lexer(std::string_view script) : script_(script) {}

  std::vector<Token> Run() {
    for (; i_ < script_.size(); ++i_) Step();
    Flush();
    return std::move(tokens_);
  }

 private:
  void Flush() {
    if (!word_.empty()) {
      tokens_.push_back({.text = word_, .word = true, .cont = glued_});
    }
    word_.clear();
    glued_ = false;
  }

  void Op(std::string text) {
    Flush();
    tokens_.push_back({.text = std::move(text), .word = false});
  }

  bool InStack(char kind) const {
    return !stack_.empty() && stack_.back() == kind;
  }

  void Step() {
    c_ = script_[i_];
    in_dq_ = InStack('d');
    // In double quotes or in ${ }, blanks and operators are text.
    literal_ = InStack('d') || InStack('b');
    next_ = i_ + 1 < script_.size() ? script_[i_ + 1] : '\0';
    if (word_.empty() && glue_next_) {
      glued_ =
          literal_ || !absl::StrContains(std::string_view(" \t\n()|&;"), c_);
      glue_next_ = false;
    }
    if (Backslash() || SingleQuote() || DoubleQuote() || DollarParen() ||
        DollarBrace() || CloseBrace()) {
      return;
    }
    if (literal_) {
      word_ += c_;
      return;
    }
    if (Comment() || Paren() || RedirectAmpersand() || Operator() ||
        Separator()) {
      return;
    }
    word_ += c_;
  }

  bool Backslash() {
    if (c_ != '\\') return false;
    if (next_ == '\n') {
      Flush();
      ++i_;
      return true;
    }
    word_ += c_;
    if (i_ + 1 < script_.size()) word_ += script_[++i_];
    return true;
  }

  bool SingleQuote() {
    if (in_dq_ || c_ != '\'') return false;
    word_ += c_;
    for (++i_; i_ < script_.size() && script_[i_] != '\''; ++i_) {
      word_ += script_[i_];
    }
    word_ += '\'';
    return true;
  }

  bool DoubleQuote() {
    if (c_ != '"') return false;
    word_ += c_;
    if (in_dq_) {
      stack_.pop_back();
    } else {
      stack_ += 'd';
    }
    return true;
  }

  // $(( )) is arithmetic, not looked into; $( opens a command.
  bool DollarParen() {
    if (c_ != '$' || next_ != '(') return false;
    if (i_ + 2 < script_.size() && script_[i_ + 2] == '(') {
      int depth = 0;
      for (i_ += 1; i_ < script_.size(); ++i_) {
        depth += static_cast<int>(script_[i_] == '(');
        depth -= static_cast<int>(script_[i_] == ')');
        if (depth == 0) break;
      }
      word_ += "$((..))";
      return true;
    }
    word_ += "$(";
    Op(literal_ ? "d$(" : "$(");
    stack_ += '$';
    ++i_;
    return true;
  }

  bool DollarBrace() {
    if (c_ != '$' || next_ != '{') return false;
    word_ += "${";
    stack_ += 'b';
    ++i_;
    return true;
  }

  bool CloseBrace() {
    if (c_ != '}' || !InStack('b')) return false;
    word_ += c_;
    stack_.pop_back();
    return true;
  }

  bool Comment() {
    if (c_ != '#' || !word_.empty()) return false;
    while (i_ < script_.size() && script_[i_] != '\n') ++i_;
    Op("\n");
    return true;
  }

  bool Paren() {
    if (c_ != '(' && c_ != ')') return false;
    bool closes_subst = c_ == ')' && InStack('$');
    if (c_ == ')' && (InStack('(') || InStack('$'))) stack_.pop_back();
    if (c_ == '(') stack_ += '(';
    Op(std::string(1, c_));
    glue_next_ = closes_subst;
    return true;
  }

  // 2>&1: the & belongs to the redirection word.
  bool RedirectAmpersand() {
    if (c_ != '&' || word_.empty() ||
        (word_.back() != '>' && word_.back() != '<')) {
      return false;
    }
    word_ += c_;
    return true;
  }

  bool Operator() {
    if (c_ != '|' && c_ != '&' && c_ != ';') return false;
    std::string text(1, c_);
    if (next_ == c_) {
      text += c_;
      ++i_;
    }
    Op(text);
    return true;
  }

  bool Separator() {
    if (c_ == '\n') {
      Op("\n");
      return true;
    }
    if (c_ == ' ' || c_ == '\t') {
      Flush();
      return true;
    }
    return false;
  }

  std::string_view script_;
  size_t i_ = 0;
  std::vector<Token> tokens_;
  std::string word_;
  // What encloses the position: 'd' double quotes, 'b' ${ }, '(' a $( or (.
  std::string stack_;
  bool glue_next_ = false;  // The text right after a $( ) is its word's.
  bool glued_ = false;
  // The character at i_, the one after it, and where it is.
  char c_ = '\0';
  char next_ = '\0';
  bool in_dq_ = false;
  bool literal_ = false;
};

std::vector<Token> Lex(std::string_view script) { return Lexer(script).Run(); }

// The names `script` defines as functions: `name() {`.
absl::btree_set<std::string> Functions(std::string_view script) {
  std::vector<Token> tokens = Lex(script);
  absl::btree_set<std::string> functions;
  for (size_t i = 0; i + 2 < tokens.size(); ++i) {
    if (tokens[i].word && tokens[i + 1].text == "(" &&
        tokens[i + 2].text == ")") {
      functions.insert(tokens[i].text);
    }
  }
  return functions;
}

// Whether `word` (PATH=value) is the one assignment of PATH a test may put
// before a command: a value that extends the PATH the launcher made, by
// `$PATH` and directories of its own, none a literal absolute one (a decoy
// directory first, for a test that holds a command to the declared one).
bool IsDecoyPathPrefix(std::string_view word) {
  if (!absl::ConsumePrefix(&word, "PATH=")) return false;
  std::string value = absl::StrReplaceAll(word, {{"\"", ""}, {"'", ""}});
  if (!absl::StrContains(value, "$PATH") &&
      !absl::StrContains(value, "${PATH}")) {
    return false;
  }
  return std::ranges::none_of(
      std::vector<std::string>(absl::StrSplit(value, ':')),
      [](const std::string &element) {
        return absl::StartsWith(element, "/");
      });
}

// Whether an awk program (its word as written, quotes included) runs a
// command: system(), `cmd | getline` or `print | "cmd"`, each of which goes
// through /bin/sh, the machine's.
bool RunsCommandInAwk(std::string_view program) {
  constexpr std::string_view kSystem = "system";
  for (size_t at = program.find(kSystem); at != std::string_view::npos;
       at = program.find(kSystem, at + 1)) {
    if (absl::StartsWith(absl::StripLeadingAsciiWhitespace(
                             program.substr(at + kSystem.size())),
                         "(")) {
      return true;
    }
  }
  for (size_t at = program.find('|'); at != std::string_view::npos;
       at = program.find('|', at + 1)) {
    bool part_of_or = (at > 0 && program[at - 1] == '|') ||
                      (at + 1 < program.size() && program[at + 1] == '|');
    std::string_view after =
        absl::StripLeadingAsciiWhitespace(program.substr(at + 1));
    // A pipe to a command: a string, getline, or a variable that holds one.
    if (!part_of_or && !after.empty() &&
        (after[0] == '"' || after[0] == '_' ||
         std::isalpha(static_cast<unsigned char>(after[0])) != 0)) {
      return true;
    }
  }
  return false;
}

// Reads the tokens of a script for the command words that are none of: an
// applet, a shell builtin or keyword, a function the script defines, a
// variable's or a path.
class CommandScanner {
 public:
  CommandScanner(const std::vector<Token> &tokens,
                 const absl::btree_set<std::string> &applets,
                 const absl::btree_set<std::string> &functions)
      : tokens_(tokens), applets_(applets), functions_(functions) {}

  std::vector<std::string> Run() {
    for (i_ = 0; i_ < tokens_.size(); ++i_) {
      const Token &t = tokens_[i_];
      if (t.word && t.cont) continue;  // The rest of a word with a $( ) in it.
      if (t.word) {
        if (pending_) command_ = true;  // After NAME=...$( )... a command.
        pending_ = assign_word_ = false;
      } else if (t.text != "$(" && t.text != "d$(" && t.text != ")") {
        pending_ = false;
      }
      if (t.word) {
        Word(t);
      } else {
        Operator(t);
      }
    }
    return std::move(unknown_);
  }

 private:
  bool InPatterns() const { return !open_.empty() && open_.back() == 'c'; }

  // The kind of the group a ( $( or d$( opens.
  char OpenKind(const Token &t) const {
    if (t.text == "(") return 'p';
    return assign_word_ ? 'S' : 's';
  }

  void Operator(const Token &t) {
    if (t.text == "(" && InPatterns()) {
      command_ = false;  // case $y in (a): the pattern's own paren.
    } else if (t.text == "(" || t.text == "$(" || t.text == "d$(") {
      open_ += OpenKind(t);
      command_ = true;
    } else if (t.text == ")") {
      CloseParen();
    } else if (t.text == ";;") {
      if (!open_.empty() && open_.back() == 'a') open_.back() = 'c';
      command_ = false;
    } else {  // A newline, ; | & && ||: a pattern list goes on.
      command_ = !InPatterns();
    }
  }

  void CloseParen() {
    if (InPatterns()) {
      open_.back() = 'a';
      command_ = true;
    } else if (!open_.empty() &&
               absl::StrContains(std::string_view("psS"), open_.back())) {
      pending_ = open_.back() == 'S';
      // A later $( ) in the same word is the assignment's too.
      assign_word_ = pending_;
      // After f( ) the { follows.
      command_ = open_.back() == 'p' && i_ > 0 && tokens_[i_ - 1].text == "(";
      open_.pop_back();
    }
  }

  void Word(const Token &t) {
    if (skip_target_) {
      skip_target_ = false;
      return;
    }
    if (IsRedirection(t.text)) {
      skip_target_ =
          t.text.find_first_not_of("0123456789") != std::string::npos &&
          t.text.find_first_not_of("0123456789<>") == std::string::npos;
      return;
    }
    if (!command_) {
      NotACommand(t);
      return;
    }
    if (wrapper_ != Wrapper::kNone && SkipsForWrapper(t.text)) return;
    wrapper_ = Wrapper::kNone;
    if (IsAssignment(t.text)) {
      assign_word_ = true;
      bool command_follows = i_ + 1 < tokens_.size() && tokens_[i_ + 1].word;
      if ((absl::StartsWith(t.text, "PATH=") ||
           absl::StartsWith(t.text, "PATH+=")) &&
          !(command_follows && IsDecoyPathPrefix(t.text))) {
        unknown_.emplace_back("PATH=");
      }
      return;
    }
    if (Keywords().contains(t.text)) {
      Keyword(t);
      return;
    }
    Command(t);
  }

  // A word where no command starts: `esac` and `in` still move the case.
  void NotACommand(const Token &t) {
    if (t.text == "esac" && !open_.empty() &&
        absl::StrContains(std::string_view("wca"), open_.back())) {
      open_.pop_back();  // The last arm's ;; opened another pattern.
    } else if (t.text == "in" && !open_.empty() && open_.back() == 'w') {
      open_.back() = 'c';
    }
  }

  void Keyword(const Token &t) {
    if (t.text == "case") {
      open_ += 'w';
      command_ = false;
    } else if (t.text == "esac") {
      if (!open_.empty()) open_.pop_back();
      command_ = false;
    } else if (t.text == "for") {
      command_ = false;  // Its words are arguments, to the do.
    } else {
      command_ = t.text != "fi" && t.text != "done" && t.text != "}";
    }
  }

  // The words of an awk command line that are not its program: the program
  // itself is read (a command it runs goes through the machine's /bin/sh) and
  // ends the line's commands, as does -f's file.
  bool SkipsForAwk(const std::string &word) {
    if (word == "-f") {
      command_ = false;
      wrapper_ = Wrapper::kNone;
      return true;
    }
    if (word[0] == '-') return false;
    if (RunsCommandInAwk(word)) unknown_.emplace_back("awk system/pipe");
    command_ = false;
    wrapper_ = Wrapper::kNone;
    return true;
  }

  // A wrapper's option: it skips its argument too if it takes one.
  bool SkipsOption(const std::string &word) {
    bool takes_argument =
        (wrapper_ == Wrapper::kEnv && (word == "-u" || word == "-C")) ||
        (wrapper_ == Wrapper::kTimeout && (word == "-s" || word == "-k")) ||
        (wrapper_ == Wrapper::kAwk && (word == "-v" || word == "-F"));
    if (takes_argument) skip_arguments_ = 1;
    return true;
  }

  // What a word between a wrapper and the command it runs is: an option (and
  // its argument), env's NAME=VALUE (PATH= is refused: it widens the PATH of
  // the command), timeout's duration.
  bool SkipsForWrapper(const std::string &word) {
    if (skip_arguments_ > 0) {
      --skip_arguments_;
      return true;
    }
    if (wrapper_ == Wrapper::kAwk && SkipsForAwk(word)) return true;
    if (word[0] == '-') return SkipsOption(word);
    if (wrapper_ == Wrapper::kEnv && IsAssignment(word)) {
      if (absl::StartsWith(word, "PATH=")) unknown_.emplace_back("env PATH=");
      return true;
    }
    if (wrapper_ == Wrapper::kTimeout && !duration_seen_) {
      duration_seen_ = true;
      return true;
    }
    return false;
  }

  void Command(const Token &t) {
    wrapper_ = Wrapper::kNone;
    if (t.text == "env") wrapper_ = Wrapper::kEnv;
    if (t.text == "timeout") wrapper_ = Wrapper::kTimeout;
    if (t.text == "awk") wrapper_ = Wrapper::kAwk;
    if (t.text == "exec" || t.text == "command") wrapper_ = Wrapper::kPlain;
    skip_arguments_ = 0;
    duration_seen_ = false;
    command_ = wrapper_ != Wrapper::kNone;
    char first = t.text[0];
    if (first == '/') {  // A literal path runs a program of the machine's.
      unknown_.push_back(t.text);
      return;
    }
    if (first == '$' || first == '"' || first == '\'' || first == '.' ||
        absl::StrContains(t.text, '/')) {
      return;
    }
    if (Builtins().contains(t.text) || functions_.contains(t.text) ||
        applets_.contains(t.text)) {
      return;
    }
    unknown_.push_back(t.text);
  }

  const std::vector<Token> &tokens_;
  const absl::btree_set<std::string> &applets_;
  const absl::btree_set<std::string> &functions_;
  std::vector<std::string> unknown_;
  size_t i_ = 0;
  bool command_ = true;       // The next word starts a command.
  bool skip_target_ = false;  // The next word is a redirection's file.
  // After exec, command, env or timeout, whose own command follows.
  enum class Wrapper { kNone, kPlain, kEnv, kTimeout, kAwk };
  Wrapper wrapper_ = Wrapper::kNone;
  int skip_arguments_ = 0;  // Words that are a wrapper option's argument.
  bool duration_seen_ = false;
  // What each open ( $( or case is: 'p' a parenthesis, 's' a $( ), 'S' the
  // $( ) in an assignment's value; of a case, 'w' before its `in`, 'c'
  // reading patterns, 'a' in an arm's commands.
  std::string open_;
  bool assign_word_ = false;  // The word being read is NAME=value.
  bool pending_ = false;      // A command is due when that word ends.
};

// The delimiter a here-document operator in `line` names, or "" if it has
// none: <<EOT, <<-EOT, <<'EOT'. A << after a $(( is a shift, not an operator.
std::string HereDocumentDelimiter(std::string_view line, bool &strip_tabs) {
  if (!absl::StrContains(line, "<<")) return "";
  size_t at = line.find("<<");
  if (absl::StrContains(line.substr(0, at), "$((")) return "";
  std::string_view rest = line.substr(at + 2);
  strip_tabs = absl::ConsumePrefix(&rest, "-");
  rest = absl::StripLeadingAsciiWhitespace(rest);
  if (rest.empty() || rest[0] == '<') return "";
  char quote = rest[0] == '\'' || rest[0] == '"' ? rest[0] : '\0';
  if (quote != '\0') rest.remove_prefix(1);
  size_t end = rest.find_first_of(quote != '\0' ? std::string_view(&quote, 1)
                                                : " \t;&|)<>");
  return std::string(rest.substr(0, end));
}

// `script` without the bodies of its here-documents, which are text and not
// commands. (The commands of an unquoted body's $( ) are not seen.)
std::string WithoutHereDocuments(std::string_view script) {
  std::string out;
  std::string delimiter;
  bool strip_tabs = false;
  for (std::string_view line : absl::StrSplit(script, '\n')) {
    if (!delimiter.empty()) {
      if (strip_tabs) line.remove_prefix(line.find_first_not_of('\t'));
      if (line == delimiter) delimiter.clear();
      continue;
    }
    absl::StrAppend(&out, line, "\n");
    if (!absl::StartsWith(line, "#")) {
      delimiter = HereDocumentDelimiter(line, strip_tabs);
    }
  }
  return out;
}

// The command words of `script` that are none of: an applet in `applets`, a
// shell builtin or keyword, a function the script defines, a variable's or a
// path.
std::vector<std::string> UnknownCommands(
    std::string_view text, const absl::btree_set<std::string> &applets,
    absl::btree_set<std::string> functions = {}) {
  std::string script = WithoutHereDocuments(text);
  absl::btree_set<std::string> defined = Functions(script);
  functions.insert(defined.begin(), defined.end());
  std::vector<Token> tokens = Lex(script);
  return CommandScanner(tokens, applets, functions).Run();
}

std::string ReadFile(const std::string &path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open()) << "cannot read " << path;
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

absl::btree_set<std::string> Applets() {
  absl::btree_set<std::string> names;
  for (std::string_view line : absl::StrSplit(
           ReadFile(TestEnvironmentValue("DCFS_HOST_TOOLS")), '\n')) {
    if (!line.empty()) names.emplace(line);
  }
  return names;
}

std::vector<std::string> PathsOf(std::string_view variable) {
  return absl::StrSplit(TestEnvironmentValue(variable), ' ', absl::SkipEmpty());
}

std::string BaseName(std::string_view path) {
  return std::string(path.substr(path.rfind('/') + 1));
}

// The functions a script gets from a library it sources: run-qemu.sh's
// budget library, and the guest libraries the self-checks source. A guest
// library's own commands run in guests (and, on the host, in the self-check
// that sources it, which fails if one is missing there).
absl::btree_set<std::string> SourcedFunctions(const std::string &script) {
  static const absl::NoDestructor<
      absl::btree_map<std::string_view, std::string_view>>
      kLibraries(absl::btree_map<std::string_view, std::string_view>{
          {"run-qemu.sh", "STRACE_LIB"},
          {"run_qemu_verdict_test.sh", "GUEST_INIT"},
          {"cost_report_test.sh", "COST_LIB"},
          {"identity_oracle_test.sh", "FAULT_LIB"},
          {"kernel_mode_test.sh", "KERNEL_MODE_LIB"},
          {"ram_disks_lib_test.sh", "RAM_DISKS_LIB"},
      });
  auto library = (*kLibraries).find(BaseName(script));
  if (library == (*kLibraries).end()) return {};
  return Functions(ReadFile(TestEnvironmentValue(library->second)));
}

// The code lines of a script, without blank lines and comments.
std::vector<std::string_view> CodeLines(std::string_view script) {
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(script, '\n')) {
    if (!line.empty() && line[0] != '#') lines.push_back(line);
  }
  return lines;
}

// The code line without its indentation and a leading `export` or
// `readonly`.
std::string_view WithoutDeclaration(std::string_view line) {
  line = absl::StripLeadingAsciiWhitespace(line);
  for (std::string_view word : {"export ", "readonly "}) {
    if (absl::ConsumePrefix(&line, word)) {
      return absl::StripLeadingAsciiWhitespace(line);
    }
  }
  return line;
}

// Whether a command follows the PATH assignment that `line` starts with.
bool AssignmentHasCommandAfter(std::string_view line, std::string_view &word) {
  size_t end = 0;
  std::string_view rest = line.substr(line.find('=') + 1);
  if (!rest.empty() && (rest[0] == '"' || rest[0] == '\'')) {
    end = rest.find(rest[0], 1);
    end = end == std::string_view::npos ? rest.size() : end + 1;
  } else {
    end = rest.find_first_of(" \t");
    if (end == std::string_view::npos) end = rest.size();
  }
  word = line.substr(0, line.find('=') + 1 + end);
  std::string_view after = absl::StripAsciiWhitespace(rest.substr(end));
  return !after.empty() && after[0] != '#';
}

// Whether `script` sets PATH itself at the start of a line: an assignment
// (indented, in a function, exported, `+=`) or `PATH=x cmd`. A host script's
// PATH is host_sh_launcher's. The one form let through is IsDecoyPathPrefix's.
// (An assignment later in a line is the scanner's: UnknownCommands.)
bool SetsPath(std::string_view script) {
  std::vector<std::string_view> lines = CodeLines(script);
  return std::ranges::any_of(lines, [](std::string_view raw) {
    std::string_view line = WithoutDeclaration(raw);
    if (absl::StrContains(line, "DCFS_HOST_TOOLS:?")) return true;
    if (!absl::StartsWith(line, "PATH=") && !absl::StartsWith(line, "PATH+=")) {
      return false;
    }
    std::string_view word;
    bool command_after = AssignmentHasCommandAfter(line, word);
    return !(command_after && IsDecoyPathPrefix(word));
  });
}

// Whether `script` writes a script whose interpreter is the machine's: a
// shebang naming /bin or /usr (sh, bash, env) past its own first line. A fake a
// host test writes runs under the declared sh, whose path is $PATH/sh.
bool WritesMachineShebang(std::string_view script) {
  std::vector<std::string_view> lines = absl::StrSplit(script, '\n');
  return std::ranges::any_of(
      lines.begin() + 1, lines.end(), [](std::string_view line) {
        size_t at = line.find("#!");
        if (at == std::string_view::npos) return false;
        std::string_view rest = line.substr(at + 2);
        rest.remove_prefix(rest.find_first_not_of(" \t") ==
                                   std::string_view::npos
                               ? rest.size()
                               : rest.find_first_not_of(" \t"));
        return absl::StartsWith(rest, "/bin/") ||
               absl::StartsWith(rest, "/sbin/") ||
               absl::StartsWith(rest, "/usr/");
      });
}

// Every host script, run-qemu.sh, its library and cov-lcov.sh included.
TEST(HostScriptCommands, EveryCommandOfEveryScriptIsAnApplet) {
  absl::btree_set<std::string> applets = Applets();
  ASSERT_TRUE(applets.contains("awk"));
  std::vector<std::string> scripts = PathsOf("HOST_SCRIPTS");
  ASSERT_THAT(scripts, testing::Contains(testing::EndsWith("/run-qemu.sh")));
  for (const std::string &path : scripts) {
    // run-qemu.sh sources the budget library, whose functions it then calls.
    std::vector<std::string> unknown =
        UnknownCommands(ReadFile(path), applets, SourcedFunctions(path));
    // run-qemu.sh makes its own PATH, from the file the launcher's PATH is
    // made from; no other script assigns it.
    if (BaseName(path) == "run-qemu.sh") std::erase(unknown, "PATH=");
    EXPECT_THAT(unknown, IsEmpty())
        << path
        << ": runs a command that is not a busybox applet; fix: use "
           "an applet, or add the name to HOST_TOOL_APPLETS in "
           "test/qemu/host_tools.bzl if the declared busybox has it";
  }
}

// The program of a host_sh_test is host_sh_launcher, which sets PATH
// (host_sh.bzl): the scripts must not, or a missing launcher would go
// unseen.
TEST(HostScriptCommands, NoHostShellTestSetsItsOwnPath) {
  std::vector<std::string> entries = PathsOf("HOST_SH_ENTRIES");
  ASSERT_FALSE(entries.empty());
  // run-qemu.sh makes its own PATH again, from the same file, so that a PATH
  // the test was given in front of the launcher's (run_qemu_mkfs_test's
  // decoys) does not reach the tools it starts.
  for (const std::string &path : PathsOf("HOST_SCRIPTS")) {
    if (BaseName(path) != "run-qemu.sh") {
      EXPECT_FALSE(SetsPath(ReadFile(path)))
          << path
          << ": sets PATH; fix: remove the PATH assignment, since "
             "host_sh_launcher sets it (test/qemu/host_sh.bzl)";
    }
  }
}

TEST(HostScriptCommands, NoHostScriptWritesAMachineShebang) {
  for (const std::string &path : PathsOf("HOST_SCRIPTS")) {
    EXPECT_FALSE(WritesMachineShebang(ReadFile(path)))
        << path
        << ": writes a machine shebang; fix: write no #! line that "
           "names /bin, /sbin or /usr, so the file runs under the declared sh";
  }
}

// The scripts the matcher is tried on are in a data file, since a script held
// in a C++ string is a shell shebang literal to repo_shape: each line is
// `yes` or `no` (whether the script writes a machine shebang), a tab, and the
// script with \n for a newline and \\ for a backslash.
TEST(HostScriptCommands, FindsAMachineShebang) {
  std::vector<std::string> cases = absl::StrSplit(
      ReadFile(TestEnvironmentValue("SHEBANG_CASES")), '\n', absl::SkipEmpty());
  int tried = 0;
  for (const std::string &line : cases) {
    if (line[0] == '#') continue;
    std::vector<std::string> fields = absl::StrSplit(line, '\t');
    ASSERT_EQ(fields.size(), 2u) << line;
    std::string script = absl::StrReplaceAll(
        fields[1], {{"\\\\", "\x01"}, {"\\n", "\n"}, {"\\t", "\t"}});
    script = absl::StrReplaceAll(script, {{"\x01", "\\"}});
    EXPECT_EQ(WritesMachineShebang(script), fields[0] == "yes") << line;
    ++tried;
  }
  EXPECT_GE(tried, 4);
}

TEST(HostScriptCommands, FindsAScriptThatSetsPath) {
  EXPECT_TRUE(SetsPath("set -eu\nPATH=/bin\n"));
  EXPECT_TRUE(SetsPath("export PATH=/bin\n"));
  EXPECT_TRUE(SetsPath("readonly PATH=/bin\n"));
  EXPECT_TRUE(SetsPath(": \"${DCFS_HOST_TOOLS:?is required}\"\n"));
  EXPECT_TRUE(SetsPath("f() {\n\tPATH=/usr/bin:/bin\n}\n"));
  EXPECT_TRUE(SetsPath("if x; then\n  export PATH=/bin\nfi\n"));
  EXPECT_TRUE(SetsPath("PATH+=:/usr/bin\n"));
  EXPECT_TRUE(SetsPath("PATH=\"$PATH:/usr/bin\"\n"));  // widens, no command.
  EXPECT_TRUE(SetsPath("PATH=/usr/bin cmd\n"));        // widens it for cmd.
  EXPECT_TRUE(SetsPath("PATH=\"$PATH:/x\"\n"));
  EXPECT_TRUE(SetsPath("PATH=\"$PATH:/usr/bin\" cmd\n"));  // a literal dir.
  EXPECT_TRUE(SetsPath("PATH=/usr/bin:$PATH cmd\n"));
  EXPECT_FALSE(SetsPath("\tPATH=\"$WORK/host:$PATH\" X=1 cmd\n"));
  EXPECT_FALSE(SetsPath("set -eu\n# PATH=y\n\t# PATH=z\necho PATH=x\n"));
  EXPECT_FALSE(SetsPath(""));
}

// env and timeout run another command, which is read as exec's is.
TEST(HostScriptCommands, ReadsTheCommandAWrapperRuns) {
  absl::btree_set<std::string> applets = {"cat", "env", "timeout"};
  EXPECT_THAT(UnknownCommands("env od x\n", applets), ElementsAre("od"));
  EXPECT_THAT(UnknownCommands("env -u A -i B=1 C=2 git status\n", applets),
              ElementsAre("git"));
  EXPECT_THAT(UnknownCommands("env A=1 cat x\n", applets), IsEmpty());
  EXPECT_THAT(UnknownCommands("env -u A -u B A=1 \"$@\" x\n", applets),
              IsEmpty());
  EXPECT_THAT(UnknownCommands("timeout 5 git x\n", applets),
              ElementsAre("git"));
  EXPECT_THAT(UnknownCommands("timeout -s KILL -k 1 5 git x\n", applets),
              ElementsAre("git"));
  EXPECT_THAT(UnknownCommands("timeout \"$T\" cat x\n", applets), IsEmpty());
  EXPECT_THAT(UnknownCommands("timeout 5 env A=1 git x\n", applets),
              ElementsAre("git"));
  // PATH given to env widens the command's, whatever the command is.
  EXPECT_THAT(UnknownCommands("env PATH=/usr/bin:/bin cat x\n", applets),
              ElementsAre("env PATH="));
  EXPECT_THAT(UnknownCommands("env A=1 PATH=/bin cat x\n", applets),
              ElementsAre("env PATH="));
}

// A literal absolute command word runs a program of the machine's.
TEST(HostScriptCommands, RefusesALiteralPathAsACommand) {
  absl::btree_set<std::string> applets = {"cat", "dirname", "timeout"};
  EXPECT_THAT(UnknownCommands("/usr/bin/cpio -o\n", applets),
              ElementsAre("/usr/bin/cpio"));
  EXPECT_THAT(UnknownCommands("exec /bin/x a\n", applets),
              ElementsAre("/bin/x"));
  EXPECT_THAT(UnknownCommands("cat x | /bin/sh\n", applets),
              ElementsAre("/bin/sh"));
  EXPECT_THAT(UnknownCommands("\"$tool\" a\n$(dirname x)/y\n", applets),
              IsEmpty());
}

// A PATH assignment at any command position changes what a command finds.
TEST(HostScriptCommands, FindsAPathAssignmentWhereverItStands) {
  absl::btree_set<std::string> applets = {"cat"};
  EXPECT_THAT(UnknownCommands("cd x && PATH=/bin cat y\n", applets),
              ElementsAre("PATH="));
  EXPECT_THAT(UnknownCommands("if a; then PATH=/bin; fi\n", applets),
              ElementsAre("a", "PATH="));
  EXPECT_THAT(UnknownCommands("f() { PATH=/bin; }\n", applets),
              ElementsAre("PATH="));
  EXPECT_THAT(UnknownCommands("PATH=\"$PATH:/usr/bin\" cat y\n", applets),
              ElementsAre("PATH="));
  EXPECT_THAT(UnknownCommands("PATH=\"$PATH:$W\"\n", applets),
              ElementsAre("PATH="));  // no command: it stays.
  EXPECT_THAT(UnknownCommands("PATH=\"$W/host:$PATH\" X=1 cat y\n", applets),
              IsEmpty());
}

// awk's program can run a command through the machine's /bin/sh.
TEST(HostScriptCommands, FindsAnAwkProgramThatRunsACommand) {
  absl::btree_set<std::string> applets = {"awk", "cat"};
  EXPECT_THAT(UnknownCommands("awk 'BEGIN { system(\"ls\") }'\n", applets),
              ElementsAre("awk system/pipe"));
  EXPECT_THAT(
      UnknownCommands("awk 'BEGIN { \"date\" | getline x }' f\n", applets),
      ElementsAre("awk system/pipe"));
  EXPECT_THAT(UnknownCommands("awk '{ print | \"sort\" }'\n", applets),
              ElementsAre("awk system/pipe"));
  EXPECT_THAT(
      UnknownCommands("awk -v a=1 -F: 'BEGIN { system(\"x\") }'\n", applets),
      ElementsAre("awk system/pipe"));
  EXPECT_THAT(UnknownCommands("awk 'BEGIN { system (\"echo x\") }'\n", applets),
              ElementsAre("awk system/pipe"));
  EXPECT_THAT(UnknownCommands("awk '{ print \"x\" | c }'\n", applets),
              ElementsAre("awk system/pipe"));
  EXPECT_THAT(
      UnknownCommands("awk '$1 == 1 || $2 == 2 { print }' f\n", applets),
      IsEmpty());
  EXPECT_THAT(UnknownCommands("x=$(awk -F: '{ print $1 }' f)\n", applets),
              IsEmpty());
  EXPECT_THAT(UnknownCommands("awk -f prog.awk in | cat\n", applets),
              IsEmpty());
  EXPECT_THAT(UnknownCommands("awk -v q=1 '{ print $1 }' in out\n", applets),
              IsEmpty());
}

// The reading finds a command a script adds, wherever it stands.
TEST(HostScriptCommands, FindsACommandWhereverItStands) {
  absl::btree_set<std::string> applets = {"cat", "grep"};
  EXPECT_THAT(UnknownCommands("foo a b\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("cat x | foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("cat x && foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("cat x || foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=$(foo a)\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=\"a $(cat y | foo) b\"\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("if foo; then cat x; fi\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("while :; do foo; done\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("f() {\n\tfoo\n}\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("case $x in\na) foo ;;\nesac\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("VAR=1 foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("( case $y in a) foo ;; esac )\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=$(case $y in a) foo ;; esac)\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("f() { foo; }\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("case $y in (a) foo ;; esac\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=$(cat) foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=\"a $(cat) b\" foo\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=\"$(cat)\" foo\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=${v:-$(cat)} foo\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=$(cat)-z foo\n", applets), ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=$(cat)z\n", applets), IsEmpty());
  EXPECT_THAT(UnknownCommands("x=$(cat)$(cat) foo\n", applets),
              ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("x=\"$(cat) $(cat)\" foo\n", applets),
              ElementsAre("foo"));
  // An assignment inside a substitution does not make its word one.
  EXPECT_THAT(UnknownCommands("echo $(x=$(cat))$(cat) c\n", applets),
              IsEmpty());
  EXPECT_THAT(
      UnknownCommands("echo $(cat) \"$(cat)\" ${v:-$(cat)} x\n", applets),
      IsEmpty());
  EXPECT_THAT(UnknownCommands("exec foo a\ncommand -v foo\n", applets),
              ElementsAre("foo", "foo"));
  EXPECT_THAT(
      UnknownCommands("case $x in\na) cat ;;\nesac\ncat | foo\n", applets),
      ElementsAre("foo"));
  EXPECT_THAT(UnknownCommands("cat x >foo\ncat 2>&1 | foo\n", applets),
              ElementsAre("foo"));
}

// ... and reads past here-documents, whose bodies are text.
TEST(HostScriptCommands, SkipsHereDocumentBodies) {
  absl::btree_set<std::string> applets = {"cat"};
  EXPECT_THAT(
      UnknownCommands("cat >x <<'EOT'\n[a]\n\tfoo b\nEOT\nbar\n", applets),
      ElementsAre("bar"));
  EXPECT_THAT(UnknownCommands("cat <<-EOT\n\tfoo\n\tEOT\ncat <<EOT\nfoo\n"
                              "EOT\nbar\n",
                              applets),
              ElementsAre("bar"));
  EXPECT_THAT(UnknownCommands("cat <<\"EOT\" | foo\nbar\nEOT\n", applets),
              ElementsAre("foo"));
  // A shift and a here-string are no here-document.
  EXPECT_THAT(UnknownCommands("x=$((1 << 3))\nfoo\ncat <<< x\nbar\n", applets),
              ElementsAre("foo", "bar"));
  EXPECT_THAT(UnknownCommands("# cat <<EOT\nfoo\n", applets),
              ElementsAre("foo"));
}

// ... and passes what is not a command.
TEST(HostScriptCommands, PassesWhatIsNotACommandWord) {
  absl::btree_set<std::string> applets = {"cat", "grep"};
  EXPECT_THAT(
      UnknownCommands("# foo\ncat 'foo bar | foo'\ngrep -q foo \"$x\"\n"
                      "case $x in\n'' | *[!0-9]* | 0)\n\techo foo ;;\nesac\n"
                      "for i in foo bar; do cat $i; done\n"
                      "f() { cat; }\nf\n\"$P\" --epoch >foo\n"
                      "x=$(($(\"$P\" --epoch) + 1))\n"
                      "echo \"a ${b:-$(cat)} c\" >>\"$LOG\" 2>&1\n",
                      applets),
      IsEmpty());
}

}  // namespace
}  // namespace dcfs
