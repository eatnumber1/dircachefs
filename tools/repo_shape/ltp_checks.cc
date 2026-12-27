// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/ltp_checks.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"

namespace dcfs {
namespace {

constexpr std::string_view kOverlay = "third_party/ltp/BUILD.ltp";
constexpr std::string_view kStubPackage = "third_party/ltp/BUILD.bazel";
constexpr std::string_view kReadme = "third_party/ltp/README.md";
constexpr std::string_view kStubLabel =
    "@dircachefs//third_party/ltp:pkg_config";

constexpr Rule kWidthRule("docs/rules/style/bazel-style.md");
constexpr Rule kStubRule("docs/rules/style/cpp-over-shell.md");
constexpr Rule kFactRule("docs/rules/style/comments-are-facts.md");
constexpr Rule kPinRule("docs/rules/style/third-party-by-bazel.md");

// The one call of `function` in `file` whose name is `name`, or null if there
// are more or none.
const StarlarkNode *absl_nullable OnlyTarget(const StarlarkNode &file,
                                             std::string_view function,
                                             std::string_view name) {
  std::vector<const StarlarkNode *absl_nonnull> targets =
      CallsOf(file, function);
  std::erase_if(targets, [name](const StarlarkNode *absl_nonnull target) {
    const StarlarkNode *its_name = KeywordArgument(*target, "name");
    return its_name == nullptr || its_name->text != name;
  });
  return targets.size() == 1 ? targets.front() : nullptr;
}

// The strings of the argument `name` of `call`, or nullopt if it is not a list
// of strings alone.
std::optional<std::vector<std::string>> StringList(const StarlarkNode &call,
                                                   std::string_view name) {
  const StarlarkNode *list = KeywordArgument(call, name);
  if (list == nullptr || list->kind != StarlarkKind::kList) return std::nullopt;
  std::vector<std::string> strings;
  for (const StarlarkNode &item : list->children) {
    if (item.kind != StarlarkKind::kString) return std::nullopt;
    strings.push_back(item.text);
  }
  return strings;
}

// That the stub of `call` is a testonly target of C++ files that are there.
std::vector<Refusal> StubTargetRefusals(const SourceTree &tree,
                                        const StarlarkNode &call) {
  std::vector<Refusal> refusals;
  const StarlarkNode *testonly = KeywordArgument(call, "testonly");
  if (testonly == nullptr ||
      (testonly->text != "1" && testonly->text != "True")) {
    refusals.emplace_back(
        Phrase::About(kStubPackage, "has a pkg_config that is not testonly"),
        Phrase("mark it testonly"), kStubRule);
  }
  std::optional<std::vector<std::string>> sources = StringList(call, "srcs");
  if (!sources.has_value() || sources->empty() ||
      !absl::c_all_of(*sources, [](std::string_view source) {
        return source.ends_with(".cc");
      })) {
    refusals.emplace_back(
        Phrase::About(kStubPackage,
                      "has a pkg_config whose srcs is not a list of .cc files"),
        Phrase("write the list of the .cc files that it compiles"), kStubRule);
    return refusals;
  }
  for (const std::string &source : *sources) {
    std::string path = absl::StrCat("third_party/ltp/", source);
    if (tree.IsFile(path)) continue;
    refusals.emplace_back(
        Phrase::About(path, "is a source of pkg_config and is not there"),
        Phrase("add it"), kStubRule);
  }
  return refusals;
}

std::vector<Refusal> StubRefusals(const SourceTree &tree,
                                  std::string_view text) {
  absl::StatusOr<StarlarkNode> package = ParseStarlark(text);
  if (!package.ok()) {
    return {
        Refusal(Phrase::About(kStubPackage, "does not parse: ",
                              package.status().ToString(
                                  absl::StatusToStringMode::kWithNoExtraData)),
                Phrase("make it valid Starlark"), kStubRule)};
  }
  const StarlarkNode *stub = OnlyTarget(*package, "cc_binary", "pkg_config");
  if (stub == nullptr) {
    return {Refusal(
        Phrase::About(kStubPackage,
                      "does not have one cc_binary named pkg_config"),
        Phrase("make the pkg-config of the configure step a cc_binary of that "
               "name"),
        kStubRule)};
  }
  return StubTargetRefusals(tree, *stub);
}

std::vector<Refusal> ConfigureRefusals(const StarlarkNode &overlay) {
  const StarlarkNode *configure =
      OnlyTarget(overlay, "genrule", "configure_run");
  if (configure == nullptr) {
    return {Refusal(Phrase::About(kOverlay,
                                  "does not have one genrule named "
                                  "configure_run"),
                    Phrase("give the configure step that name"), kPinRule)};
  }
  std::vector<Refusal> refusals;
  std::vector<std::string> tools =
      StringList(*configure, "tools").value_or(std::vector<std::string>());
  if (!absl::c_contains(tools, kStubLabel)) {
    refusals.emplace_back(
        Phrase::About(kOverlay, "has a configure_run whose tools lack ",
                      kStubLabel),
        Phrase("add it to the tools"), kStubRule);
  }
  const StarlarkNode *command = KeywordArgument(*configure, "cmd");
  if (command == nullptr ||
      !absl::StrContains(command->text,
                         absl::StrCat("location ", kStubLabel))) {
    refusals.emplace_back(
        Phrase::About(kOverlay,
                      "has a configure_run whose cmd does not copy its "
                      "pkg-config from $(location ",
                      kStubLabel, ")"),
        Phrase("copy it from the tools into the configure tree"), kStubRule);
  }
  return refusals;
}

std::vector<Refusal> OverlayRefusals(std::string_view text) {
  constexpr size_t kWidth = 80;
  std::vector<Refusal> refusals;
  int number = 0;
  for (std::string_view line : TextLines(text)) {
    ++number;
    if (line.size() <= kWidth) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat(kOverlay, ":", number), "has ", line.size(),
                      " columns, over the limit of 80"),
        Phrase("wrap it to 80 columns"), kWidthRule);
  }
  absl::StatusOr<StarlarkNode> overlay = ParseStarlark(text);
  if (!overlay.ok()) {
    refusals.emplace_back(
        Phrase::About(kOverlay, "does not parse: ",
                      overlay.status().ToString(
                          absl::StatusToStringMode::kWithNoExtraData)),
        Phrase("make it valid Starlark"), kPinRule);
    return refusals;
  }
  absl::c_move(ConfigureRefusals(*overlay), std::back_inserter(refusals));
  return refusals;
}

// That the README says of fcntl15 what fcntl15.c asserts. The parent closes
// only fd[0] before it locks again. In the DUP and OPEN cases both regions can
// be locked then, as POSIX drops both locks at the first close; in the FORK
// case the second stays locked while the child that locked it lives.
std::vector<Refusal> ReadmeRefusals(std::string_view readme) {
  struct Fact {
    std::string_view words;
    std::string_view meaning;
  };
  static constexpr std::array<Fact, 3> kFacts = {{
      {.words = "closes only `fd[0]`",
       .meaning = "that the parent closes only fd[0] before the re-locking"},
      {.words = "re-lockable before `fd[1]` closes",
       .meaning = "that in the DUP and OPEN cases both regions are "
                  "re-lockable before fd[1] closes"},
      {.words = "region two stays locked",
       .meaning = "that in the FORK case region two stays locked"},
  }};
  size_t start = readme.find("fcntl15 (");
  size_t end = readme.find(");", start);
  if (end == std::string_view::npos) {
    return {Refusal(Phrase::About(kReadme, "has no entry `fcntl15 (...);`"),
                    Phrase("add the entry, read from fcntl15.c"), kFactRule)};
  }
  std::vector<Refusal> refusals;
  std::string_view entry = readme.substr(start, end - start);
  for (const Fact &fact : kFacts) {
    if (absl::StrContains(entry, fact.words)) continue;
    refusals.emplace_back(
        Phrase::About(kReadme, "has an entry of fcntl15 that does not say ",
                      fact.meaning),
        Phrase("correct the entry to what fcntl15.c asserts, in the words `",
               fact.words, "`"),
        kFactRule);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> LtpOverlay(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (std::string_view path : {kOverlay, kStubPackage, kReadme}) {
    if (tree.Text(path).has_value()) continue;
    refusals.emplace_back(
        Phrase::About(path,
                      "is not there, so what we add to the Linux Test Project "
                      "cannot be read"),
        Phrase("restore it, or change //tools/repo_shape:ltp_checks to the "
               "new shape"),
        kPinRule);
  }
  if (!refusals.empty()) return refusals;
  refusals = OverlayRefusals(tree.Text(kOverlay).value_or(""));
  absl::c_move(StubRefusals(tree, tree.Text(kStubPackage).value_or("")),
               std::back_inserter(refusals));
  absl::c_move(ReadmeRefusals(tree.Text(kReadme).value_or("")),
               std::back_inserter(refusals));
  return refusals;
}

}  // namespace dcfs
