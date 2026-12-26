// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/banned_symbols.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "dcfs/testonly/glob_match.h"
#include "re2/re2.h"
#include "tools/command_runner.h"

namespace dcfs {
namespace {

// The origin of a symbol that no scanned object references.
constexpr std::string_view kRuntime = "<runtime>";

// The symbols that read the environment. The reason of an allow line for one
// starts with the rows of tools/approved_settings.txt it serves,
// `rows: env TZ; env LOCALTIME -- why`, or with kPassThrough.
constexpr std::array<std::string_view, 6> kEnvironment = {
    "getenv",  "secure_getenv", "__secure_getenv",
    "environ", "__environ",     "_environ"};
constexpr std::string_view kPassThrough =
    "pass-through to a child's exec (russ, 2026-12-22)";

constexpr std::string_view kFix =
    "fix: remove it from our code; a use that does not break the rule "
    "(a syscalls wrapper, startup-only code, a test-only wrapper, a "
    "third-party library) takes an allow line in "
    "tools/banned_symbols.txt saying why, with a `Grows:` trailer "
    "(docs/rules/process/test-weakening.md); a crash symbol in dcfs's "
    "own code needs russ's approval (docs/style.md 1.6b)";

// The names that refer to a symbol, by symbol.
using Referrers = absl::btree_map<std::string, absl::btree_set<std::string>>;

// Adds the line of `words`, the text before its bar, to `list`.
bool AddLine(const std::vector<std::string> &words, std::string_view why,
             DenyList &list) {
  constexpr size_t kPair = 2;
  constexpr size_t kTriple = 3;
  constexpr size_t kWithVia = 5;
  const std::string &kind = words.front();
  if (kind == "ban" && words.size() == kPair) {
    list.bans.push_back({.symbol = words[1], .rule = std::string(why)});
    return true;
  }
  if (kind == "input" && words.size() == kTriple) {
    list.inputs.push_back({.input_class = words[1], .path = words[2]});
    return true;
  }
  bool has_via = words.size() == kWithVia && words[kTriple] == "via";
  if (kind != "allow" || (words.size() != kTriple && !has_via)) return false;
  AllowLine &line = list.allows.emplace_back();
  line.origin = words[1];
  line.symbol = words[2];
  if (has_via) line.via = words.back();
  line.reason = why;
  return true;
}

// The first field of each row of approved_settings.txt.
absl::btree_set<std::string> SettingRows(std::string_view settings) {
  absl::btree_set<std::string> rows;
  for (std::string_view line : absl::StrSplit(settings, '\n')) {
    std::string_view row = *absl::StrSplit(line, absl::ByAnyChar("#|")).begin();
    rows.emplace(absl::StripAsciiWhitespace(row));
  }
  return rows;
}

// What is wrong with `line`, which allows a read of the environment.
void AddRowProblems(const AllowLine &line,
                    const absl::btree_set<std::string> &rows,
                    std::vector<std::string> &problems) {
  static const absl::NoDestructor<RE2> kRows(R"(rows:\s*(.*?)\s*--)");
  std::string_view named;
  RE2::PartialMatch(line.reason, *kRows, &named);
  std::vector<std::string_view> wanted =
      absl::StrSplit(named, ';', absl::SkipWhitespace());
  if (!line.reason.starts_with("rows:") || wanted.empty()) {
    problems.push_back(absl::StrCat(
        "allow ", line.origin, " ", line.symbol,
        " names no approved row; fix: start its reason with `rows: env NAME; "
        "... --` naming the rows of tools/approved_settings.txt it reads"));
    return;
  }
  for (std::string_view untrimmed : wanted) {
    std::string_view row = absl::StripAsciiWhitespace(untrimmed);
    if (row.starts_with("env ") && rows.contains(row)) continue;
    problems.push_back(absl::StrCat(
        "allow ", line.origin, " ", line.symbol, " names `", row,
        "`, which tools/approved_settings.txt has no row for; fix: ask russ "
        "to approve it and add its row, or remove the read"));
  }
}

absl::StatusOr<std::string> Output(CommandRunner &runner,
                                   const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code == 0) return std::move(result.output);
  return InternalErrorBuilder()
         << argv.front() << ": exit " << result.exit_code << "\n"
         << result.output;
}

// The names that `nm` lists with `option` for the file at `path`, without
// their version; with `strong`, only those of strong definitions.
absl::StatusOr<absl::btree_set<std::string>> Names(CommandRunner &runner,
                                                   std::string_view nm,
                                                   std::string_view option,
                                                   std::string_view path,
                                                   bool strong) {
  // nm -P: a name, its type and, for a definition, where it is.
  static const absl::NoDestructor<RE2> kLine(R"((\S+) (\S)(?: .*)?)");
  ASSIGN_OR_RETURN(std::string output,
                   Output(runner, {std::string(nm), "-P", std::string(option),
                                   std::string(path)}));
  absl::btree_set<std::string> names;
  std::string_view name;
  std::string_view type;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!RE2::FullMatch(line, *kLine, &name, &type)) continue;
    if (strong && !absl::StrContains("TDBR", type)) continue;
    names.emplace(name.substr(0, name.find('@')));
  }
  return names;
}

// The symbol that a relocation line of llvm-objdump names (without its addend:
// no symbol has a + or a -), or empty.
std::string RelocatedSymbol(std::string_view line) {
  static const absl::NoDestructor<RE2> kRelocation(R"(\sR_\w+\s+([^\s+-]+))");
  std::string symbol;
  RE2::PartialMatch(line, *kRelocation, &symbol);
  return symbol;
}

// The functions whose code has a relocation against each symbol.
absl::StatusOr<Referrers> CodeReferrers(CommandRunner &runner,
                                        const std::string &objdump,
                                        const std::string &path) {
  static const absl::NoDestructor<RE2> kFunction(R"([0-9a-f]+ <([^>]+)>:)");
  ASSIGN_OR_RETURN(
      std::string output,
      Output(runner, {objdump, "-dr", "--no-show-raw-insn", path}));
  Referrers referrers;
  std::string function;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (RE2::FullMatch(line, *kFunction, &function)) continue;
    std::string symbol = RelocatedSymbol(line);
    if (!symbol.empty()) referrers[symbol].insert(function);
  }
  return referrers;
}

// The sections other than code with a relocation against each symbol: a
// pointer to a function in data.
absl::StatusOr<Referrers> DataReferrers(CommandRunner &runner,
                                        const std::string &objdump,
                                        const std::string &path) {
  static const absl::NoDestructor<RE2> kSection(
      R"(RELOCATION RECORDS FOR \[([^\]]+)\]:)");
  ASSIGN_OR_RETURN(std::string output, Output(runner, {objdump, "-r", path}));
  Referrers referrers;
  std::string section;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (RE2::FullMatch(line, *kSection, &section)) continue;
    std::string symbol = RelocatedSymbol(line);
    if (symbol.empty() || section.starts_with(".text")) continue;
    referrers[symbol].insert(section);
  }
  return referrers;
}

class Checker {
 public:
  Checker(CommandRunner &runner, const ObjectTools &tools, const DenyList &list)
      : runner_(runner), tools_(tools), list_(list) {}

  absl::Status CheckObject(const std::string &path) {
    ASSIGN_OR_RETURN(
        absl::btree_set<std::string> undefined,
        Names(runner_, tools_.nm, "--undefined-only", path, false));
    std::string_view origin = OriginOf(path);
    object_ = path;
    code_.clear();
    data_.clear();
    read_ = false;
    for (const std::string &symbol : undefined) {
      const BanLine *ban = BanOf(symbol);
      if (ban == nullptr) continue;
      referenced_.insert(symbol);
      ASSIGN_OR_RETURN(std::vector<std::string> places,
                       Uncovered(origin, symbol));
      for (std::string_view place : places) {
        report_.problems.push_back(
            absl::StrCat("banned symbol ", symbol, " referenced by ", origin,
                         place, ": ", ban->rule, "; ", kFix));
      }
    }
    return absl::OkStatus();
  }

  // Judges what the binary defines, after its objects.
  absl::Status CheckBinary(std::string_view path) {
    ASSIGN_OR_RETURN(absl::btree_set<std::string> defined,
                     Names(runner_, tools_.nm, "--defined-only", path, false));
    for (const std::string &symbol : defined) {
      const BanLine *ban = BanOf(symbol);
      if (ban == nullptr || referenced_.contains(symbol)) continue;
      // No object references it, so there is no function for a `via`.
      if (UseWholeLines(Matching(kRuntime, symbol))) continue;
      report_.problems.push_back(absl::StrCat(
          "banned symbol ", symbol,
          " is in the linked binary but no scanned object references it "
          "(pulled in by the C or C++ runtime): ",
          ban->rule, "; ", kFix));
    }
    return absl::OkStatus();
  }

  SymbolReport Take() { return std::move(report_); }

 private:
  const BanLine *absl_nullable BanOf(std::string_view symbol) const {
    auto ban = absl::c_find_if(list_.bans, [&](const BanLine &line) {
      return GlobMatches(line.symbol, symbol);
    });
    return ban == list_.bans.end() ? nullptr : &*ban;
  }

  // The indices of the allow lines whose origin and symbol match.
  std::vector<size_t> Matching(std::string_view origin,
                               std::string_view symbol) const {
    std::vector<size_t> lines;
    for (size_t i = 0; i < list_.allows.size(); ++i) {
      const AllowLine &line = list_.allows[i];
      if (GlobMatches(line.origin, origin) &&
          GlobMatches(line.symbol, symbol)) {
        lines.push_back(i);
      }
    }
    return lines;
  }

  // Marks those of `lines` without a `via` as used; returns whether there are
  // any.
  bool UseWholeLines(const std::vector<size_t> &lines) {
    bool any = false;
    for (size_t i : lines) {
      if (list_.allows[i].via.has_value()) continue;
      report_.used.insert(i);
      any = true;
    }
    return any;
  }

  bool UseVia(const std::vector<size_t> &lines, std::string_view function) {
    bool any = false;
    for (size_t i : lines) {
      const std::optional<std::string> &via = list_.allows[i].via;
      if (!via.has_value() || !GlobMatches(*via, function)) continue;
      report_.used.insert(i);
      any = true;
    }
    return any;
  }

  // Where the object references `symbol` with no line that covers it: "" for
  // the object as a whole, or " in FUNCTION" and " from data (SECTION)" where
  // only lines with a `via` match.
  absl::StatusOr<std::vector<std::string>> Uncovered(
      std::string_view origin, const std::string &symbol) {
    std::vector<size_t> lines = Matching(origin, symbol);
    if (lines.empty()) return std::vector<std::string>{""};
    if (UseWholeLines(lines)) return std::vector<std::string>{};
    if (!read_) {
      ASSIGN_OR_RETURN(code_, CodeReferrers(runner_, tools_.objdump, object_));
      ASSIGN_OR_RETURN(data_, DataReferrers(runner_, tools_.objdump, object_));
      read_ = true;
    }
    std::vector<std::string> places;
    for (std::string_view section : data_[symbol]) {
      places.push_back(absl::StrCat(" from data (", section, ")"));
    }
    for (std::string_view function : code_[symbol]) {
      if (UseVia(lines, function)) continue;
      places.push_back(absl::StrCat(" in ", function));
    }
    return places;
  }

  CommandRunner &runner_;
  const ObjectTools &tools_;
  const DenyList &list_;
  absl::btree_set<std::string> referenced_;
  SymbolReport report_;
  // The object being judged, and, once `read_`, who refers to what in it.
  std::string object_;
  bool read_ = false;
  Referrers code_;
  Referrers data_;
};

}  // namespace

absl::StatusOr<DenyList> ParseDenyList(std::string_view text) {
  DenyList list;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line.substr(0, line.find('#')));
    if (line.empty()) continue;
    std::pair<std::string_view, std::string_view> parts =
        absl::StrSplit(line, absl::MaxSplits('|', 1));
    std::string_view why = absl::StripAsciiWhitespace(parts.second);
    std::vector<std::string> words =
        absl::StrSplit(parts.first, ' ', absl::SkipWhitespace());
    if (why.empty() || words.empty() || !AddLine(words, why, list)) {
      return InvalidArgumentErrorBuilder()
             << "not `ban GLOB | rule`, `allow ORIGIN GLOB [via FUNCTION] | "
                "reason` or `input CLASS PATH | reason`: "
             << line;
    }
  }
  return list;
}

std::vector<std::string> SettingsProblems(const DenyList &list,
                                          std::string_view settings) {
  absl::btree_set<std::string> rows = SettingRows(settings);
  std::vector<std::string> problems;
  for (const AllowLine &line : list.allows) {
    if (!absl::c_linear_search(kEnvironment, line.symbol)) continue;
    if (line.reason.starts_with(kPassThrough)) continue;
    AddRowProblems(line, rows, problems);
  }
  absl::btree_set<std::string_view> classes;
  for (const InputLine &line : list.inputs) classes.insert(line.input_class);
  for (std::string_view input_class : classes) {
    if (rows.contains(absl::StrCat("class ", input_class))) continue;
    problems.push_back(absl::StrCat(
        "input class ", input_class,
        " has no class row in tools/approved_settings.txt; fix: add `class ",
        input_class,
        " | russ, DATE (quote) | what` with russ's words, or drop its input "
        "lines"));
  }
  return problems;
}

std::string_view OriginOf(std::string_view path) {
  absl::ConsumePrefix(&path, "external/");
  absl::ConsumePrefix(&path, "../");
  return path;
}

absl::StatusOr<SymbolReport> CheckBannedSymbols(
    CommandRunner &runner, const ObjectTools &tools, std::string_view binary,
    std::span<const std::string> objects, const DenyList &list) {
  Checker checker(runner, tools, list);
  for (const std::string &object : objects) {
    RETURN_IF_ERROR(checker.CheckObject(object));
  }
  RETURN_IF_ERROR(checker.CheckBinary(binary));
  return checker.Take();
}

absl::StatusOr<std::vector<std::string>> UnscannedInputs(
    CommandRunner &runner, const ObjectTools &tools, std::string_view binary,
    std::span<const std::string> archives) {
  static const absl::NoDestructor<RE2> kNeeded(
      R"((?s)NeededLibraries \[\n(.*?)\])");
  ASSIGN_OR_RETURN(absl::btree_set<std::string> linked,
                   Names(runner, tools.nm, "--defined-only", binary, true));
  std::vector<std::string> inputs;
  for (std::string_view archive : archives) {
    ASSIGN_OR_RETURN(absl::btree_set<std::string> names,
                     Names(runner, tools.nm, "--defined-only", archive, true));
    if (absl::c_any_of(names, [&](std::string_view name) {
          return linked.contains(name);
        })) {
      inputs.emplace_back(OriginOf(archive));
    }
  }
  ASSIGN_OR_RETURN(
      std::string output,
      Output(runner, {tools.readobj, "--needed-libs", std::string(binary)}));
  std::string_view needed;
  RE2::PartialMatch(output, *kNeeded, &needed);
  for (std::string_view soname :
       absl::StrSplit(needed, '\n', absl::SkipWhitespace())) {
    inputs.push_back(
        absl::StrCat("needed:", absl::StripAsciiWhitespace(soname)));
  }
  return inputs;
}

std::vector<std::string> InputProblems(std::span<const std::string> inputs,
                                       const DenyList &list) {
  std::vector<std::string> problems;
  for (const std::string &input : inputs) {
    if (absl::c_any_of(list.inputs, [&](const InputLine &line) {
          return GlobMatches(line.path, input);
        })) {
      continue;
    }
    problems.push_back(absl::StrCat(
        input,
        " is linked and in no class; fix: add an `input CLASS GLOB` line to "
        "tools/banned_symbols.txt, with russ's class"));
  }
  for (const InputLine &line : list.inputs) {
    if (absl::c_any_of(inputs, [&](std::string_view input) {
          return GlobMatches(line.path, input);
        })) {
      continue;
    }
    problems.push_back(absl::StrCat("input line ", line.path,
                                    " matches nothing that is linked; fix: "
                                    "delete it"));
  }
  return problems;
}

}  // namespace dcfs
