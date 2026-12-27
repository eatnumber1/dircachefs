// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/one_copy_checks.h"

#include <cstddef>
#include <iterator>
#include <optional>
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
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/module_file.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/followup_rows.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/sbom/pins.h"
#include "tools/sbom/sbom.h"

namespace dcfs {
namespace {

constexpr Rule kRule("docs/rules/style/one-copy-of-each-library.md");
constexpr std::string_view kLibraries = "tools/repo_shape_libraries.txt";
constexpr std::string_view kExceptions = "tools/repo_shape_one_copy.txt";
constexpr std::string_view kShippedDeps = "dcfs/shipped_deps.txt";
constexpr std::string_view kModule = "MODULE.bazel";
constexpr std::string_view kModuleLock = "MODULE.bazel.lock";
constexpr std::string_view kPins = "tools/sbom/pins.json";
constexpr std::string_view kSources = "tools/sbom/debian_sources.tsv";
constexpr std::string_view kToolchain = "tools/sbom/toolchain_files.txt";

// The packages of the NFS rootfs and of the guests.
constexpr std::string_view kDebLocks[] = {
    "third_party/debian/debs.lock",
    "third_party/debian/trixie_guest.lock",
    "third_party/debian/trixie_host.lock",
    "third_party/debian/trixie_python.lock",
    "third_party/debian/trixie_xfstests.lock",
    "third_party/debian/trixie_xfstests_build.lock",
};

// The library of a provider that supplies none.
constexpr std::string_view kNoLibrary = "-";

constexpr size_t kFields = 4;  // of a row of either list

std::string_view TextOf(const SourceTree &tree, std::string_view path) {
  return tree.Text(path).value_or("");
}

size_t WordCount(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(text, ' ', absl::SkipEmpty());
  return words.size();
}

// The pins of the tree.
struct Providers {
  absl::btree_set<std::string> names;
  // Those without sources of their own, and what each is: a stub, for a
  // repository that an overlay names and nothing uses, or an overlay, which
  // lays build files over the sources of another pin.
  absl::btree_map<std::string, std::string_view> sourceless;
};

// What stops the check: the pins at `path` can't be read.
Refusal Unreadable(std::string_view path, const absl::Status &status) {
  return {Phrase::About(
              path, "cannot be read: ",
              status.ToString(absl::StatusToStringMode::kWithNoExtraData)),
          Phrase("give each module one version, and each pin the entry that "
                 "//tools/sbom:sbom_test asks for"),
          kRule};
}

// Adds the repositories that `calls` make, and the modules that git_override
// takes from their own, which are in no registry and not in the lock file.
void AddRepositories(const std::vector<ModuleCall> &calls,
                     Providers &providers) {
  for (const ModuleCall &call : calls) {
    std::string provider = absl::StrCat("repository:", call.Text("name"));
    if (call.function == "git_override") {
      providers.names.insert(absl::StrCat("module:", call.Text("module_name")));
    } else if (call.function == "http_archive" ||
               call.function == "http_file") {
      providers.names.insert(std::move(provider));
    } else if (call.function == "empty_libraries") {
      providers.names.insert(provider);
      providers.sourceless.emplace(std::move(provider), "a stub");
    } else if (call.function == "llvm_configure") {
      providers.names.insert(provider);
      providers.sourceless.emplace(std::move(provider), "an overlay");
    }
  }
}

// Adds the source packages of the guests' packages. One with two versions is
// two copies.
std::vector<Refusal> AddGuestPackages(const SourceTree &tree,
                                      Providers &providers) {
  std::vector<Refusal> refusals;
  // By the source package and its version, the locks that have it.
  absl::btree_map<std::string,
                  absl::btree_map<std::string, absl::btree_set<std::string>>>
      locks;
  for (std::string_view lock : kDebLocks) {
    absl::StatusOr<std::vector<DebianPackage>> packages =
        ReadDebianPackages(TextOf(tree, lock), TextOf(tree, kSources));
    if (!packages.ok()) {
      refusals.push_back(Unreadable(lock, packages.status()));
      continue;
    }
    for (const DebianPackage &package : *packages) {
      locks[package.source][package.source_version].emplace(BaseName(lock));
    }
  }
  for (const auto &[source, versions] : locks) {
    providers.names.insert(absl::StrCat("rootfs-deb:", source));
    if (versions.size() == 1) continue;
    std::string where = absl::StrJoin(
        versions, "; ", [](std::string *absl_nonnull out, const auto &entry) {
          absl::StrAppend(out, entry.first, " in ",
                          absl::StrJoin(entry.second, ", "));
        });
    refusals.emplace_back(
        Phrase::About("third_party/debian", "has ", source, " at ",
                      versions.size(), " versions (", where, ")"),
        Phrase("move every lock to one version of ", source), kRule);
  }
  return refusals;
}

// Adds every pin of `tree` to `providers`. Returns what is wrong with them,
// after which `providers` may lack some.
std::vector<Refusal> AddProviders(const SourceTree &tree,
                                  Providers &providers) {
  absl::StatusOr<absl::btree_map<std::string, std::string>> modules =
      SelectedVersions(TextOf(tree, kModuleLock));
  if (!modules.ok()) return {Unreadable(kModuleLock, modules.status())};
  for (const auto &[name, version] : *modules) {
    providers.names.insert(absl::StrCat("module:", name));
  }
  absl::StatusOr<std::vector<ModuleCall>> calls =
      ParseModuleFile(TextOf(tree, kModule));
  if (!calls.ok()) return {Unreadable(kModule, calls.status())};
  AddRepositories(*calls, providers);
  absl::StatusOr<std::vector<DebianPackage>> toolchain = ReadDebianPackages(
      ToolchainDebs(TextOf(tree, kToolchain)), TextOf(tree, kSources));
  if (!toolchain.ok()) return {Unreadable(kToolchain, toolchain.status())};
  for (const DebianPackage &package : *toolchain) {
    providers.names.insert(absl::StrCat("toolchain-deb:", package.source));
  }
  absl::StatusOr<Pins> pins = ParsePins(TextOf(tree, kPins));
  if (!pins.ok()) return {Unreadable(kPins, pins.status())};
  for (const auto &[name, pin] : pins->toolchain_runtime) {
    providers.names.insert(absl::StrCat("toolchain:", name));
  }
  return AddGuestPackages(tree, providers);
}

// The rows of the list at `path`, which has the fields that `form` names. A row
// with fewer or more goes to `refusals`.
std::vector<std::vector<std::string>> RowsOf(const SourceTree &tree,
                                             std::string_view path,
                                             std::string_view form,
                                             std::vector<Refusal> &refusals) {
  std::vector<std::vector<std::string>> rows;
  for (std::vector<std::string> &row : TableRows(tree, path)) {
    if (row.size() == kFields) {
      rows.push_back(std::move(row));
      continue;
    }
    refusals.emplace_back(
        Phrase::About(path, "has a row of ", row.size(), " fields, not ",
                      kFields, ": ", absl::StrJoin(row, " | ")),
        Phrase("write the row as `", form, "`"), kRule);
  }
  return rows;
}

// The libraries that a provider supplies, or kNoLibrary, and whether each is
// linked.
using Supplies = absl::btree_map<std::string, bool>;

// What tools/repo_shape_libraries.txt says.
struct LibraryRows {
  absl::btree_map<std::string, Supplies> supplies;
  // The kinds whose providers supply no library unless they have a row.
  absl::btree_set<std::string> without_library;
};

// What is wrong with the row `fields`, by itself.
std::optional<Refusal> LibraryRowDefect(
    const std::vector<std::string> &fields) {
  static const absl::NoDestructor<RE2> kProvider(
      "(?:module|repository|toolchain|toolchain-deb|rootfs-deb):.+");
  constexpr size_t kLeastWords = 3;
  const std::string &provider = fields[0];
  const std::string &library = fields[1];
  const std::string &universe = fields[2];
  if (!RE2::FullMatch(provider, *kProvider)) {
    return Refusal(
        Phrase::About(kLibraries, "has a row for ", provider,
                      ", which is of no known kind"),
        Phrase("write the provider as kind:name; the kinds are module, "
               "repository, toolchain, toolchain-deb and rootfs-deb"),
        kRule);
  }
  if (universe != "linked" && universe != "outside") {
    return Refusal(
        Phrase::About(kLibraries, "has a row for ", provider,
                      " with the universe ", universe,
                      ", which is not linked or outside"),
        Phrase("write linked (linked into or loaded by what we build) or "
               "outside (a host tool, a guest's userland, not used)"),
        kRule);
  }
  if (WordCount(fields.back()) < kLeastWords) {
    return Refusal(
        Phrase::About(kLibraries, "has a row for ", provider,
                      " without a reason of ", kLeastWords, " words or more"),
        Phrase("say in the last field why the provider is ", universe), kRule);
  }
  if (library == kNoLibrary && universe == "linked") {
    return Refusal(Phrase::About(kLibraries, "has a row for ", provider,
                                 ", which is linked and names no library"),
                   Phrase("name the library that the provider supplies"),
                   kRule);
  }
  if (provider.ends_with(":*") && library != kNoLibrary) {
    return Refusal(
        Phrase::About(kLibraries, "has the row ", provider,
                      ", for many providers, with the library ", library),
        Phrase("write - for its library"), kRule);
  }
  return std::nullopt;
}

LibraryRows ReadLibraryRows(const SourceTree &tree,
                            std::vector<Refusal> &refusals) {
  LibraryRows read;
  for (const std::vector<std::string> &row : RowsOf(
           tree, kLibraries, "provider | library | universe | why", refusals)) {
    if (std::optional<Refusal> defect = LibraryRowDefect(row)) {
      refusals.push_back(*std::move(defect));
      continue;
    }
    std::string_view kind = row[0];
    bool is_new = false;
    if (absl::ConsumeSuffix(&kind, ":*")) {
      is_new = read.without_library.emplace(kind).second;
    } else {
      is_new =
          read.supplies[row[0]].try_emplace(row[1], row[2] == "linked").second;
    }
    if (is_new) continue;
    refusals.emplace_back(Phrase::About(kLibraries, "has the row ", row[0],
                                        " | ", row[1], " twice"),
                          Phrase("keep one of the two"), kRule);
  }
  return read;
}

// By library, the providers of it that are linked.
using LinkedCopies = absl::btree_map<std::string, absl::btree_set<std::string>>;

// Adds `provider` to the copies of each library that its rows say it supplies,
// linked. One without sources of its own supplies none.
void AddCopies(const Providers &providers, const std::string &provider,
               const Supplies &supplies, LinkedCopies &copies,
               std::vector<Refusal> &refusals) {
  auto sourceless = providers.sourceless.find(provider);
  for (const auto &[library, is_linked] : supplies) {
    if (library == kNoLibrary) continue;
    if (sourceless != providers.sourceless.end()) {
      refusals.emplace_back(
          Phrase::About(kLibraries, "says that ", provider, " supplies ",
                        library, ", but it is ", sourceless->second,
                        " and has no sources of its own"),
          Phrase("write - for its library"), kRule);
    } else if (is_linked) {
      copies[library].insert(provider);
    }
  }
}

// Holds each provider against its rows, and each row against the providers.
LinkedCopies Classify(const Providers &providers, const LibraryRows &rows,
                      std::vector<Refusal> &refusals) {
  LinkedCopies copies;
  for (const std::string &provider : providers.names) {
    auto supplies = rows.supplies.find(provider);
    if (supplies != rows.supplies.end()) {
      AddCopies(providers, provider, supplies->second, copies, refusals);
    } else if (!rows.without_library.contains(
                   provider.substr(0, provider.find(':')))) {
      refusals.emplace_back(
          Phrase::About(kLibraries, "has no row for ", provider),
          Phrase("add `", provider,
                 " | LIBRARY | linked or outside | WHY`, with - if it "
                 "supplies no library"),
          kRule);
    }
  }
  for (const auto &[provider, unused] : rows.supplies) {
    if (providers.names.contains(provider)) continue;
    refusals.emplace_back(
        Phrase::About(kLibraries, "has a row for ", provider,
                      ", which is no pin (the list only shrinks)"),
        Phrase("take the rows of ", provider, " off"), kRule);
  }
  return copies;
}

// Each repository that the shipped binaries link is a provider that `copies`
// has.
void CheckShippedDeps(const SourceTree &tree, const Providers &providers,
                      const LinkedCopies &copies,
                      std::vector<Refusal> &refusals) {
  for (const std::string &repository : ListedLines(tree, kShippedDeps)) {
    std::string_view name = repository;
    std::string provider;
    if (absl::ConsumePrefix(&name, "+http_archive+") ||
        absl::ConsumePrefix(&name, "+http_file+")) {
      provider = absl::StrCat("repository:", name);
    } else {
      // MODULE+, or MODULE++http_file+NAME: what the module pins itself.
      provider = absl::StrCat("module:", name.substr(0, name.find('+')));
    }
    if (!providers.names.contains(provider)) {
      refusals.emplace_back(
          Phrase::About(kShippedDeps, "names ", repository,
                        ", which is no pin that the check knows"),
          Phrase("pin the repository in MODULE.bazel"), kRule);
    } else if (absl::c_none_of(copies, [&provider](const auto &entry) {
                 return entry.second.contains(provider);
               })) {
      refusals.emplace_back(
          Phrase::About(kLibraries, "does not say that ", provider,
                        " is linked, but the shipped binaries link it (",
                        kShippedDeps, ")"),
          Phrase("write linked in its row, or stop linking it"), kRule);
    }
  }
}

// The steps that have a heading in docs/plan/phases/.
absl::btree_set<std::string> PlanSteps(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kHeading(
      R"((?m)^##+ (\d+(?:\.\d+)?[0-9a-z]*)\s)");
  absl::btree_set<std::string> steps;
  for (const auto &[path, text] : FilesOf(tree, [](std::string_view path) {
         return path.starts_with("docs/plan/phases/") && path.ends_with(".md");
       })) {
    std::string_view rest = text;
    std::string step;
    while (RE2::FindAndConsume(&rest, *kHeading, &step)) steps.insert(step);
  }
  return steps;
}

// The libraries that may have more than one linked provider, with those.
LinkedCopies ReadExceptions(const SourceTree &tree,
                            std::vector<Refusal> &refusals) {
  constexpr size_t kLeastWords = 4;
  Followups followups = ReadFollowups(tree);
  absl::btree_set<std::string> steps = PlanSteps(tree);
  LinkedCopies exceptions;
  for (const std::vector<std::string> &row :
       RowsOf(tree, kExceptions, "library | providers | closed by | reason",
              refusals)) {
    const std::string &library = row[0];
    const std::string &closer = row[2];
    absl::btree_set<std::string> providers =
        absl::StrSplit(row[1], ' ', absl::SkipEmpty());
    if (!exceptions.emplace(library, std::move(providers)).second) {
      refusals.emplace_back(
          Phrase::About(kExceptions, "lists ", library, " twice"),
          Phrase("keep one row for it, with all its providers"), kRule);
      continue;
    }
    if (WordCount(row.back()) < kLeastWords) {
      refusals.emplace_back(
          Phrase::About(kExceptions, "lists ", library, " without a reason of ",
                        kLeastWords, " words or more"),
          Phrase("say in the last field why the second copy exists"), kRule);
    }
    auto followup = followups.rows.find(closer);
    bool is_open = followup != followups.rows.end() &&
                   IsOpenStatus(followup->second.status);
    if (is_open || steps.contains(closer)) continue;
    refusals.emplace_back(
        Phrase::About(kExceptions, "lists ", library, " as closed by ", closer,
                      ", which is no open row and no plan step"),
        Phrase("name the open row of docs/plan/followups/, or the step of "
               "docs/plan/phases/, that removes the copy"),
        kRule);
  }
  return exceptions;
}

// Holds the libraries with more than one linked copy against the exceptions.
void CompareCopies(const LinkedCopies &copies, const LinkedCopies &exceptions,
                   std::vector<Refusal> &refusals) {
  for (const auto &[library, providers] : copies) {
    if (providers.size() == 1) continue;
    auto exception = exceptions.find(library);
    if (exception == exceptions.end()) {
      refusals.emplace_back(
          Phrase::About(kLibraries, "gives ", library, " ", providers.size(),
                        " linked copies (", absl::StrJoin(providers, ", "),
                        "), and no exception allows them"),
          Phrase("keep one provider of ", library, ", or list it in ",
                 kExceptions),
          kRule);
    } else if (exception->second != providers) {
      refusals.emplace_back(
          Phrase::About(kExceptions, "lists ", library, " with ",
                        absl::StrJoin(exception->second, " "),
                        ", but its linked providers are ",
                        absl::StrJoin(providers, " ")),
          Phrase("list those that link it, or remove the copy that is new"),
          kRule);
    }
  }
  for (const auto &[library, unused] : exceptions) {
    auto linked = copies.find(library);
    if (linked != copies.end() && linked->second.size() > 1) continue;
    refusals.emplace_back(
        Phrase::About(kExceptions, "lists ", library,
                      ", which has no second linked copy (the list only "
                      "shrinks)"),
        Phrase("take the row for ", library, " off"), kRule);
  }
}

}  // namespace

std::vector<Refusal> OneCopyOfEachLibrary(const SourceTree &tree) {
  std::vector<std::string_view> inputs = {kLibraries, kExceptions, kShippedDeps,
                                          kModule,    kModuleLock, kPins,
                                          kSources,   kToolchain};
  absl::c_copy(kDebLocks, std::back_inserter(inputs));
  std::vector<Refusal> refusals;
  for (std::string_view path : inputs) {
    if (tree.Text(path).has_value()) continue;
    refusals.emplace_back(
        Phrase::About(path,
                      "is missing, so the copies of a library cannot be "
                      "counted"),
        Phrase("restore it from git"), kRule);
  }
  if (!refusals.empty()) return refusals;
  Providers providers;
  refusals = AddProviders(tree, providers);
  // Without all the pins, each row of a missing one would read as stale.
  if (!refusals.empty()) return refusals;
  LibraryRows rows = ReadLibraryRows(tree, refusals);
  LinkedCopies copies = Classify(providers, rows, refusals);
  CheckShippedDeps(tree, providers, copies, refusals);
  CompareCopies(copies, ReadExceptions(tree, refusals), refusals);
  return refusals;
}

}  // namespace dcfs
