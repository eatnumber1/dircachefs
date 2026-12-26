// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/tidy_output.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kCustomPrefix = "custom-";
constexpr std::string_view kStyleDirectory = "/_style/";
constexpr std::string_view kTidySuffix = ".tidy.txt";
constexpr std::string_view kParseSuffix = ".parse.txt";
constexpr std::string_view kHeaderRule =
    "docs/rules/google/cpp-self-contained-headers.md";

// The two lines under a diagnostic, less the line number and the `|`.
struct Printed {
  std::string source;
  std::string carets;
};

// Reads one output. clang-tidy prints the source line under the first
// diagnostic of a location only: `printed_` keeps it for the later ones.
class OutputReader {
 public:
  explicit OutputReader(std::string_view text)
      : lines_(absl::StrSplit(text, '\n')) {}

  TidyOutput Read() {
    for (size_t number = 0; number < lines_.size(); ++number) {
      ReadLine(number);
    }
    return std::move(output_);
  }

 private:
  using Location = std::tuple<std::string, int, int>;

  void ReadLine(size_t number) {
    static const absl::NoDestructor<RE2> kDiagnostic(
        R"(([^\s:][^:]*):(\d+):(\d+): (?:warning|error): (.*) \[([^\]]+)\])");
    static const absl::NoDestructor<RE2> kFailure(
        ": (?:fatal )?error: |^Error while processing|"
        R"(\[clang-tidy-config[,\]])");
    std::string_view line = lines_[number];
    StyleFinding found;
    std::string checks;
    if (!RE2::FullMatch(line, *kDiagnostic, &found.file, &found.line,
                        &found.column, &found.message, &checks)) {
      if (RE2::PartialMatch(line, *kFailure)) {
        output_.failures.emplace_back(line);
      }
      return;
    }
    Location location(found.file, found.line, found.column);
    found.file = WorkspacePath(found.file);
    if (found.file.starts_with('/')) {
      // Under no exec root WorkspacePath knows: dropped as not ours, it would
      // make a tool that ran report nothing.
      output_.failures.emplace_back(line);
      return;
    }
    std::optional<Printed> printed = PrintedAt(number, std::move(location));
    for (std::string_view check : absl::StrSplit(checks, ',')) {
      if (check != "-warnings-as-errors") {
        output_.findings.push_back(FindingOf(check, found, printed));
      }
    }
  }

  std::optional<Printed> PrintedAt(size_t number, Location location) {
    static const absl::NoDestructor<RE2> kSource(R"(\s*\d+ \|(.*))");
    static const absl::NoDestructor<RE2> kCarets(R"(\s*\|(.*))");
    Printed printed;
    if (number + 1 < lines_.size() &&
        RE2::FullMatch(lines_[number + 1], *kSource, &printed.source)) {
      if (number + 2 < lines_.size()) {
        RE2::FullMatch(lines_[number + 2], *kCarets, &printed.carets);
      }
      printed_.insert_or_assign(std::move(location), printed);
      return printed;
    }
    auto kept = printed_.find(location);
    return kept == printed_.end() ? std::nullopt
                                  : std::optional<Printed>(kept->second);
  }

  // `found` as the finding of `check`.
  static StyleFinding FindingOf(std::string_view check, StyleFinding found,
                                const std::optional<Printed> &printed) {
    found.rule = check;
    if (!absl::ConsumePrefix(&check, kCustomPrefix)) {
      return found;
    }
    found.rule = absl::StrReplaceAll(check, {{"-", "_"}});
    std::string_view source =
        printed.has_value() ? std::string_view(printed->source) : "";
    if (found.rule == kFunctionRule) {
      found.message = absl::StrCat(found.message, ":", source);
    } else if (found.rule == kDoorCallRule) {
      found.message = source;
    } else if (found.rule == kUnorderedRule) {
      found.message =
          WalkedTable(source, printed.has_value()
                                  ? std::string_view(printed->carets)
                                  : "");
    } else {
      found.message.clear();
    }
    return found;
  }

  std::vector<std::string_view> lines_;
  absl::flat_hash_map<Location, Printed> printed_;
  TidyOutput output_;
};

// The status that ends the output of a parse, if it does.
std::optional<int> ParseStatus(std::span<const std::string_view> lines) {
  static const absl::NoDestructor<RE2> kStatus(R"(status: (\d+))");
  std::optional<int> status;
  for (std::string_view line : lines) {
    int value = 0;
    if (RE2::FullMatch(line, *kStatus, &value)) {
      status = value;
    }
  }
  return status;
}

// The first error in a file of ours, if there is one.
std::optional<std::string> OurParseError(
    std::span<const std::string_view> lines) {
  static const absl::NoDestructor<RE2> kError(
      R"(([^\s:][^:]*):(\d+):(\d+): (?:fatal )?error: (.*))");
  for (std::string_view line : lines) {
    std::string file;
    std::string number;
    std::string column;
    std::string message;
    if (RE2::FullMatch(line, *kError, &file, &number, &column, &message) &&
        IsOurs(WorkspacePath(file))) {
      return absl::StrCat(
          WorkspacePath(file), ":", number, ": ", message,
          ": this header does not compile alone; fix: include what the header "
          "uses (what the line says is missing), or declare it; see ",
          kHeaderRule);
    }
  }
  return std::nullopt;
}

}  // namespace

bool IsOurs(std::string_view path) {
  static const absl::NoDestructor<RE2> kOurs(kOurPaths);
  return RE2::PartialMatch(path, *kOurs);
}

std::string WorkspacePath(std::string_view path) {
  constexpr std::string_view kExecRoot = "execroot/_main/";
  // The exec root of a BuildBuddy executor (--config=remote).
  constexpr std::string_view kRemoteExecRoot = "/buildbuddy-execroot/";
  size_t root = path.find(kExecRoot);
  if (root != std::string_view::npos) {
    path.remove_prefix(root + kExecRoot.size());
  } else {
    absl::ConsumePrefix(&path, kRemoteExecRoot);
  }
  absl::ConsumePrefix(&path, "./");
  return std::string(path);
}

TidyOutput ParseTidyOutput(std::string_view text) {
  return OutputReader(text).Read();
}

std::string WalkedTable(std::string_view source, std::string_view carets) {
  static const absl::NoDestructor<RE2> kTable(
      R"([*&(]*([A-Za-z_]\w*(?:(?:\.|->|::)[A-Za-z_]\w*)*)(\(\))?)");
  static const absl::NoDestructor<RE2> kBegin(R"((.*)(?:\.|->)c?r?begin)");
  size_t at = carets.find('^');
  if (at == std::string_view::npos || at > source.size()) {
    return "?";
  }
  std::string_view expression = source.substr(at);
  std::string name;
  std::string call;
  if (!RE2::Consume(&expression, *kTable, &name, &call)) {
    return "?";
  }
  std::string table;
  if (!call.empty() && RE2::FullMatch(name, *kBegin, &table)) {
    return table;
  }
  return absl::StrCat(name, call);
}

std::string ParsedHeader(std::string_view path) {
  size_t directory = path.find(kStyleDirectory);
  if (directory != std::string_view::npos) {
    path.remove_prefix(directory + kStyleDirectory.size());
  }
  size_t target = path.find('/');
  if (target != std::string_view::npos) {
    path.remove_prefix(target + 1);
  }
  absl::ConsumeSuffix(&path, kParseSuffix);
  return WorkspacePath(path);
}

std::vector<std::string> HeaderFailures(std::string_view text,
                                        std::string_view header) {
  static const absl::NoDestructor<RE2> kAnyError(
      R"((?:\S.*?)?:? ?(?:fatal )?error: .*)");
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  std::optional<int> status = ParseStatus(lines);
  if (!status.has_value()) {
    return {absl::StrCat(
        header,
        ": the parse of this header left no status, so the compiler did not "
        "run to its end; fix: run the style lint again, and if it stays, "
        "read the output of its StyleParse action")};
  }
  if (*status == 0) {
    return {};
  }
  std::optional<std::string> ours = OurParseError(lines);
  if (ours.has_value()) {
    return {*std::move(ours)};
  }
  auto error = absl::c_find_if(lines, [](std::string_view line) {
    return RE2::FullMatch(line, *kAnyError);
  });
  if (error != lines.end()) {
    return {absl::StrCat(
        header, ": the parse of this header failed: ", *error,
        "; fix: include what the header uses, in the order it needs, or the "
        "flag of the style lint is wrong; see ",
        kHeaderRule)};
  }
  return {absl::StrCat(header, ": the parse of this header ended with status ",
                       *status,
                       " and no error line; fix: read the output of its "
                       "StyleParse action")};
}

std::string ReportedMacro(const StyleFinding &finding) {
  static const absl::NoDestructor<RE2> kMacro(R"(macro '(\w+)')");
  std::string name;
  if (finding.rule == kMacroUsageRule) {
    RE2::PartialMatch(finding.message, *kMacro, &name);
  }
  return name;
}

absl::btree_set<std::string> AnalysedFiles(
    std::span<const std::string> outputs) {
  absl::btree_set<std::string> files;
  for (const std::string &output : outputs) {
    std::string path = WorkspacePath(output);
    std::string_view rest = path;
    size_t directory = rest.find(kStyleDirectory);
    if (directory == std::string_view::npos ||
        !absl::ConsumeSuffix(&rest, kTidySuffix)) {
      continue;
    }
    rest.remove_prefix(directory + kStyleDirectory.size());
    size_t target = rest.find('/');
    if (target != std::string_view::npos) {
      files.insert(absl::StrCat("*", rest.substr(0, target)));
      files.emplace(rest.substr(target + 1));
    }
  }
  return files;
}

}  // namespace dcfs
