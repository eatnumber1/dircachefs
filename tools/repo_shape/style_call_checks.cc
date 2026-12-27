// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/style_call_checks.h"

#include <cstddef>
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
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/refusal.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

constexpr Rule kStyleRule("docs/rules/style/structural-style-checks.md");
constexpr std::string_view kUncovered = "tools/repo_shape_style_uncovered.txt";
constexpr std::string_view kUnjudged = "tools/repo_shape_style_unjudged.txt";
constexpr std::string_view kTestBuild = "tools/BUILD.bazel";
constexpr std::string_view kStyleCall = "style_findings_here";

constexpr std::string_view kCOnly = "C sources only";
constexpr std::string_view kCarried = "carried third-party code";
constexpr std::string_view kFixtures = "known-bad fixtures";

using Names = absl::btree_set<std::string>;

// The rows of a list, each a word and what follows it.
absl::btree_map<std::string, std::string> Reasons(const SourceTree &tree,
                                                  std::string_view list) {
  absl::btree_map<std::string, std::string> reasons;
  for (const std::string &line : ListedLines(tree, list)) {
    std::pair<std::string, std::string> row =
        absl::StrSplit(line, absl::MaxSplits(' ', 1));
    reasons[row.first] = absl::StripAsciiWhitespace(row.second);
  }
  return reasons;
}

// What is wrong with `reason`, a sentence that has to name a follow-up row, or
// empty.
std::string WhyNoGap(const SourceTree &tree, std::string_view reason) {
  static const absl::NoDestructor<RE2> kRow(R"(\b(F\d+)\b)");
  std::string row;
  if (!RE2::PartialMatch(reason, *kRow)) return "names no follow-up row";
  while (RE2::FindAndConsume(&reason, *kRow, &row)) {
    if (!tree.IsFile(absl::StrCat("docs/plan/followups/", row, ".tsv"))) {
      return absl::StrCat("names ", row,
                          ", which is no file of docs/plan/followups/");
    }
  }
  return "";
}

// The names that the calls in `node` call, by which the file `file` loads them.
Names CalledNames(const StarlarkNode &node, const StarlarkNode &file) {
  absl::btree_map<std::string_view, std::string_view> aliases;
  for (const StarlarkNode *load : CallsOf(file, "load")) {
    for (const StarlarkNode &argument : load->children) {
      if (argument.kind != StarlarkKind::kKeyword) continue;
      aliases[argument.text] = argument.children.front().text;
    }
  }
  Names names;
  for (const StarlarkNode *call : NodesOfKind(node, StarlarkKind::kCall)) {
    auto alias = aliases.find(CalledName(*call));
    names.emplace(alias == aliases.end() ? CalledName(*call) : alias->second);
  }
  return names;
}

// Whether one of `names` is of a C++ rule or of a macro among `macros`.
bool DeclaresCxx(const Names &names, const Names &macros) {
  return absl::c_any_of(names, [&macros](std::string_view name) {
    return name.ends_with("cc_library") || name.ends_with("cc_binary") ||
           name.ends_with("cc_test") || macros.contains(name);
  });
}

// The macros of the .bzl files `files` that declare a C++ target.
Names CxxMacros(const std::vector<StarlarkNode> &files) {
  absl::btree_map<std::string, Names> calls;
  for (const StarlarkNode &file : files) {
    for (const StarlarkNode &statement : file.children) {
      if (statement.kind != StarlarkKind::kDef) continue;
      calls[statement.text].merge(CalledNames(statement, file));
    }
  }
  Names macros;
  size_t before = 0;
  do {
    before = macros.size();
    for (const auto &[macro, names] : calls) {
      if (DeclaresCxx(names, macros)) macros.insert(macro);
    }
  } while (macros.size() > before);
  return macros;
}

// The packages whose findings //tools:style_checks_test reads.
struct ReadPackages {
  Names args;  // by its arguments
  Names data;  // by its data
};

// The packages that the strings of the argument `name` of `test` name.
Names PackagesOf(const StarlarkNode &test, std::string_view name) {
  static const absl::NoDestructor<RE2> kFindings(
      R"((?:\$\(rootpaths? )?(?://([^:)]*))?:style_findings\)?)");
  Names packages;
  const StarlarkNode *list = KeywordArgument(test, name);
  if (list == nullptr) return packages;
  for (const StarlarkNode *item : NodesOfKind(*list, StarlarkKind::kString)) {
    std::string package;
    if (!RE2::FullMatch(item->text, *kFindings, &package)) continue;
    packages.insert(package.empty() ? "tools" : package);
  }
  return packages;
}

std::optional<ReadPackages> PackagesOfTest(const StarlarkNode &build) {
  for (const StarlarkNode *call : NodesOfKind(build, StarlarkKind::kCall)) {
    const StarlarkNode *name = KeywordArgument(*call, "name");
    if (name != nullptr && name->text == "style_checks_test") {
      return ReadPackages{.args = PackagesOf(*call, "args"),
                          .data = PackagesOf(*call, "data")};
    }
  }
  return std::nullopt;
}

// Our C++ files by their packages: neither carried unmodified nor a row of
// tools/third_party_files.txt that is not ours.
absl::btree_map<std::string, std::vector<std::string>> OwnCxxFiles(
    const SourceTree &tree) {
  constexpr size_t kProvenance = 3;
  Names others = UnmodifiedCopies(tree);
  for (const std::vector<std::string> &row :
       TableRows(tree, "tools/third_party_files.txt")) {
    bool is_ours =
        row.size() > kProvenance && row[kProvenance].starts_with("ours");
    if (!is_ours) others.insert(row.front());
  }
  absl::btree_map<std::string, std::vector<std::string>> files;
  for (const auto &[path, unused] : tree.files()) {
    if (!IsCxxFile(path) || others.contains(path)) continue;
    files[std::string(NearestPackage(tree, path).value_or(""))].push_back(path);
  }
  return files;
}

class StyleCalls {
 public:
  explicit StyleCalls(const SourceTree &tree)
      : tree_(tree), own_files_(OwnCxxFiles(tree)) {}

  std::vector<Refusal> Judge() && {
    absl::btree_set<std::string> carried = UnmodifiedCopies(tree_);
    std::vector<StarlarkNode> macros;
    absl::btree_map<std::string, StarlarkNode> builds;
    for (const auto &[path, text] :
         FilesOf(tree_, [&carried](std::string_view path) {
           return !carried.contains(path) &&
                  (path.ends_with(".bzl") || BaseName(path) == "BUILD.bazel");
         })) {
      absl::StatusOr<StarlarkNode> file = ParseStarlark(text);
      if (!file.ok()) {
        RefuseUnread(path, file.status());
      } else if (path.ends_with(".bzl")) {
        macros.push_back(*std::move(file));
      } else {
        builds.emplace(path, *std::move(file));
      }
    }
    cxx_macros_ = CxxMacros(macros);
    for (const auto &[path, file] : builds) JudgeBuild(path, file);
    for (const auto &[path, unused] : uncovered_) {
      if (tree_.IsFile(path)) continue;
      Refuse(kUncovered, Phrase("take the entry off"), "lists ", path,
             ", which is not a build file of the tree");
    }
    auto tools = builds.find(kTestBuild);
    std::optional<ReadPackages> read;
    if (tools != builds.end()) read = PackagesOfTest(tools->second);
    if (read.has_value()) {
      JudgeTest(*read);
    } else if (!with_call_.empty()) {
      Refuse(kTestBuild, Phrase("restore the test"),
             "has no //tools:style_checks_test that can be read, so nothing "
             "says which packages it reads");
    }
    JudgeScope(read.value_or(ReadPackages()).args);
    return std::move(refusals_);
  }

 private:
  template <typename... Rest>
  void Refuse(std::string_view path, const Phrase &fix, Literal what,
              const Rest &...rest) {
    refusals_.emplace_back(Phrase::About(path, what, rest...), fix, kStyleRule);
  }

  void RefuseUnread(std::string_view path, const absl::Status &error) {
    Refuse(path, Phrase("make it valid Starlark"),
           "does not parse, so its C++ targets cannot be read: ",
           error.ToString(absl::StatusToStringMode::kWithNoExtraData));
  }

  void JudgeBuild(const std::string &path, const StarlarkNode &file) {
    bool declares_cxx = DeclaresCxx(CalledNames(file, file), cxx_macros_);
    auto is_call = [](const StarlarkNode &statement) {
      return statement.kind == StarlarkKind::kCall &&
             CalledName(statement) == kStyleCall;
    };
    auto calls = absl::c_count_if(file.children, is_call);
    if (calls > 0) {
      with_call_.emplace(NearestPackage(tree_, path).value_or(""));
    }
    auto listed = uncovered_.find(path);
    if (listed != uncovered_.end()) {
      JudgeUncovered(path, listed->second, declares_cxx, calls > 0);
    } else if (calls > 1 || (calls == 1 && !is_call(file.children.back()))) {
      Refuse(path, Phrase("move the call to the end of the file"),
             "style_findings_here() is not the last statement, so the targets "
             "declared after it get no style checks");
    } else if (declares_cxx && calls == 0) {
      Refuse(path,
             Phrase("end the file with style_findings_here() and add the "
                    "package to //tools:style_checks_test"),
             "declares C++ targets and calls no style_findings_here()");
    }
  }

  // Judges the row of `build` in the list of the files without the call.
  void JudgeUncovered(std::string_view build, std::string_view reason,
                      bool declares_cxx, bool has_call) {
    bool has_no_cxx =
        reason.starts_with(kCOnly) || reason.starts_with(kCarried);
    bool is_of_fixtures = reason.starts_with(kFixtures) &&
                          (build == "tools/style_matchers/BUILD.bazel" ||
                           build == "tools/warnings/BUILD.bazel");
    std::string why =
        has_no_cxx || is_of_fixtures ? "" : WhyNoGap(tree_, reason);
    if (!why.empty()) {
      Refuse(kUncovered,
             Phrase("give one of the reasons that the head of the list has"),
             "lists ", build, " with a reason that ", why);
    }
    if (has_call || !declares_cxx) {
      Refuse(kUncovered, Phrase("take the entry off"), "lists ", build,
             ", which ", has_call ? "has the call" : "declares no C++ target",
             " (the list only shrinks)");
    } else if (has_no_cxx) {
      for (const std::string &file :
           own_files_[std::string(NearestPackage(tree_, build).value_or(""))]) {
        Refuse(kUncovered,
               Phrase("end ", build,
                      " with style_findings_here() and take the entry off"),
               "lists ", build, " as without C++ of ours, but ", file, " is");
      }
    }
  }

  // Compares the packages that the test reads with those that have the call.
  void JudgeTest(const ReadPackages &read) {
    for (const std::string &package : with_call_) {
      if (!read.args.contains(package)) {
        Refuse(absl::StrCat(package, "/BUILD.bazel"),
               Phrase("add //", package,
                      ":style_findings to the data and the args of "
                      "//tools:style_checks_test"),
               "calls style_findings_here(), but //tools:style_checks_test "
               "does not have its style_findings in its args, so no test reads "
               "them");
      } else if (!read.data.contains(package)) {
        Refuse(kTestBuild, Phrase("add it to the data"),
               "//tools:style_checks_test has //", package,
               ":style_findings in its args and not in its data");
      }
    }
    Names all = read.args;
    all.insert(read.data.begin(), read.data.end());
    for (const std::string &package : all) {
      if (with_call_.contains(package)) continue;
      Refuse(kTestBuild,
             Phrase("take it off the data and the args, or add the call"),
             "//tools:style_checks_test reads //", package,
             ":style_findings, which has no call");
    }
  }

  // Judges which of the packages in `read` have C++ on paths that the test does
  // not judge.
  void JudgeScope(const Names &read) {
    absl::btree_map<std::string, std::string> unjudged =
        Reasons(tree_, kUnjudged);
    for (const auto &[package, reason] : unjudged) {
      bool is_other_form = reason.starts_with(kCOnly) ||
                           reason.starts_with(kCarried) ||
                           reason.starts_with(kFixtures);
      std::string why = is_other_form ? "is a form of the other list"
                                      : WhyNoGap(tree_, reason);
      if (!why.empty()) {
        Refuse(kUnjudged, Phrase("name the follow-up row that owns the gap"),
               "lists ", package, " with a reason that ", why);
      }
      if (!read.contains(package) || FilesOutside(package).empty()) {
        Refuse(kUnjudged, Phrase("take the entry off"), "lists ", package,
               ", which has no C++ file outside kOurPaths (the list only "
               "shrinks)");
      }
    }
    for (const std::string &package : with_call_) {
      std::vector<std::string> files = FilesOutside(package);
      if (!read.contains(package) || files.empty() ||
          unjudged.contains(package)) {
        continue;
      }
      Refuse(
          absl::StrCat(package, "/BUILD.bazel"),
          Phrase("widen kOurPaths (tools/style/tidy_output.h, the matchers, "
                 ".clang-tidy), or list the package in ",
                 kUnjudged, " with a follow-up row"),
          "calls style_findings_here(), but kOurPaths drops the findings of ",
          files.size(), " file(s), ", files.front());
    }
  }

  // The C++ of `package`, if it has the call, on paths that are not judged.
  std::vector<std::string> FilesOutside(const std::string &package) const {
    std::vector<std::string> files;
    auto own = own_files_.find(package);
    if (own == own_files_.end() || !with_call_.contains(package)) return files;
    absl::c_remove_copy_if(own->second, std::back_inserter(files), IsOurs);
    return files;
  }

  const SourceTree &tree_;
  absl::btree_map<std::string, std::vector<std::string>> own_files_;
  absl::btree_map<std::string, std::string> uncovered_ =
      Reasons(tree_, kUncovered);
  Names cxx_macros_;
  Names with_call_;  // the packages that call style_findings_here()
  std::vector<Refusal> refusals_;
};

}  // namespace

std::vector<Refusal> StyleFindingsLast(const SourceTree &tree) {
  return StyleCalls(tree).Judge();
}

}  // namespace dcfs
