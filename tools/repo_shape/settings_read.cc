// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/settings_read.h"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/repo_shape/code_search.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

// The source in the two forms that the readers search. Offsets are the same in
// both.
struct Text {
  std::string_view path;
  std::string literals;  // without the comments
  std::string code;      // without the literals, too
};

class Reads {
 public:
  explicit Reads(const Text &text) : text_(text) {}

  void Add(std::string setting, size_t offset) {
    reads_.push_back(
        {.setting = std::move(setting), .line = LineOf(text_.code, offset)});
  }

  void AddComputed(size_t offset) {
    Add(absl::StrCat(kComputedName, text_.path), offset);
  }

  std::vector<SettingRead> Take() { return std::move(reads_); }

 private:
  const Text &text_;
  std::vector<SettingRead> reads_;
};

// The words that may stand before a FLAGS_ global that a statement uses, where
// a definition has its type.
bool IsStatementWord(std::string_view word) {
  static constexpr std::array<std::string_view, 13> kWords = {
      "return", "delete", "throw",  "case",   "goto", "co_return", "co_yield",
      "else",   "do",     "sizeof", "typeid", "new",  "not"};
  return absl::c_contains(kWords, word);
}

void AddFlags(const Text &text, Reads &reads) {
  static const absl::NoDestructor<RE2> kFlag(
      R"(\bABSL_FLAG\s*\(\s*[^,]+?,\s*(\w+)\s*,)");
  // A type is a word or more, each with its template arguments. The first word
  // is the first group.
  static const absl::NoDestructor<RE2> kGlobal(
      R"((?m)^[ \t]*([\w:]+)(?:<[\w:, ]*>)?(?:[ \t]+[\w:]+(?:<[\w:, ]*>)?)*)"
      R"([ \t]+FLAGS_\w+[ \t]*[=;{])");
  static const absl::NoDestructor<RE2> kGlobalName(R"(\bFLAGS_(\w+)\W*$)");
  std::string code = WithoutDirectives(text.code);
  for (const CodeMatch &flag : MatchesOf(code, *kFlag)) {
    reads.Add(absl::StrCat("flag ", flag.name), flag.begin);
  }
  for (const CodeMatch &global : MatchesOf(code, *kGlobal)) {
    if (IsStatementWord(global.name)) continue;
    std::string_view definition =
        std::string_view(code).substr(global.begin, global.end - global.begin);
    std::string_view name;
    RE2::PartialMatch(definition, *kGlobalName, &name);
    reads.Add(absl::StrCat("flag ", name), global.end);
  }
}

// The names that the source defines as a string literal, with what they hold.
absl::btree_map<std::string_view, std::string_view> DefinedStrings(
    std::string_view literals) {
  static const absl::NoDestructor<RE2> kDefine(
      R"re((?m)^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+"(?:\\.|[^"\\\n])*"[ \t]*$)re");
  static const absl::NoDestructor<RE2> kLiteral(R"re("(.*)")re");
  absl::btree_map<std::string_view, std::string_view> strings;
  for (const CodeMatch &define : MatchesOf(literals, *kDefine)) {
    RE2::PartialMatch(literals.substr(define.begin, define.end - define.begin),
                      *kLiteral, &strings[define.name]);
  }
  return strings;
}

// The macros that stand for getenv or a wrapper of it.
absl::btree_set<std::string_view> GetenvMacros(std::string_view code) {
  static const absl::NoDestructor<RE2> kMacro(
      R"((?m)^[ \t]*#[ \t]*define[ \t]+(\w+)\b(?:[^\n]*\\\n)*[^\n]*)"
      R"(\b(?:\w*[gG]etenv|\w*Get\w*Env(?:Var)?)\b)");
  absl::btree_set<std::string_view> macros;
  for (const CodeMatch &macro : MatchesOf(code, *kMacro)) {
    macros.insert(macro.name);
  }
  return macros;
}

void AddGetenvCalls(const Text &text, Reads &reads) {
  static const absl::NoDestructor<RE2> kCall(R"(\b(\w+)\s*\()");
  static const absl::NoDestructor<RE2> kGetenv(
      R"(\w*[gG]etenv|\w*Get\w*Env(?:Var)?)");
  static const absl::NoDestructor<RE2> kLiteral(
      R"re(^\s*"((?:\\.|[^"\\\n])*)")re");
  static const absl::NoDestructor<RE2> kDefinedName(R"(^\s*(\w+)\s*\))");
  absl::btree_map<std::string_view, std::string_view> strings =
      DefinedStrings(text.literals);
  absl::btree_set<std::string_view> macros = GetenvMacros(text.code);
  for (const CodeMatch &call : MatchesOf(text.code, *kCall)) {
    if (!macros.contains(call.name) && !RE2::FullMatch(call.name, *kGetenv)) {
      continue;
    }
    std::string_view arguments =
        std::string_view(text.literals).substr(call.end);
    std::string_view name;
    if (RE2::PartialMatch(arguments, *kLiteral, &name)) {
      reads.Add(absl::StrCat("env ", name), call.begin);
      continue;
    }
    RE2::PartialMatch(arguments, *kDefinedName, &name);
    auto defined = strings.find(name);
    if (defined == strings.end()) {
      reads.AddComputed(call.begin);
    } else {
      reads.Add(absl::StrCat("env ", defined->second), call.begin);
    }
  }
}

// The reads of the whole environment, and the uses of getenv that are no call.
void AddEnvironment(const Text &text, bool hands_on_environment, Reads &reads) {
  static const absl::NoDestructor<RE2> kEnviron(R"(\b(_*environ)\b)");
  static const absl::NoDestructor<RE2> kGetenv(
      R"(\b(?:__secure_|secure_)?getenv\b\s*(\()?)");
  static const absl::NoDestructor<RE2> kMain(
      R"(\bmain\s*\(\s*[^,()]+,\s*[^,()]+,\s*[^,()]+\)\s*\{)");
  static const absl::NoDestructor<RE2> kProc(
      R"("/proc/(?:self|thread-self|\d+)/environ")");
  bool excused = hands_on_environment;
  for (const CodeMatch &use : MatchesOf(text.code, *kEnviron)) {
    if (excused && use.name == "environ") {
      excused = false;
    } else {
      reads.AddComputed(use.begin);
    }
  }
  for (const CodeMatch &use : MatchesOf(text.code, *kGetenv)) {
    if (use.name.empty()) reads.AddComputed(use.begin);
  }
  for (const CodeMatch &main : MatchesOf(text.code, *kMain)) {
    reads.AddComputed(main.begin);
  }
  for (const CodeMatch &path : MatchesOf(text.literals, *kProc)) {
    reads.AddComputed(path.begin);
  }
}

struct Body {
  size_t begin = 0;
  size_t end = 0;

  bool Holds(const CodeMatch &match) const {
    return begin < match.begin && match.begin < end;
  }
};

// The bodies of the definitions of `function`. `calls` are the names in `code`
// that a parenthesis follows. After a declaration or a call, a `;` comes before
// the next brace.
std::vector<Body> BodiesOf(std::string_view code,
                           const std::vector<CodeMatch> &calls,
                           std::string_view function) {
  std::vector<Body> bodies;
  for (const CodeMatch &call : calls) {
    if (call.name != function) continue;
    size_t open = code.find_first_of("{;", call.end);
    if (open == std::string_view::npos || code[open] == ';') continue;
    std::optional<size_t> close = ClosingOffset(code, open, '{', '}');
    if (close.has_value()) bodies.push_back({.begin = open, .end = *close});
  }
  return bodies;
}

// The names of `calls` that the source defines: a definition starts its line,
// and what a function holds is indented.
absl::btree_set<std::string_view> DefinedNames(
    std::string_view code, const std::vector<CodeMatch> &calls) {
  absl::btree_set<std::string_view> names;
  for (const CodeMatch &call : calls) {
    size_t newline = code.substr(0, call.begin).rfind('\n');
    size_t line = newline == std::string_view::npos ? 0 : newline + 1;
    if (!absl::StrContains(" \t#}/", code[line])) names.insert(call.name);
  }
  return names;
}

// The bodies of `parser` and of each function of the source that it calls, by
// itself or through another: a parser cut into parts still reads its settings.
std::vector<Body> ParserBodies(std::string_view code, std::string_view parser) {
  static const absl::NoDestructor<RE2> kCall(R"(\b([A-Za-z_]\w*)\s*\()");
  std::vector<CodeMatch> calls = MatchesOf(code, *kCall);
  absl::btree_set<std::string_view> unread = DefinedNames(code, calls);
  std::vector<Body> bodies = BodiesOf(code, calls, parser);
  unread.erase(parser);
  for (size_t i = 0; i < bodies.size(); ++i) {
    Body body = bodies[i];
    for (const CodeMatch &call : calls) {
      if (!body.Holds(call) || unread.erase(call.name) == 0) continue;
      absl::c_copy(BodiesOf(code, calls, call.name),
                   std::back_inserter(bodies));
    }
  }
  return bodies;
}

// What mount(8) says to its helper that is no setting: a request to remount,
// the word for the absence of `ro`, and an option that is read only to refuse
// it, or to pass over it on a remount.
bool IsMountsOwnWord(std::string_view name) {
  return name == "remount" || name == "rw" || name == "allow_other";
}

struct Parser {
  std::string_view function;
  std::string_view kind;  // what comes before the name in a setting
  const RE2 &comparison;
  bool sees_mounts_words = false;
};

// mount(8)'s flags are options as they are, and dcfs may read them to make its
// mount stricter (russ, 2026-12-21).
void AddParsedNames(const Text &text, Reads &reads) {
  static const absl::NoDestructor<RE2> kName(R"re(\bname\s*==\s*"(\w+)")re");
  static const absl::NoDestructor<RE2> kOption(
      R"re(\boption\s*==\s*"(\w+)")re");
  static const absl::NoDestructor<RE2> kShort(
      R"((?:\bcase|\bflag\s*==)\s*'(\w)')");
  static const absl::NoDestructor<RE2> kLong(
      R"re(\b(?:name|arg)\s*==\s*"(-[\w-]+)")re");
  for (const Parser &parser :
       std::initializer_list<Parser>{{.function = "SplitHelperOptionsImpl",
                                      .kind = "option ",
                                      .comparison = *kName},
                                     {.function = "SplitHelperOptionsImpl",
                                      .kind = "option ",
                                      .comparison = *kOption,
                                      .sees_mounts_words = true},
                                     {.function = "GenericFlagRequest",
                                      .kind = "option ",
                                      .comparison = *kOption},
                                     {.function = "ParseHelperArgsImpl",
                                      .kind = "arg mount.dcfs -",
                                      .comparison = *kShort},
                                     {.function = "ParseHelperArgsImpl",
                                      .kind = "arg mount.dcfs ",
                                      .comparison = *kLong},
                                     {.function = "ParseUmountArgs",
                                      .kind = "arg umount.fuse.dcfs -",
                                      .comparison = *kShort},
                                     {.function = "ParseUmountArgs",
                                      .kind = "arg umount.fuse.dcfs ",
                                      .comparison = *kLong},
                                     {.function = "ParseFsckArgs",
                                      .kind = "arg fsck.dcfs -",
                                      .comparison = *kShort},
                                     {.function = "ParseFsckArgs",
                                      .kind = "arg fsck.dcfs ",
                                      .comparison = *kLong},
                                     {.function = "ParseStatsArgs",
                                      .kind = "arg dcfs -",
                                      .comparison = *kShort},
                                     {.function = "ParseStatsArgs",
                                      .kind = "arg dcfs ",
                                      .comparison = *kLong}}) {
    std::vector<Body> bodies = ParserBodies(text.code, parser.function);
    for (const CodeMatch &name : MatchesOf(text.literals, parser.comparison)) {
      if (parser.sees_mounts_words && IsMountsOwnWord(name.name)) continue;
      if (absl::c_none_of(
              bodies, [&name](const Body &body) { return body.Holds(name); })) {
        continue;
      }
      reads.Add(absl::StrCat(parser.kind, name.name), name.begin);
    }
  }
}

// The flags of Abseil that a mount may set.
void AddSettableFlags(const Text &text, Reads &reads) {
  static const absl::NoDestructor<RE2> kList(
      R"(\bkSettableFlags\[\]\s*=\s*\{([^}]*)\})");
  static const absl::NoDestructor<RE2> kName(R"re("(\w+)")re");
  for (const CodeMatch &list : MatchesOf(text.literals, *kList)) {
    for (const CodeMatch &flag : MatchesOf(list.name, *kName)) {
      reads.Add(absl::StrCat("option ", flag.name),
                static_cast<size_t>(flag.name.data() - text.literals.data()));
    }
  }
}

}  // namespace

std::vector<SettingRead> SettingsReadBy(const SourceFile &source,
                                        bool hands_on_environment) {
  Text text = {.path = source.path,
               .literals = WithoutComments(source.text),
               .code = CodeText(source.text)};
  Reads reads(text);
  AddFlags(text, reads);
  AddGetenvCalls(text, reads);
  AddEnvironment(text, hands_on_environment, reads);
  if (IsBelowOneOf(source.path, kProductTops)) {
    AddParsedNames(text, reads);
    AddSettableFlags(text, reads);
  }
  return reads.Take();
}

}  // namespace dcfs
