// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sbom/sbom.h"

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
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "simdjson.h"
#include "tools/module_file.h"
#include "tools/sbom/pins.h"

namespace dcfs {
namespace {

constexpr std::string_view kPin = "dcfs:pin";
constexpr std::string_view kSeeReadme = "see tools/sbom/README.md";

struct SourceRow {
  std::string_view source;
  std::string_view source_version;
  std::string_view release;
};

// The rows of debian_sources.tsv, by binary package and version without its
// epoch, as a package's file name has it.
using SourceTable =
    absl::flat_hash_map<std::pair<std::string_view, std::string_view>,
                        SourceRow>;

absl::StatusOr<SourceTable> ReadSourceTable(std::string_view sources) {
  constexpr size_t kLeastFields = 4;
  constexpr size_t kSourceVersionField = 3;
  constexpr size_t kReleaseField = 4;
  SourceTable table;
  for (std::string_view line : absl::StrSplit(sources, '\n')) {
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() < kLeastFields) {
      return InvalidArgumentErrorBuilder()
             << "debian_sources.tsv: a row of fewer than four fields: " << line;
    }
    std::string_view version = fields[2];
    version.remove_prefix(version.find(':') + 1);  // 0 without an epoch
    table.insert_or_assign(
        {fields[0], version},
        SourceRow{.source = fields[1],
                  .source_version = fields[kSourceVersionField],
                  .release = fields.size() > kReleaseField
                                 ? fields[kReleaseField]
                                 : "bookworm"});
  }
  return table;
}

// The version of the repository that `call` makes, by the rule its entry in
// pins.json gives: `strip_prefix`, or `url:` and a regular expression.
absl::StatusOr<std::string> RepositoryVersion(const ModuleCall &call,
                                              std::string_view rule) {
  static const absl::NoDestructor<RE2> kPrefixVersion(
      "^.*?-(?:v)?([0-9][^/]*|[0-9a-f]{40}|r[0-9]+)$");
  std::string name = call.Text("name");
  std::string version;
  if (rule == "strip_prefix") {
    std::string prefix = call.Text(rule);
    if (RE2::PartialMatch(prefix, *kPrefixVersion, &version)) return version;
    return InvalidArgumentErrorBuilder()
           << name << ": no version in strip_prefix '" << prefix << "'";
  }
  std::string_view pattern = rule;
  if (!absl::ConsumePrefix(&pattern, "url:")) {
    return InvalidArgumentErrorBuilder()
           << name << ": unknown version rule '" << rule << "'";
  }
  RE2 expression(pattern);
  if (!expression.ok() || expression.NumberOfCapturingGroups() != 1) {
    return InvalidArgumentErrorBuilder()
           << name << ": " << rule
           << " is no regular expression with one group";
  }
  std::vector<std::string> urls;
  for (std::string_view argument : {"urls", "url"}) {
    auto found = call.arguments.find(argument);
    if (found != call.arguments.end()) {
      absl::c_copy(found->second, std::back_inserter(urls));
    }
  }
  for (const std::string &url : urls) {
    if (RE2::PartialMatch(url, expression, &version)) return version;
  }
  return InvalidArgumentErrorBuilder()
         << name << ": " << rule << " matches none of "
         << absl::StrJoin(urls, ", ");
}

// The version of Bazelisk that tools/bazel pins.
absl::StatusOr<std::string> BazeliskVersion(std::string_view bazel_launcher) {
  static const absl::NoDestructor<RE2> kVersion(
      R"re((?m)^BAZELISK_VERSION=v?(\S+)$)re");
  std::string version;
  if (RE2::PartialMatch(bazel_launcher, *kVersion, &version)) return version;
  return InvalidArgumentErrorBuilder()
         << "BAZELISK_VERSION not found in tools/bazel";
}

// The canonical name of the repository of the shipped `pin`, `name`.
std::string RepositoryOf(std::string_view name, const ShippedPin &pin) {
  return pin.http_archive ? absl::StrCat("+http_archive+", name)
                          : absl::StrCat(name, "+");
}

// The shipped modules and archives that `graph` links. Every repository it
// links is shipped or build-only, and every one of those is linked.
absl::StatusOr<std::vector<std::string>> LinkedModules(std::string_view graph,
                                                       const Pins &pins) {
  absl::btree_set<std::string> linked = ExternalRepositories(graph);
  if (linked.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the dependency graph (//dcfs:linked_deps) lists no external "
              "repository";
  }
  absl::btree_set<std::string> known = pins.build_only;
  std::vector<std::string> modules;
  for (const auto &[module, pin] : pins.shipped) {
    known.insert(RepositoryOf(module, pin));
    modules.push_back(module);
  }
  for (const std::string &repository : linked) {
    if (known.contains(repository)) continue;
    return InvalidArgumentErrorBuilder()
           << repository
           << " is linked into the dcfs binaries but has no entry under "
              "'shipped' (or 'build_only') in tools/sbom/pins.json; fix: add "
              "it under 'shipped' or 'build_only' there; "
           << kSeeReadme;
  }
  for (const std::string &repository : known) {
    if (linked.contains(repository)) continue;
    return InvalidArgumentErrorBuilder()
           << absl::StripSuffix(repository, "+")
           << " is listed in tools/sbom/pins.json but //dcfs:linked_deps does "
              "not link it; fix: remove its entry from tools/sbom/pins.json; "
           << kSeeReadme;
  }
  return modules;
}

// The component of `module`, whose version in use is `version`.
absl::StatusOr<SbomComponent> ShippedComponent(std::string_view module,
                                               const ShippedPin &pin,
                                               std::string_view version,
                                               std::string_view label) {
  static const absl::NoDestructor<RE2> kCommit("[0-9a-f]{40}");
  static const absl::NoDestructor<RE2> kGithub(
      R"(https://github\.com/([^/]+/[^/]+))");
  if (pin.version != version) {
    return InvalidArgumentErrorBuilder()
           << module << ": pins.json says version " << pin.version << " but "
           << (pin.http_archive ? "MODULE.bazel has "
                                : "MODULE.bazel.lock resolved ")
           << version << ": update the tag and commit in tools/sbom/pins.json";
  }
  if (!RE2::FullMatch(pin.commit, *kCommit)) {
    return InvalidArgumentErrorBuilder() << module << ": commit '" << pin.commit
                                         << "' is not a 40-digit git hash";
  }
  std::string project;
  if (!RE2::FullMatch(pin.repo, *kGithub, &project)) {
    return InvalidArgumentErrorBuilder()
           << module << ": repo '" << pin.repo << "' is not a github.com URL";
  }
  if (pin.osv != "records" && pin.osv != "no-records") {
    return InvalidArgumentErrorBuilder()
           << module << ": osv must be 'records' or 'no-records'";
  }
  return SbomComponent{
      .name = pin.name,
      .version = std::string(version),
      .purl = absl::StrCat("pkg:github/", project, "@", pin.commit),
      .repository = pin.repo,
      .properties = {{std::string(kPin), std::string(label)},
                     {"dcfs:kind", "code"},
                     {"dcfs:scope", "shipped"},
                     {"dcfs:commit", pin.commit},
                     {"dcfs:tag", pin.tag},
                     {"dcfs:osv-matchable", "true"},
                     {"dcfs:osv-records", pin.osv},
                     {"dcfs:purl-type", "github"}}};
}

// The component of a Debian package. OSV's Debian records are per source
// package. `scope_note` says which part of it is shipped, if any is.
SbomComponent DebianComponent(const DebianPackage &package,
                              std::optional<std::string> scope_note) {
  SbomComponent component{
      .name = package.source,
      .version = package.source_version,
      .purl = absl::StrCat(
          "pkg:deb/debian/", package.source, "@",
          absl::StrReplaceAll(package.source_version, {{":", "%3A"}}),
          "?distro=", package.release),
      .repository = "",
      .properties = {{std::string(kPin), absl::StrCat("deb:", package.binary)},
                     {"dcfs:kind", "code"},
                     {"dcfs:osv-matchable", "true"},
                     {"dcfs:purl-type", "deb"}}};
  if (scope_note.has_value()) {
    component.properties.emplace_back("dcfs:scope", "shipped");
    component.properties.emplace_back("dcfs:scope-note",
                                      *std::move(scope_note));
  }
  return component;
}

// The component of a pin that OSV cannot match: it is listed for the reader.
SbomComponent TestComponent(const TestPin &pin, std::string_view name,
                            std::string_view version, std::string_view label) {
  std::string_view type = pin.purl;
  absl::ConsumePrefix(&type, "pkg:");
  return SbomComponent{
      .name = std::string(name),
      .version = std::string(version),
      .purl = absl::StrCat(pin.purl, "@", version),
      .repository = "",
      .properties = {
          {std::string(kPin), std::string(label)},
          {"dcfs:kind", pin.kind},
          {"dcfs:osv-matchable", "false"},
          {"dcfs:purl-type", std::string(type.substr(0, type.find('/')))}}};
}

// The pins of `calls`: the version of each bazel_dep, and the call that makes
// each repository.
struct ModulePins {
  absl::btree_map<std::string, std::string> modules;
  // The commit of each module that git_override takes from its repository: it
  // is in no registry, so MODULE.bazel.lock does not name it.
  absl::btree_map<std::string, std::string> overrides;
  absl::btree_map<std::string, ModuleCall> repositories;
  std::string llvm_version;
};

// `toolchain` is toolchain_files.txt.
ModulePins PinsOf(const std::vector<ModuleCall> &calls,
                  std::string_view toolchain) {
  static const absl::NoDestructor<RE2> kRelease(
      R"((?m)^LLVM-([0-9.]+)-Linux-X64\.tar\.xz )");
  ModulePins pins;
  RE2::PartialMatch(toolchain, *kRelease, &pins.llvm_version);
  for (const ModuleCall &call : calls) {
    if (call.function == "bazel_dep") {
      pins.modules.insert_or_assign(call.Text("name"), call.Text("version"));
    } else if (call.function == "http_archive" ||
               call.function == "http_file") {
      pins.repositories.insert_or_assign(call.Text("name"), call);
    } else if (call.function == "git_override") {
      pins.overrides.insert_or_assign(call.Text("module_name"),
                                      call.Text("commit"));
    }
  }
  return pins;
}

// The shipped module or archive `name`; `versions` are those of the lockfile.
absl::StatusOr<SbomComponent> LinkedComponent(
    std::string_view name, const ModulePins &module, const Pins &pins,
    const absl::btree_map<std::string, std::string> &versions) {
  const ShippedPin &pin = pins.shipped.at(name);
  if (pin.http_archive) {
    auto call = module.repositories.find(name);
    if (call == module.repositories.end()) {
      return InvalidArgumentErrorBuilder()
             << name
             << ": MODULE.bazel has no such http_archive; fix: remove its "
                "entry from tools/sbom/pins.json; "
             << kSeeReadme;
    }
    ASSIGN_OR_RETURN(std::string version,
                     RepositoryVersion(call->second, "strip_prefix"));
    return ShippedComponent(name, pin, version,
                            absl::StrCat("repository:", name));
  }
  if (pins.bazel_dep.contains(name)) {
    return InvalidArgumentErrorBuilder()
           << name
           << " is shipped: remove it from 'bazel_dep' in "
              "tools/sbom/pins.json; fix: delete that bazel_dep entry; "
           << kSeeReadme;
  }
  auto version = versions.find(name);
  if (version == versions.end()) {
    return InvalidArgumentErrorBuilder()
           << name << ": not selected in MODULE.bazel.lock";
  }
  std::string label = absl::StrCat(
      module.modules.contains(name) ? "bazel_dep:" : "module:", name);
  return ShippedComponent(name, pin, version->second, label);
}

// What the toolchain and the graph link into the binary, by git commit.
absl::StatusOr<std::vector<SbomComponent>> LinkedComponents(
    const PinFiles &files, const ModulePins &module, const Pins &pins,
    std::optional<std::string_view> graph) {
  std::vector<std::string> linked;
  if (graph.has_value()) {
    ASSIGN_OR_RETURN(linked, LinkedModules(*graph, pins));
  } else {
    for (const auto &[name, pin] : pins.shipped) linked.push_back(name);
  }
  absl::btree_map<std::string, std::string> versions;
  ASSIGN_OR_RETURN(versions, SelectedVersions(files.lock));
  for (const auto &[name, commit] : module.overrides) {
    versions.insert_or_assign(name, commit);
  }
  std::vector<SbomComponent> components;
  for (const std::string &name : linked) {
    ASSIGN_OR_RETURN(SbomComponent component,
                     LinkedComponent(name, module, pins, versions));
    components.push_back(std::move(component));
  }
  // libc++, libc++abi, libunwind and compiler-rt's builtins are linked
  // statically, and are no Bazel repository of the graph.
  for (const auto &[name, pin] : pins.toolchain_runtime) {
    if (module.llvm_version.empty()) {
      return InvalidArgumentErrorBuilder()
             << "tools/sbom/toolchain_files.txt has no LLVM release for "
                "'toolchain_runtime'";
    }
    ASSIGN_OR_RETURN(SbomComponent component,
                     ShippedComponent(name, pin, module.llvm_version,
                                      absl::StrCat("toolchain:", name)));
    components.push_back(std::move(component));
  }
  return components;
}

// The modules, repositories and tools that only tests and builds use.
absl::StatusOr<std::vector<SbomComponent>> TestComponents(
    const PinFiles &files, const ModulePins &module, const Pins &pins) {
  std::vector<SbomComponent> components;
  for (const auto &[name, version] : module.modules) {
    if (pins.shipped.contains(name)) continue;
    if (version.empty()) {
      return InvalidArgumentErrorBuilder()
             << "bazel_dep " << name << " has no version in MODULE.bazel";
    }
    auto pin = pins.bazel_dep.find(name);
    if (pin == pins.bazel_dep.end()) {
      return InvalidArgumentErrorBuilder()
             << "bazel_dep " << name
             << ": no entry in tools/sbom/pins.json; fix: add one under "
                "\"bazel_dep\" (purl, kind); "
             << kSeeReadme;
    }
    components.push_back(TestComponent(pin->second, name, version,
                                       absl::StrCat("bazel_dep:", name)));
  }
  for (const auto &[name, call] : module.repositories) {
    if (pins.shipped.contains(name)) continue;
    auto pin = pins.repository.find(name);
    if (pin == pins.repository.end()) {
      return InvalidArgumentErrorBuilder()
             << "repository " << name
             << ": no entry in tools/sbom/pins.json; fix: add one under "
                "\"repository\" (purl, kind, version); "
             << kSeeReadme;
    }
    ASSIGN_OR_RETURN(std::string version,
                     RepositoryVersion(call, pin->second.version));
    std::string_view purl = pin->second.purl;
    components.push_back(
        TestComponent(pin->second, purl.substr(purl.rfind('/') + 1), version,
                      absl::StrCat("repository:", name)));
  }
  auto bazelisk = pins.script.find("bazelisk");
  if (bazelisk == pins.script.end()) {
    return InvalidArgumentErrorBuilder()
           << "bazelisk: no entry in tools/sbom/pins.json; fix: add one under "
              "\"script\" (purl); "
           << kSeeReadme;
  }
  ASSIGN_OR_RETURN(std::string version, BazeliskVersion(files.bazel_launcher));
  components.push_back(
      TestComponent(bazelisk->second, "bazelisk", version, "script:bazelisk"));
  return components;
}

// Refuses two versions of one source package: the guests share one snapshot,
// and OSV judges a source by its version.
absl::Status CheckOneVersion(const std::vector<DebianPackage> &packages) {
  absl::btree_map<std::string_view, std::string_view> versions;
  for (const DebianPackage &package : packages) {
    auto [version, is_new] =
        versions.try_emplace(package.source, package.source_version);
    if (is_new || version->second == package.source_version) continue;
    return InvalidArgumentErrorBuilder()
           << "the guests' packages have " << package.source
           << " at 2 versions, " << version->second << " and "
           << package.source_version
           << "; fix: resolve @bedrock//third_party/debian from one snapshot; "
           << kSeeReadme;
  }
  return absl::OkStatus();
}

// Adds the Debian packages of `files` to the document each belongs in.
absl::Status AddDebianPackages(const PinFiles &files, const Pins &pins,
                               SbomPair &sboms) {
  ASSIGN_OR_RETURN(
      std::vector<DebianPackage> toolchain,
      ReadDebianPackages(ToolchainDebs(files.toolchain), files.sources));
  ASSIGN_OR_RETURN(std::vector<DebianPackage> testonly,
                   ReadDebianPackages(files.debs, files.sources));
  RETURN_IF_ERROR(CheckOneVersion(testonly));
  for (const auto &[binary, note] : pins.shipped_debs) {
    if (absl::c_any_of(toolchain, [&](const DebianPackage &package) {
          return package.binary == binary;
        })) {
      continue;
    }
    return InvalidArgumentErrorBuilder()
           << "pins.json lists " << binary
           << " as a shipped Debian package but "
              "tools/sbom/toolchain_files.txt has none; fix: delete it from "
              "shipped_debs in "
              "tools/sbom/pins.json; "
           << kSeeReadme;
  }
  std::vector<DebianPackage> shipped;
  for (DebianPackage &package : toolchain) {
    auto note = pins.shipped_debs.find(package.binary);
    if (note == pins.shipped_debs.end()) {
      testonly.push_back(std::move(package));
      continue;
    }
    sboms.shipped.components.push_back(DebianComponent(package, note->second));
    shipped.push_back(std::move(package));
  }
  for (const DebianPackage &package : testonly) {
    // The guests' packages hold the sysroot's libc6-dev too: it is shipped.
    if (absl::c_linear_search(shipped, package)) continue;
    sboms.testonly.components.push_back(DebianComponent(package, std::nullopt));
  }
  return absl::OkStatus();
}

// One component for each package: the pins of the others go to the first.
std::vector<SbomComponent> MergeByPurl(std::vector<SbomComponent> components) {
  absl::flat_hash_map<std::string, size_t> first;
  std::vector<SbomComponent> merged;
  for (SbomComponent &component : components) {
    auto [found, is_new] = first.try_emplace(component.purl, merged.size());
    if (is_new) {
      merged.push_back(std::move(component));
    } else {
      merged[found->second].properties.emplace_back(kPin,
                                                    component.Property(kPin));
    }
  }
  return merged;
}

// `text` as a JSON string.
absl::StatusOr<std::string> Quoted(std::string_view text) {
  simdjson::builder::string_builder builder;
  builder.escape_and_append_with_quotes(text);
  std::string_view quoted;
  if (!builder.validate_unicode() ||
      builder.view().get(quoted) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "not UTF-8: " << text;
  }
  return std::string(quoted);
}

absl::StatusOr<std::string> FormatComponent(const SbomComponent &component) {
  std::string text = "    {\n";
  if (!component.repository.empty()) {
    ASSIGN_OR_RETURN(std::string url, Quoted(component.repository));
    absl::StrAppend(&text,
                    "      \"externalReferences\": [\n        {\n"
                    "          \"type\": \"vcs\",\n          \"url\": ",
                    url, "\n        }\n      ],\n");
  }
  std::vector<std::string> properties;
  for (const auto &[name, value] : component.properties) {
    ASSIGN_OR_RETURN(std::string quoted_name, Quoted(name));
    ASSIGN_OR_RETURN(std::string quoted_value, Quoted(value));
    properties.push_back(
        absl::StrCat("        {\n          \"name\": ", quoted_name,
                     ",\n          \"value\": ", quoted_value, "\n        }"));
  }
  ASSIGN_OR_RETURN(std::string name, Quoted(component.name));
  ASSIGN_OR_RETURN(std::string purl, Quoted(component.purl));
  ASSIGN_OR_RETURN(std::string version, Quoted(component.version));
  absl::StrAppend(
      &text, "      \"name\": ", name, ",\n      \"properties\": [\n",
      absl::StrJoin(properties, ",\n"), "\n      ],\n      \"purl\": ", purl,
      ",\n      \"type\": \"library\",\n      \"version\": ", version,
      "\n    }");
  return text;
}

// The string `key` of `object`, which must have it.
absl::StatusOr<std::string> TextOf(const simdjson::dom::element &object,
                                   std::string_view key) {
  std::string_view text;
  if (object.at_key(key).get(text) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "a part of the SBOM has no '" << key << "'";
  }
  return std::string(text);
}

}  // namespace

std::string_view SbomComponent::Property(std::string_view property) const {
  auto found = absl::c_find_if(
      properties, [&](const auto &entry) { return entry.first == property; });
  return found == properties.end() ? std::string_view() : found->second;
}

bool SbomComponent::IsDebian() const { return purl.starts_with("pkg:deb/"); }

absl::StatusOr<std::vector<DebianPackage>> ReadDebianPackages(
    std::string_view debs, std::string_view sources) {
  // Name, version and architecture; an epoch's colon is written %3a.
  static const absl::NoDestructor<RE2> kFile(
      R"(([^_\s]+)_(?:\d+%3a)?([^_\s]+)_[^_\s]+\.deb(?:\s.*)?)");
  ASSIGN_OR_RETURN(SourceTable table, ReadSourceTable(sources));
  std::vector<DebianPackage> packages;
  for (std::string_view line :
       absl::StrSplit(debs, '\n', absl::SkipWhitespace())) {
    std::string binary;
    std::string version;
    if (!RE2::FullMatch(line, *kFile, &binary, &version)) {
      return InvalidArgumentErrorBuilder()
             << "not the name of a Debian package's file: " << line;
    }
    auto row = table.find({binary, version});
    if (row == table.end()) {
      return InvalidArgumentErrorBuilder()
             << line.substr(0, line.find(' '))
             << ": no row in debian_sources.tsv (binary package, source "
                "package, versions); fix: add a row for it to "
                "tools/sbom/debian_sources.tsv; "
             << kSeeReadme;
    }
    packages.push_back(
        DebianPackage{.binary = std::move(binary),
                      .source = std::string(row->second.source),
                      .source_version = std::string(row->second.source_version),
                      .release = std::string(row->second.release)});
  }
  return packages;
}

std::string ToolchainDebs(std::string_view files) {
  std::string debs;
  for (std::string_view line : absl::StrSplit(files, '\n')) {
    if (absl::StrContains(line, ".deb ")) absl::StrAppend(&debs, line, "\n");
  }
  return debs;
}

absl::StatusOr<absl::btree_map<std::string, std::string>> SelectedVersions(
    std::string_view lock) {
  // The lock lists a MODULE.bazel for every version Bazel considered, and a
  // source.json only for the one it selected.
  static const absl::NoDestructor<RE2> kSource(
      "/modules/([^/]+)/([^/]+)/source\\.json$");
  simdjson::dom::parser parser;
  simdjson::padded_string padded(lock);
  simdjson::dom::element document;
  simdjson::dom::object hashes;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS ||
      document.at_key("registryFileHashes").get(hashes) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "MODULE.bazel.lock has no registryFileHashes";
  }
  absl::btree_map<std::string, std::string> versions;
  for (simdjson::dom::key_value_pair entry : hashes) {
    std::string module;
    std::string version;
    if (!RE2::PartialMatch(entry.key, *kSource, &module, &version)) continue;
    if (!versions.try_emplace(module, version).second) {
      return InvalidArgumentErrorBuilder()
             << module << ": two selected versions in MODULE.bazel.lock";
    }
  }
  return versions;
}

absl::btree_set<std::string> ExternalRepositories(std::string_view labels) {
  static const absl::NoDestructor<RE2> kLabel(R"(\s*@@([^/@]+)//.*)");
  absl::btree_set<std::string> repositories;
  for (std::string_view line : absl::StrSplit(labels, '\n')) {
    std::string repository;
    if (RE2::FullMatch(line, *kLabel, &repository)) {
      repositories.insert(std::move(repository));
    }
  }
  return repositories;
}

absl::StatusOr<SbomPair> MakeSboms(const PinFiles &files, const Pins &pins,
                                   std::optional<std::string_view> graph) {
  ASSIGN_OR_RETURN(std::vector<ModuleCall> calls,
                   ParseModuleFile(files.module));
  ModulePins module = PinsOf(calls, files.toolchain);
  SbomPair sboms{.shipped = {.name = "dcfs-shipped", .components = {}},
                 .testonly = {.name = "dcfs-testonly", .components = {}}};
  ASSIGN_OR_RETURN(sboms.shipped.components,
                   LinkedComponents(files, module, pins, graph));
  ASSIGN_OR_RETURN(sboms.testonly.components,
                   TestComponents(files, module, pins));
  RETURN_IF_ERROR(AddDebianPackages(files, pins, sboms));
  sboms.testonly.components = MergeByPurl(std::move(sboms.testonly.components));
  return sboms;
}

absl::btree_set<std::string> CoveredPins(const Sbom &sbom) {
  absl::btree_set<std::string> pins;
  for (const SbomComponent &component : sbom.components) {
    for (const auto &[name, value] : component.properties) {
      if (name == kPin) pins.insert(value);
    }
  }
  return pins;
}

absl::StatusOr<std::string> FormatSbom(const Sbom &sbom) {
  std::vector<std::string> components;
  for (const SbomComponent &component : sbom.components) {
    ASSIGN_OR_RETURN(std::string text, FormatComponent(component));
    components.push_back(std::move(text));
  }
  ASSIGN_OR_RETURN(std::string name, Quoted(sbom.name));
  return absl::StrCat(
      "{\n  \"bomFormat\": \"CycloneDX\",\n  \"components\": [\n",
      absl::StrJoin(components, ",\n"),
      "\n  ],\n  \"metadata\": {\n    \"component\": {\n      \"name\": ", name,
      ",\n      \"type\": \"application\"\n    }\n  },\n"
      "  \"specVersion\": \"1.5\",\n  \"version\": 1\n}\n");
}

absl::StatusOr<Sbom> ParseSbom(std::string_view json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(json);
  simdjson::dom::element document;
  simdjson::dom::array components;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS ||
      document.at_key("components").get(components) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "the SBOM has no components";
  }
  Sbom sbom;
  std::string_view name;
  if (document.at_pointer("/metadata/component/name").get(name) ==
      simdjson::SUCCESS) {
    sbom.name = name;
  }
  for (simdjson::dom::element entry : components) {
    SbomComponent component;
    ASSIGN_OR_RETURN(component.name, TextOf(entry, "name"));
    ASSIGN_OR_RETURN(component.version, TextOf(entry, "version"));
    ASSIGN_OR_RETURN(component.purl, TextOf(entry, "purl"));
    std::string_view url;
    if (entry.at_pointer("/externalReferences/0/url").get(url) ==
        simdjson::SUCCESS) {
      component.repository = url;
    }
    simdjson::dom::array properties;
    if (entry.at_key("properties").get(properties) == simdjson::SUCCESS) {
      for (simdjson::dom::element property : properties) {
        ASSIGN_OR_RETURN(std::string key, TextOf(property, "name"));
        ASSIGN_OR_RETURN(std::string value, TextOf(property, "value"));
        component.properties.emplace_back(std::move(key), std::move(value));
      }
    }
    sbom.components.push_back(std::move(component));
  }
  return sbom;
}

}  // namespace dcfs
