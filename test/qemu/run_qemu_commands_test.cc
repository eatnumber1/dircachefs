// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every command run-qemu.sh and cov-lcov.sh run by name is an applet that
// //test/qemu:host_tools links (row F1523): their PATH is that directory alone.
// Read from the text: a line's first word, and the one after | & ; && || ( {
// $( then do. Not seen: commands built at run time (QEMU_TIMEOUT), $(( )),
// backticks, the sourced library's commands (its functions are known by
// name). Read wrongly: a here-document's body (lexed as commands), and a case
// with unparenthesised patterns inside a $( ) in double quotes (a junk word,
// a false positive; with (a) patterns it is read). Variables and paths as
// words are the caller's to declare.
// Environment: RUN_QEMU, STRACE_LIB, COV_LCOV, DCFS_HOST_TOOLS (APPLETS).
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

using testing::ElementsAre;
using testing::IsEmpty;

const std::set<std::string_view> &Builtins() {
  static const std::set<std::string_view> words = {
      ":",     ".",      "[",        "echo",  "printf",  "cd",    "pwd",
      "exit",  "return", "set",      "shift", "eval",    "exec",  "export",
      "unset", "read",   "wait",     "kill",  "trap",    "times", "true",
      "false", "test",   "continue", "break", "command", "local"};
  return words;
}

const std::set<std::string_view> &Keywords() {
  static const std::set<std::string_view> words = {
      "if", "then", "elif", "else", "fi", "for", "while", "until",
      "do", "done", "case", "esac", "!",  "{",   "}"};
  return words;
}

bool IsAssignment(std::string_view word) {
  size_t i = 0;
  while (
      i < word.size() &&
      (std::isalnum(static_cast<unsigned char>(word[i])) || word[i] == '_')) {
    ++i;
  }
  return i > 0 && i < word.size() && word[i] == '=' &&
         !std::isdigit(static_cast<unsigned char>(word[0]));
}

bool IsRedirection(std::string_view word) {
  size_t i = 0;
  while (i < word.size() && std::isdigit(static_cast<unsigned char>(word[i])))
    ++i;
  return i < word.size() && (word[i] == '<' || word[i] == '>');
}

// A token of the script: a word (as written, quotes and all) or one operator.
struct Token {
  std::string text;
  bool word;
  bool cont = false;  // A word that goes on after a $( ) with no blank.
};

// Lexes `script` into words and operators. Single-quoted text and comments
// are skipped whole; a "$(" inside double quotes or a word opens a command
// whose words are lexed as the script's own.
std::vector<Token> Lex(std::string_view script) {
  std::vector<Token> tokens;
  std::string word;
  // What encloses the position: 'd' double quotes, 'b' ${ }, '(' a $( or (.
  std::string stack;
  bool glue_next = false;  // The text right after a $( ) is its word's.
  bool glued = false;
  auto flush = [&] {
    if (!word.empty()) tokens.push_back({word, true, glued});
    word.clear();
    glued = false;
  };
  auto op = [&](std::string text) {
    flush();
    tokens.push_back({std::move(text), false});
  };
  for (size_t i = 0; i < script.size(); ++i) {
    const char c = script[i];
    const bool in_dq = !stack.empty() && stack.back() == 'd';
    // In double quotes or in ${ }, blanks and operators are text.
    const bool literal =
        !stack.empty() && (stack.back() == 'd' || stack.back() == 'b');
    const char next = i + 1 < script.size() ? script[i + 1] : '\0';
    if (word.empty() && glue_next) {
      glued = literal ||
              std::string_view(" \t\n()|&;").find(c) == std::string_view::npos;
      glue_next = false;
    }
    if (c == '\\' && next == '\n') {
      flush();
      ++i;
      continue;
    }
    if (c == '\\') {
      word += c;
      if (i + 1 < script.size()) word += script[++i];
      continue;
    }
    if (!in_dq && c == '\'') {
      word += c;
      for (++i; i < script.size() && script[i] != '\''; ++i) word += script[i];
      word += '\'';
      continue;
    }
    if (c == '"') {
      word += c;
      if (in_dq) {
        stack.pop_back();
      } else {
        stack += 'd';
      }
      continue;
    }
    if (c == '$' && next == '(') {
      if (i + 2 < script.size() && script[i + 2] == '(') {
        // $(( )): arithmetic, not looked into.
        int depth = 0;
        for (i += 1; i < script.size(); ++i) {
          depth += script[i] == '(';
          depth -= script[i] == ')';
          if (depth == 0) break;
        }
        word += "$((..))";
        continue;
      }
      word += "$(";
      op(literal ? "d$(" : "$(");
      stack += '$';
      ++i;
      continue;
    }
    if (c == '$' && next == '{') {
      word += "${";
      stack += 'b';
      ++i;
      continue;
    }
    if (c == '}' && !stack.empty() && stack.back() == 'b') {
      word += c;
      stack.pop_back();
      continue;
    }
    if (literal) {
      word += c;
      continue;
    }
    if (c == '#' && word.empty()) {
      while (i < script.size() && script[i] != '\n') ++i;
      op("\n");
      continue;
    }
    if (c == '(' || c == ')') {
      const bool closes_subst =
          c == ')' && !stack.empty() && stack.back() == '$';
      if (c == ')' && !stack.empty() &&
          (stack.back() == '(' || stack.back() == '$')) {
        stack.pop_back();
      }
      if (c == '(') stack += '(';
      op(std::string(1, c));
      glue_next = closes_subst;
      continue;
    }
    if (c == '&' && !word.empty() &&
        (word.back() == '>' || word.back() == '<')) {
      word += c;  // 2>&1
      continue;
    }
    if (c == '|' || c == '&' || c == ';') {
      std::string text(1, c);
      if (next == c) {
        text += c;
        ++i;
      }
      op(text);
      continue;
    }
    if (c == '\n') {
      op("\n");
      continue;
    }
    if (c == ' ' || c == '\t') {
      flush();
      continue;
    }
    word += c;
  }
  flush();
  return tokens;
}

// The names `script` defines as functions: `name() {`.
std::set<std::string> Functions(std::string_view script) {
  const std::vector<Token> tokens = Lex(script);
  std::set<std::string> functions;
  for (size_t i = 0; i + 2 < tokens.size(); ++i) {
    if (tokens[i].word && tokens[i + 1].text == "(" &&
        tokens[i + 2].text == ")") {
      functions.insert(tokens[i].text);
    }
  }
  return functions;
}

// The command words of `script` that are none of: an applet in `applets`, a
// shell builtin or keyword, a function the script defines, a variable's or a
// path.
std::vector<std::string> UnknownCommands(std::string_view script,
                                         const std::set<std::string> &applets,
                                         std::set<std::string> functions = {}) {
  const std::vector<Token> tokens = Lex(script);
  const std::set<std::string> defined = Functions(script);
  functions.insert(defined.begin(), defined.end());
  std::vector<std::string> unknown;
  bool command = true;       // The next word starts a command.
  bool skip_target = false;  // The next word is a redirection's file.
  bool wrapped = false;      // After exec or command: its own command follows.
  // What each open ( $( or case is: 'p' a parenthesis, 's' a $( ), 'S' the
  // $( ) in an assignment's value; of a case, 'w' before its `in`, 'c'
  // reading patterns, 'a' in an arm's commands.
  std::string open;
  bool assign_word = false;  // The word being read is NAME=value.
  bool pending = false;      // A command is due when that word ends.
  auto in_patterns = [&] { return !open.empty() && open.back() == 'c'; };
  for (size_t i = 0; i < tokens.size(); ++i) {
    const Token &t = tokens[i];
    if (t.word && t.cont) continue;  // The rest of a word with a $( ) in it.
    if (t.word) {
      if (pending) command = true;  // After NAME=...$( )... comes a command.
      pending = assign_word = false;
    } else if (t.text != "$(" && t.text != "d$(" && t.text != ")") {
      pending = false;
    }
    if (!t.word) {
      if (t.text == "(" && in_patterns()) {
        command = false;  // case $y in (a): the pattern's own paren.
      } else if (t.text == "(" || t.text == "$(" || t.text == "d$(") {
        open += t.text == "(" ? 'p' : assign_word ? 'S' : 's';
        command = true;
      } else if (t.text == ")") {
        if (in_patterns()) {
          open.back() = 'a';
          command = true;
        } else if (!open.empty() && std::string_view("psS").find(open.back()) !=
                                        std::string_view::npos) {
          pending = open.back() == 'S';
          // A later $( ) in the same word is the assignment's too.
          assign_word = pending;
          // After f( ) the { follows.
          command = open.back() == 'p' && i > 0 && tokens[i - 1].text == "(";
          open.pop_back();
        }
      } else if (t.text == ";;") {
        if (!open.empty() && open.back() == 'a') open.back() = 'c';
        command = false;
      } else {  // A newline, ; | & && ||: a pattern list goes on.
        command = !in_patterns();
      }
      continue;
    }
    if (skip_target) {
      skip_target = false;
      continue;
    }
    if (IsRedirection(t.text)) {
      skip_target =
          t.text.find_first_not_of("0123456789") != std::string::npos &&
          t.text.find_first_not_of("0123456789<>") == std::string::npos;
      continue;
    }
    if (!command) {
      if (t.text == "esac" && !open.empty() &&
          std::string_view("wca").find(open.back()) != std::string_view::npos) {
        open.pop_back();  // The last arm's ;; opened another pattern.
      } else if (t.text == "in" && !open.empty() && open.back() == 'w') {
        open.back() = 'c';
      }
      continue;
    }
    if (wrapped && t.text[0] == '-') continue;  // command -v: its options.
    wrapped = false;
    if (IsAssignment(t.text)) {
      assign_word = true;
      continue;
    }
    if (Keywords().contains(t.text)) {
      if (t.text == "case") {
        open += 'w';
        command = false;
      } else if (t.text == "esac") {
        if (!open.empty()) open.pop_back();
        command = false;
      } else if (t.text == "for") {
        command = false;  // Its words are arguments, to the do.
      } else {
        command = t.text != "fi" && t.text != "done" && t.text != "}";
      }
      continue;
    }
    wrapped = command = t.text == "exec" || t.text == "command";
    const char first = t.text[0];
    if (first == '$' || first == '"' || first == '\'' || first == '/' ||
        first == '.' || t.text.find('/') != std::string::npos) {
      continue;
    }
    if (Builtins().contains(t.text) || functions.contains(t.text) ||
        applets.contains(t.text)) {
      continue;
    }
    unknown.push_back(t.text);
  }
  return unknown;
}

std::string ReadFile(const char *path) {
  std::ifstream in(path);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

std::set<std::string> Applets() {
  std::set<std::string> names;
  for (std::string_view line :
       absl::StrSplit(ReadFile(std::getenv("DCFS_HOST_TOOLS")), '\n')) {
    if (!line.empty()) names.emplace(line);
  }
  return names;
}

TEST(RunQemuCommands, EveryCommandOfTheScriptIsAnApplet) {
  const std::set<std::string> applets = Applets();
  ASSERT_TRUE(applets.contains("awk"));
  // The script sources the budget library, whose functions it then calls.
  EXPECT_THAT(UnknownCommands(ReadFile(std::getenv("RUN_QEMU")), applets,
                              Functions(ReadFile(std::getenv("STRACE_LIB")))),
              IsEmpty());
}

// What run-qemu.sh runs by path under its PATH: cov-lcov.sh (a shell script),
// and the guests' tools, the LLVM tools and the flight checks (binaries).
TEST(RunQemuCommands, EveryCommandOfTheCoverageScriptIsAnApplet) {
  EXPECT_THAT(UnknownCommands(ReadFile(std::getenv("COV_LCOV")), Applets()),
              IsEmpty());
}

// The reading finds a command a script adds, wherever it stands.
TEST(RunQemuCommands, FindsACommandWhereverItStands) {
  const std::set<std::string> applets = {"cat", "grep"};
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

// ... and passes what is not a command.
TEST(RunQemuCommands, PassesWhatIsNotACommandWord) {
  const std::set<std::string> applets = {"cat", "grep"};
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
