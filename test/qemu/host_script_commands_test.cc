// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every command a host script runs by name is an applet that
// //test/qemu:host_tools links (row F1523): its PATH is that directory alone.
// A missing command is exit 127, which `cmd || true`, `if ! cmd`, `$(cmd)` in a
// condition and `command -v` swallow, so the text is read: a line's first word
// and the one after | & ; && || ( { $( then do. Not seen: commands built at
// run time, $(( )), backticks, a sourced library's commands, a here-document's
// body. Variables and paths as words are the caller's. A host_sh_test's script
// sets PATH from DCFS_HOST_TOOLS first.
// Environment: HOST_SCRIPTS, HOST_SH_ENTRIES (runfiles paths, space-separated),
// STRACE_LIB, DCFS_HOST_TOOLS (APPLETS).
#include <cctype>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs::testonly {
namespace {

using testing::ElementsAre;
using testing::IsEmpty;

const std::set<std::string_view> &Builtins() {
  static const std::set<std::string_view> kWords = {
      ":",     ".",      "[",        "echo",  "printf",  "cd",    "pwd",
      "exit",  "return", "set",      "shift", "eval",    "exec",  "export",
      "unset", "read",   "wait",     "kill",  "trap",    "times", "true",
      "false", "test",   "continue", "break", "command", "local"};
  return kWords;
}

const std::set<std::string_view> &Keywords() {
  static const std::set<std::string_view> kWords = {
      "if", "then", "elif", "else", "fi", "for", "while", "until",
      "do", "done", "case", "esac", "!",  "{",   "}"};
  return kWords;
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
std::set<std::string> Functions(std::string_view script) {
  std::vector<Token> tokens = Lex(script);
  std::set<std::string> functions;
  for (size_t i = 0; i + 2 < tokens.size(); ++i) {
    if (tokens[i].word && tokens[i + 1].text == "(" &&
        tokens[i + 2].text == ")") {
      functions.insert(tokens[i].text);
    }
  }
  return functions;
}

// Reads the tokens of a script for the command words that are none of: an
// applet, a shell builtin or keyword, a function the script defines, a
// variable's or a path.
class CommandScanner {
 public:
  CommandScanner(const std::vector<Token> &tokens,
                 const std::set<std::string> &applets,
                 const std::set<std::string> &functions)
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
    if (wrapped_ && t.text[0] == '-') return;  // command -v: its options.
    wrapped_ = false;
    if (IsAssignment(t.text)) {
      assign_word_ = true;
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

  void Command(const Token &t) {
    wrapped_ = command_ = t.text == "exec" || t.text == "command";
    char first = t.text[0];
    if (first == '$' || first == '"' || first == '\'' || first == '/' ||
        first == '.' || absl::StrContains(t.text, '/')) {
      return;
    }
    if (Builtins().contains(t.text) || functions_.contains(t.text) ||
        applets_.contains(t.text)) {
      return;
    }
    unknown_.push_back(t.text);
  }

  const std::vector<Token> &tokens_;
  const std::set<std::string> &applets_;
  const std::set<std::string> &functions_;
  std::vector<std::string> unknown_;
  size_t i_ = 0;
  bool command_ = true;       // The next word starts a command.
  bool skip_target_ = false;  // The next word is a redirection's file.
  bool wrapped_ = false;      // After exec or command: its own command follows.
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
std::vector<std::string> UnknownCommands(std::string_view text,
                                         const std::set<std::string> &applets,
                                         std::set<std::string> functions = {}) {
  std::string script = WithoutHereDocuments(text);
  std::set<std::string> defined = Functions(script);
  functions.insert(defined.begin(), defined.end());
  std::vector<Token> tokens = Lex(script);
  return CommandScanner(tokens, applets, functions).Run();
}

std::string ReadFile(const std::string &path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open()) << "cannot read " << path;
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::set<std::string> Applets() {
  std::set<std::string> names;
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
// budget library, a guest library whose other commands run in guests.
std::set<std::string> SourcedFunctions(const std::string &script) {
  if (BaseName(script) != "run-qemu.sh") return {};
  return Functions(ReadFile(TestEnvironmentValue("STRACE_LIB")));
}

// The code lines of a script, without blank lines and comments.
std::vector<std::string_view> CodeLines(std::string_view script) {
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(script, '\n')) {
    if (!line.empty() && line[0] != '#') lines.push_back(line);
  }
  return lines;
}

constexpr std::string_view kRequireTools =
    ": \"${DCFS_HOST_TOOLS:?is required}\"";
constexpr std::string_view kSetPath =
    "PATH=$(cd \"${DCFS_HOST_TOOLS%/*}\" && pwd)";

// Whether the first statements of `script` are, after an optional `set`, the
// two lines that make PATH the directory of the declared tools.
bool SetsPathFirst(std::string_view script) {
  std::vector<std::string_view> lines = CodeLines(script);
  size_t at = !lines.empty() && absl::StartsWith(lines[0], "set -") ? 1 : 0;
  return lines.size() >= at + 2 && lines[at] == kRequireTools &&
         lines[at + 1] == kSetPath;
}

// Every host script, run-qemu.sh, its library and cov-lcov.sh included.
TEST(HostScriptCommands, EveryCommandOfEveryScriptIsAnApplet) {
  std::set<std::string> applets = Applets();
  ASSERT_TRUE(applets.contains("awk"));
  std::vector<std::string> scripts = PathsOf("HOST_SCRIPTS");
  ASSERT_THAT(scripts, testing::Contains(testing::EndsWith("/run-qemu.sh")));
  for (const std::string &path : scripts) {
    // run-qemu.sh sources the budget library, whose functions it then calls.
    EXPECT_THAT(
        UnknownCommands(ReadFile(path), applets, SourcedFunctions(path)),
        IsEmpty())
        << path;
  }
}

TEST(HostScriptCommands, EveryHostShellTestSetsItsPathFirst) {
  std::vector<std::string> entries = PathsOf("HOST_SH_ENTRIES");
  ASSERT_FALSE(entries.empty());
  for (const std::string &path : entries) {
    EXPECT_TRUE(SetsPathFirst(ReadFile(path))) << path;
  }
}

TEST(HostScriptCommands, ThePathLineMustComeBeforeAnyCommand) {
  std::string line = absl::StrCat(kRequireTools, "\n", kSetPath, "\n");
  EXPECT_TRUE(SetsPathFirst(absl::StrCat("# c\n\nset -eu\n", line, "cat x\n")));
  EXPECT_TRUE(SetsPathFirst(line));
  EXPECT_FALSE(SetsPathFirst(absl::StrCat("set -eu\ncat x\n", line)));
  EXPECT_FALSE(SetsPathFirst(absl::StrCat(kRequireTools, "\ncat x\n")));
  EXPECT_FALSE(SetsPathFirst(absl::StrCat(kSetPath, "\n", kRequireTools)));
  EXPECT_FALSE(SetsPathFirst("set -eu\n"));
  EXPECT_FALSE(SetsPathFirst(""));
}

// The reading finds a command a script adds, wherever it stands.
TEST(HostScriptCommands, FindsACommandWhereverItStands) {
  std::set<std::string> applets = {"cat", "grep"};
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
  std::set<std::string> applets = {"cat"};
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
  std::set<std::string> applets = {"cat", "grep"};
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
}  // namespace dcfs::testonly
