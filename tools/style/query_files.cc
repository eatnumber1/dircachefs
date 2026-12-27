// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/query_files.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/style/fixtures.h"
#include "tools/style/rule_fixes.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

constexpr std::string_view kOurs = "ours";
// The kinds of diagnostic of kFunctionsFile.
constexpr std::string_view kFunctionKinds[] = {
    "function_with_body", "function_body", "function_bodiless"};

std::string QueryPath(std::string_view name) {
  return absl::StrCat("tools/style_matchers/", name, ".query");
}

enum class TokenKind : uint8_t { kOpen, kClose, kName, kString };

struct Token {
  TokenKind kind = TokenKind::kName;
  std::string_view text;
};

// The end of the string whose quote is at `begin`, or of `text`.
size_t QuotedEnd(std::string_view text, size_t begin) {
  size_t at = begin + 1;
  while (at < text.size() && text[at] != '"') {
    at += text[at] == '\\' ? 2 : 1;
  }
  return std::min(at + 1, text.size());
}

bool IsNameChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The parentheses, names and strings of a command with no comment in it.
std::vector<Token> Tokens(std::string_view text) {
  std::vector<Token> tokens;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = at + 1;
    if (text[at] == '"') {
      end = QuotedEnd(text, at);
      tokens.push_back(
          {.kind = TokenKind::kString, .text = text.substr(at, end - at)});
    } else if (text[at] == '(' || text[at] == ')') {
      tokens.push_back(
          {.kind = text[at] == '(' ? TokenKind::kOpen : TokenKind::kClose,
           .text = text.substr(at, 1)});
    } else if (IsNameChar(text[at])) {
      while (end < text.size() && IsNameChar(text[end])) {
        ++end;
      }
      tokens.push_back(
          {.kind = TokenKind::kName, .text = text.substr(at, end - at)});
    }
    at = end;
  }
  return tokens;
}

// `line` up to a `#` outside a string.
std::string_view WithoutComment(std::string_view line) {
  size_t at = 0;
  while (at < line.size() && line[at] != '#') {
    at = line[at] == '"' ? QuotedEnd(line, at) : at + 1;
  }
  return line.substr(0, at);
}

bool HasOpenParenthesis(std::string_view text) {
  int depth = 0;
  for (const Token &token : Tokens(text)) {
    if (token.kind == TokenKind::kOpen) {
      ++depth;
    } else if (token.kind == TokenKind::kClose) {
      --depth;
    }
  }
  return depth > 0;
}

struct Command {
  std::string word;  // `l` and `m` spelled out
  std::string rest;
};

Command CommandOf(std::string_view text) {
  std::pair<std::string, std::string> split =
      absl::StrSplit(text, absl::MaxSplits(' ', 1));
  if (split.first == "l") {
    split.first = "let";
  } else if (split.first == "m") {
    split.first = "match";
  }
  return {.word = std::move(split.first), .rest = std::move(split.second)};
}

// The commands of a matcher file, each on one line and with no comment.
std::vector<Command> Commands(std::string_view text) {
  std::vector<Command> commands;
  std::string pending;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    absl::StrAppend(&pending, " ", WithoutComment(line));
    if (HasOpenParenthesis(pending)) {
      continue;
    }
    std::string_view command = absl::StripAsciiWhitespace(pending);
    if (!command.empty()) {
      commands.push_back(CommandOf(command));
    }
    pending.clear();
  }
  std::string_view unclosed = absl::StripAsciiWhitespace(pending);
  if (!unclosed.empty()) {
    commands.push_back(CommandOf(unclosed));
  }
  return commands;
}

// What a matcher's text does to the files it reports in.
struct Narrowing {
  bool includes = false;  // some files alone
  bool excludes = false;  // all but some
};

using Lets = absl::flat_hash_map<std::string, Narrowing>;

// The narrowing that the name `token` is by itself. `ours`, the one allowed
// inclusion, is not among `lets`.
Narrowing NarrowingOf(std::string_view token, const Lets &lets) {
  static const absl::NoDestructor<RE2> kLocation(
      R"(is(?:Expansion)?In(?:Main|System|File)\w*)");
  if (RE2::FullMatch(token, *kLocation)) {
    return {.includes = true, .excludes = false};
  }
  auto let = lets.find(token);
  return let == lets.end() ? Narrowing() : let->second;
}

// The narrowing of the matcher `text`, whose `let`s are `lets`. An `unless(`
// turns the sense of what it holds.
Narrowing NarrowingIn(std::string_view text, const Lets &lets) {
  Narrowing all;
  std::vector<bool> negated = {false};  // by open parenthesis
  std::string_view previous;
  for (const Token &token : Tokens(text)) {
    if (token.kind == TokenKind::kOpen) {
      negated.push_back(negated.back() != (previous == "unless"));
    } else if (token.kind == TokenKind::kClose && negated.size() > 1) {
      negated.pop_back();
    }
    previous = token.kind == TokenKind::kName ? token.text : "";
    Narrowing one = NarrowingOf(previous, lets);
    if (negated.back()) {
      std::swap(one.includes, one.excludes);
    }
    all.includes = all.includes || one.includes;
    all.excludes = all.excludes || one.excludes;
  }
  return all;
}

bool SaysOurs(std::string_view text) {
  return absl::c_any_of(Tokens(text), [](const Token &token) {
    return token.kind == TokenKind::kName && token.text == kOurs;
  });
}

// Whether the matcher `name` may have a path filter of its own.
bool HasScopeOfItsOwn(std::string_view name) {
  // door_twin_call reads the Backing* layer's files alone. The location in
  // friend_of_testonly is the befriended class's, not the match's. The rule
  // absent_value_default is for test code alone, by russ's word (F4076).
  return name == kDoorCallRule || name == "friend_of_testonly" ||
         name == "absent_value_default";
}

// Reads the matcher files in the order of clang-query's one session, where a
// `let` is seen by every file that follows.
class PathFilterReader {
 public:
  void Read(std::string_view name, std::string_view text) {
    bool says_ours = false;
    for (const Command &command : Commands(text)) {
      if (command.word == "let") {
        ReadLet(name, command.rest);
      } else if (command.word == "match") {
        if (NarrowingIn(command.rest, lets_).includes &&
            !HasScopeOfItsOwn(name)) {
          problems_.push_back(absl::StrCat(
              QueryPath(name),
              ": a path filter of its own narrows what the matcher reports "
              "in: say `ours`, the trees of kOurPaths"));
        }
        says_ours = says_ours || SaysOurs(command.rest);
      }
    }
    if (!says_ours && name != kDoorCallRule && name != kFunctionsFile) {
      problems_.push_back(absl::StrCat(
          QueryPath(name),
          ": says no `ours`, so it reports in every header of the toolchain; "
          "fix: give its match `ours`, as the other queries do; see ",
          QueryPath(kFunctionsFile)));
    }
  }

  std::vector<std::string> Problems() && {
    std::string filter = absl::StrCat("isExpansionInFileMatching(\"(^|/)",
                                      kOurPaths.substr(1), "\")");
    std::pair<std::string, std::string> wanted(kFunctionsFile, filter);
    if (ours_.size() != 1 || ours_.front() != wanted) {
      problems_.push_back(absl::StrCat(
          QueryPath(kFunctionsFile), ": needs exactly one command `let ours ",
          filter, "`, and no other file may define `ours`"));
    }
    return std::move(problems_);
  }

 private:
  void ReadLet(std::string_view name, std::string_view rest) {
    std::pair<std::string_view, std::string_view> let = absl::StrSplit(
        absl::StripAsciiWhitespace(rest), absl::MaxSplits(' ', 1));
    if (let.first == kOurs) {
      ours_.emplace_back(name, absl::StripAsciiWhitespace(let.second));
    } else {
      lets_.insert_or_assign(let.first, NarrowingIn(let.second, lets_));
    }
  }

  Lets lets_;
  // Each definition of `ours`: the file and its matcher.
  std::vector<std::pair<std::string, std::string>> ours_;
  std::vector<std::string> problems_;
};

// The names of `text`, one a line, less the comments.
std::vector<std::string_view> ListedNames(std::string_view text) {
  std::vector<std::string_view> names;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::string_view name = absl::StripAsciiWhitespace(line);
    if (!name.empty() && !line.starts_with('#')) {
      names.push_back(name);
    }
  }
  return names;
}

// The first group of every match of `pattern` in `text`.
absl::btree_set<std::string> FoundNames(std::string_view text,
                                        const RE2 &pattern) {
  absl::btree_set<std::string> names;
  std::string name;
  while (RE2::FindAndConsume(&text, pattern, &name)) {
    names.insert(name);
  }
  return names;
}

// One custom check: its Name, Query and the names of its Diagnostic.
struct CustomCheck {
  std::string name;
  std::string query;
  std::vector<std::string> bound;
};

// Makes the custom checks of the matcher files.
class CheckMaker {
 public:
  explicit CheckMaker(std::vector<std::string> prelude)
      : prelude_(std::move(prelude)) {}

  void Add(std::string_view name, std::string_view text) {
    bool lists_functions = name == kFunctionsFile;
    std::vector<std::string> lines;
    if (!lists_functions) {
      lines = prelude_;
    }
    bool matches = false;
    for (const Command &command : Commands(text)) {
      if (command.word != "let" && command.word != "match") {
        problems_.push_back(absl::StrCat(
            QueryPath(name), ": the command `", command.word,
            "` is not one a clang-tidy custom check takes; fix: remove it"));
        continue;
      }
      matches = matches || command.word == "match";
      lines.push_back(absl::StrCat(command.word, " ", command.rest));
    }
    if (!matches) {
      problems_.push_back(absl::StrCat(QueryPath(name),
                                       " has no `match` command, so its check "
                                       "would register no matcher"));
      return;
    }
    AddCheck(name, absl::StrJoin(lines, "\n"));
  }

  absl::StatusOr<std::vector<CustomCheck>> Checks() && {
    if (!problems_.empty()) {
      return InvalidArgumentErrorBuilder() << absl::StrJoin(problems_, "\n");
    }
    return std::move(checks_);
  }

 private:
  void AddCheck(std::string_view name, std::string query) {
    static const absl::NoDestructor<RE2> kBind(R"re(\.bind\("(\w+)"\))re");
    absl::btree_set<std::string> bound = FoundNames(query, *kBind);
    std::string_view rule = name;
    std::vector<std::string_view> kinds = {name};
    if (name == kFunctionsFile) {
      rule = kFunctionRule;
      kinds.assign(std::begin(kFunctionKinds), std::end(kFunctionKinds));
    }
    CustomCheck check{.name = absl::StrReplaceAll(rule, {{"_", "-"}}),
                      .query = std::move(query),
                      .bound = {}};
    for (std::string_view kind : kinds) {
      if (bound.contains(kind)) {
        check.bound.emplace_back(kind);
      }
    }
    if (check.bound.empty()) {
      problems_.push_back(absl::StrCat(
          QueryPath(name), " never binds the name ", kinds.front(),
          ", so its check would report nothing; fix: end a match with "
          ".bind(\"",
          kinds.front(), "\")"));
      return;
    }
    checks_.push_back(std::move(check));
  }

  std::vector<std::string> prelude_;
  std::vector<CustomCheck> checks_;
  std::vector<std::string> problems_;
};

void AppendCheck(const CustomCheck &check, std::string &config) {
  absl::StrAppend(&config, "  - Name: ", check.name, "\n    Query: |\n");
  for (std::string_view line : absl::StrSplit(check.query, '\n')) {
    absl::StrAppend(&config, "      ", line, "\n");
  }
  absl::StrAppend(&config, "    Diagnostic:\n");
  for (std::string_view name : check.bound) {
    absl::StrAppend(&config, "      - BindName: ", name,
                    "\n        Message: \"", name,
                    "\"\n        Level: Warning\n");
  }
}

// The `let`s that every matcher file is given.
std::vector<std::string> Prelude(const QueryFiles &queries,
                                 std::string_view libc_names) {
  std::vector<std::string> prelude;
  auto functions = queries.find(kFunctionsFile);
  if (functions != queries.end()) {
    for (const Command &command : Commands(functions->second)) {
      if (command.word == "let") {
        prelude.push_back(absl::StrCat("let ", command.rest));
      }
    }
  }
  std::vector<std::string_view> names = ListedNames(libc_names);
  if (!names.empty()) {
    prelude.push_back(absl::StrCat("let failingLibc hasAnyName(\"",
                                   absl::StrJoin(names, "\", \""), "\")"));
  }
  return prelude;
}

// The names of `using NAME = ...;` in `lines`, as a pattern that finds one.
std::string AliasPattern(std::span<const std::string_view> lines) {
  static const absl::NoDestructor<RE2> kAlias(R"(\busing\s+(\w+)\s*=)");
  std::vector<std::string> aliases;
  for (std::string_view line : lines) {
    std::string alias;
    if (RE2::PartialMatch(line, *kAlias, &alias)) {
      aliases.push_back(alias);
    }
  }
  if (aliases.empty()) {
    return "";
  }
  return absl::StrCat(R"(\b(?:)", absl::StrJoin(aliases, "|"), R"()\b)");
}

// Whether a marked line of the known-bad `fixture` goes through an alias: the
// line itself names it, or one of the few before it (a signature, or a
// declaration of the variable that has the alias type) that is not the alias.
bool MarksAnAlias(std::string_view fixture) {
  constexpr size_t kWindow = 10;
  static const absl::NoDestructor<RE2> kAliasLine(R"(\busing\s+\w+\s*=)");
  std::vector<std::string_view> lines = absl::StrSplit(fixture, '\n');
  std::string pattern = AliasPattern(lines);
  if (pattern.empty()) {
    return false;
  }
  RE2 alias(pattern);
  for (size_t marked = 0; marked < lines.size(); ++marked) {
    if (!MarkedHit(lines[marked]).has_value()) {
      continue;
    }
    if (RE2::PartialMatch(lines[marked], alias)) {
      return true;
    }
    size_t first = marked - std::min(marked, kWindow - 1);
    for (size_t at = first; at < marked; ++at) {
      if (!RE2::PartialMatch(lines[at], *kAliasLine) &&
          RE2::PartialMatch(lines[at], alias)) {
        return true;
      }
    }
  }
  return false;
}

// Whether the matcher file `text` asks for a type and does not say why an
// alias of one cannot matter to it.
bool NeedsAliasFixture(std::string_view text) {
  static const absl::NoDestructor<RE2> kTypeQuestion(
      R"(\b(?:hasType|returns|pointee|hasCanonicalType|)"
      R"(hasUnqualifiedDesugaredType)\()");
  static const absl::NoDestructor<RE2> kReason(R"(#\s*alias:\s*\S.*)");
  bool asks = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (RE2::FullMatch(line, *kReason)) {
      return false;
    }
    asks = asks || (!absl::StripLeadingAsciiWhitespace(line).starts_with('#') &&
                    RE2::PartialMatch(line, *kTypeQuestion));
  }
  return asks;
}

// The comment that begins a matcher file.
std::string_view LeadingComment(std::string_view text) {
  size_t end = std::min(text.find("\nmatch "), text.find("\nlet "));
  return text.substr(0, end);
}

std::string WithFix(std::string_view problem, std::string_view fix) {
  return absl::StrCat(problem, "; fix: ", fix);
}

// The members of `left` that are not in `right`.
std::vector<std::string> Missing(const absl::btree_set<std::string> &left,
                                 const absl::btree_set<std::string> &right) {
  std::vector<std::string> missing;
  for (const std::string &name : left) {
    if (!right.contains(name)) {
      missing.push_back(name);
    }
  }
  return missing;
}

}  // namespace

absl::StatusOr<std::string> TidyConfig(std::string_view tidy_config,
                                       const QueryFiles &queries,
                                       std::string_view libc_names) {
  static const absl::NoDestructor<RE2> kComment(R"((?m)^[ \t]*#[^\n]*\n)");
  static const absl::NoDestructor<RE2> kChecks(
      R"((?m)(^Checks:[^\n]*\n(\s+)-\*,\n))");
  CheckMaker maker(Prelude(queries, libc_names));
  for (const auto &[name, text] : queries) {
    maker.Add(name, text);
  }
  ASSIGN_OR_RETURN(std::vector<CustomCheck> checks, std::move(maker).Checks());
  std::string config(tidy_config);
  RE2::GlobalReplace(&config, *kComment, "");
  if (!RE2::Replace(&config, *kChecks,
                    R"(\1\2custom-*,)"
                    "\n")) {
    return InvalidArgumentErrorBuilder()
           << ".clang-tidy: Checks has no `-*,` line to follow";
  }
  absl::StripTrailingAsciiWhitespace(&config);
  absl::StrAppend(&config, "\n\nCustomChecks:\n");
  for (const CustomCheck &check : checks) {
    AppendCheck(check, config);
  }
  return config;
}

std::vector<std::string> QueryFileProblems(const QueryFiles &queries) {
  // kFunctionsFile is the first by name.
  PathFilterReader filters;
  for (const auto &[name, text] : queries) {
    filters.Read(name, text);
  }
  std::vector<std::string> problems = std::move(filters).Problems();
  std::vector<std::string_view> rules = MatcherRules();
  for (const auto &[name, text] : queries) {
    if (name == kFunctionsFile) {
      continue;
    }
    if (!absl::c_linear_search(rules, name)) {
      problems.push_back(WithFix(
          absl::StrCat(QueryPath(name), " is not in kMatcherFixes"),
          absl::StrCat("add ", name,
                       " to tools/style/rule_fixes.cc, or delete the file")));
    }
    if (!absl::StrContains(LeadingComment(text), "docs/style.md")) {
      problems.push_back(absl::StrCat(QueryPath(name),
                                      ": the leading comment must name the "
                                      "docs/style.md section it enforces"));
    }
  }
  for (std::string_view rule : rules) {
    if (!queries.contains(rule)) {
      problems.push_back(
          WithFix(absl::StrCat(QueryPath(rule), " is missing"),
                  absl::StrCat("write the query file, or remove ", rule,
                               " from tools/style/rule_fixes.cc")));
    }
  }
  return problems;
}

std::vector<std::string> AliasFixtureProblems(
    const QueryFiles &queries,
    const absl::btree_map<std::string, std::string> &fixtures) {
  std::vector<std::string> problems;
  for (const auto &[name, text] : queries) {
    if (name == kFunctionsFile || !NeedsAliasFixture(text)) {
      continue;
    }
    std::string path = absl::StrCat("tools/style_matchers/", name, "_bad.cc");
    auto fixture = fixtures.find(path);
    if (fixture == fixtures.end() || !MarksAnAlias(fixture->second)) {
      problems.push_back(WithFix(
          absl::StrCat(QueryPath(name), " asks for a type, and ", path,
                       " has no `// HIT` line that uses a `using` alias"),
          "add to the fixture an alias of the type (`using Name = ...;`) and "
          "a marked line that goes through it, and make the query read the "
          "canonical type (hasCanonicalType) if it misses; or write "
          "`# alias: WHY` in the query where an alias cannot matter"));
    }
  }
  return problems;
}

std::vector<std::string> TwinListProblems(
    std::string_view twin_query, std::span<const StyleFinding> findings) {
  constexpr std::string_view kFix =
      "make the list of \"::bedrock::syscalls::\" names in "
      "tools/style_matchers/thin_syscall_twin.query name exactly the thin "
      "functions the Backing* functions call; see "
      "docs/rules/style/backing-syscalls-only-in-backing.md";
  static const absl::NoDestructor<RE2> kListed(
      R"re("::bedrock::syscalls::(\w+)")re");
  static const absl::NoDestructor<RE2> kCall(R"(\bsyscalls::(\w+))");
  absl::btree_set<std::string> listed = FoundNames(twin_query, *kListed);
  absl::btree_set<std::string> called;
  for (const StyleFinding &finding : findings) {
    std::string name;
    if (finding.rule == kDoorCallRule &&
        RE2::PartialMatch(finding.message, *kCall, &name)) {
      called.insert(name);
    }
  }
  if (listed.empty() || called.empty()) {
    return {WithFix(
        "thin_syscall_twin.query lists no thin function, or door_twin_call "
        "reports no call in backing_syscalls.{h,cc}",
        kFix)};
  }
  std::vector<std::string> problems;
  for (std::string_view name : Missing(called, listed)) {
    problems.push_back(WithFix(
        absl::StrCat("thin_syscall_twin.query does not list syscalls::", name,
                     ", which a Backing* function calls"),
        kFix));
  }
  for (std::string_view name : Missing(listed, called)) {
    problems.push_back(
        WithFix(absl::StrCat("thin_syscall_twin.query lists syscalls::", name,
                             ", which no Backing* function calls"),
                kFix));
  }
  return problems;
}

std::vector<std::string> RawNameProblems(std::string_view raw_query,
                                         std::string_view names) {
  constexpr std::string_view kFix =
      "make the `let rawLibc` list of tools/style_matchers/raw_syscall.query "
      "and tools/raw_syscalls_names.txt name the same functions, each once; "
      "see docs/rules/style/no-raw-syscalls.md";
  static const absl::NoDestructor<RE2> kList(R"((?m)^let rawLibc (.*)$)");
  static const absl::NoDestructor<RE2> kName(R"re("(\w+)")re");
  std::string list;
  RE2::PartialMatch(raw_query, *kList, &list);
  absl::btree_set<std::string> listed = FoundNames(list, *kName);
  absl::btree_set<std::string> wanted;
  std::vector<std::string> problems;
  for (std::string_view name : ListedNames(names)) {
    if (!wanted.emplace(name).second) {
      problems.push_back(WithFix(
          absl::StrCat("raw_syscalls_names.txt names ", name, " twice"), kFix));
    }
  }
  if (listed.empty() || wanted.empty()) {
    return {
        WithFix("raw_syscall.query has no `let rawLibc` list, or "
                "raw_syscalls_names.txt names nothing",
                kFix)};
  }
  for (std::string_view name : Missing(wanted, listed)) {
    problems.push_back(
        WithFix(absl::StrCat("raw_syscall.query does not list ", name,
                             ", which raw_syscalls_names.txt names"),
                kFix));
  }
  for (std::string_view name : Missing(listed, wanted)) {
    problems.push_back(
        WithFix(absl::StrCat("raw_syscall.query lists ", name,
                             ", which raw_syscalls_names.txt does not name"),
                kFix));
  }
  return problems;
}

}  // namespace dcfs
