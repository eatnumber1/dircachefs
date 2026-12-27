// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/python_checks.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/comment_text.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"

namespace dcfs {
namespace {

constexpr Literal kPythonList = "tools/repo_shape_python_files.txt";
constexpr Rule kFreezePython("docs/rules/style/freeze-python.md");
constexpr Rule kPythonStyle("docs/rules/style/python-style.md");

// Adds the py_binary and py_library targets of the build file or the .bzl file
// `file` to `targets`, or to `refusals` that it does not parse.
void AddTargets(const SourceFile &file, absl::btree_set<std::string> &targets,
                std::vector<Refusal> &refusals) {
  absl::StatusOr<StarlarkNode> parsed = ParseStarlark(file.text);
  if (!parsed.ok()) {
    refusals.emplace_back(
        Phrase::About(file.path,
                      "does not parse, so its targets cannot be read: ",
                      parsed.status().ToString(
                          absl::StatusToStringMode::kWithNoExtraData)),
        Phrase("make it valid Starlark"), kFreezePython);
    return;
  }
  std::string_view package = file.path;
  package.remove_suffix(BaseName(package).size());
  if (package.ends_with('/')) package.remove_suffix(1);
  for (const StarlarkNode *call : NodesOfKind(*parsed, StarlarkKind::kCall)) {
    std::string_view rule = CalledName(*call);
    if (rule != "py_binary" && rule != "py_library") continue;
    const StarlarkNode *name = KeywordArgument(*call, "name");
    bool is_named = name != nullptr && name->kind == StarlarkKind::kString;
    targets.insert(is_named ? absl::StrCat("//", package, ":", name->text)
                            : absl::StrCat(file.path, ":", rule));
  }
}

}  // namespace

std::vector<Refusal> PythonFrozen(const SourceTree &tree) {
  if (!tree.Text(kPythonList.view()).has_value()) {
    return {Refusal(Phrase::About(kPythonList.view(),
                                  "is missing, so the Python in the tree was "
                                  "not checked"),
                    Phrase("restore it from git (the list only shrinks)"),
                    kFreezePython)};
  }
  std::vector<Refusal> refusals;
  absl::btree_set<std::string> carried = UnmodifiedCopies(tree);
  absl::btree_set<std::string> found;
  for (const auto &[path, unused] : tree.files()) {
    if (path.ends_with(".py") && !carried.contains(path)) found.insert(path);
  }
  for (const SourceFile &file :
       FilesOf(tree, [&carried](std::string_view path) {
         return !carried.contains(path) &&
                (path.ends_with(".bzl") || BaseName(path) == "BUILD" ||
                 BaseName(path) == "BUILD.bazel");
       })) {
    AddTargets(file, found, refusals);
  }
  absl::btree_set<std::string> listed = ListedLines(tree, kPythonList.view());
  for (const std::string &python : found) {
    if (listed.contains(python)) continue;
    refusals.emplace_back(Phrase::About(python, "is new Python (the list ",
                                        kPythonList.view(), " does not grow)"),
                          Phrase("write it in C++"), kFreezePython);
  }
  for (const std::string &python : listed) {
    if (found.contains(python)) continue;
    refusals.emplace_back(
        Phrase::About(kPythonList.view(), "lists ", python,
                      ", which is gone (the list only shrinks)"),
        Phrase("take that line off"), kFreezePython);
  }
  return refusals;
}

std::vector<Refusal> CodeAfterMain(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kMainBlock(
      R"(^if\s*\(?\s*__name__\s*==\s*["']__main__["'])");
  // What starts a line outside every block, and is not the end of a call
  // or of a string.
  static const absl::NoDestructor<RE2> kStatement(R"re(^[^\s)\]}"'])re");
  std::vector<Refusal> refusals;
  for (const auto &[path, text] : FilesOf(
           tree, [](std::string_view path) { return path.ends_with(".py"); })) {
    std::string with_strings = WithoutCommentsOf(path, text);
    std::string code = CodeOf(path, text);
    std::vector<std::string_view> lines = TextLines(with_strings);
    int number = 0;
    bool is_behind = false;
    for (std::string_view line : TextLines(code)) {
      ++number;
      if (is_behind && RE2::PartialMatch(line, *kStatement)) {
        refusals.emplace_back(
            Phrase::About(absl::StrCat(path, ":", number),
                          "code after the `if __name__ == \"__main__\":` "
                          "block: main() has exited by then, so a test here "
                          "never runs"),
            Phrase("move that block to the end of the file"), kPythonStyle);
        break;
      }
      is_behind =
          is_behind || RE2::PartialMatch(lines[static_cast<size_t>(number) - 1],
                                         *kMainBlock);
    }
  }
  return refusals;
}

}  // namespace dcfs
