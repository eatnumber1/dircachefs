// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/release/notices.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"
#include "simdjson.h"

namespace dcfs {
namespace {

// The columns of components.txt.
enum Column : std::size_t {
  kSbomName,
  kDisplayName,
  kLinkedRepo,
  kLicence,
  kNote,
  kTexts,
  kColumns
};
constexpr std::size_t kMinimumFence = 3;

std::string_view Trim(std::string_view text) {
  return absl::StripAsciiWhitespace(text);
}

}  // namespace

namespace {
// The comma-separated repositories of a row; `-` is none.
std::vector<std::string> SplitRepos(std::string_view column) {
  std::vector<std::string> repos;
  for (std::string_view repo :
       absl::StrSplit(column, ',', absl::SkipWhitespace())) {
    repo = Trim(repo);
    if (repo != "-") repos.emplace_back(repo);
  }
  return repos;
}
}  // namespace

absl::StatusOr<std::vector<Component>> ParseComponents(std::string_view text) {
  std::vector<Component> components;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = Trim(line);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> columns = absl::StrSplit(line, '|');
    if (columns.size() != kColumns) {
      return absl::InvalidArgumentError(
          absl::StrCat("components.txt: a row has ", columns.size(),
                       " columns, not ", kColumns, ": ", line));
    }
    Component component{
        .sbom_name = std::string(Trim(columns[kSbomName])),
        .display_name = std::string(Trim(columns[kDisplayName])),
        .linked_repos = {},
        .licence = std::string(Trim(columns[kLicence])),
        .note = std::string(Trim(columns[kNote])),
        .texts = {}};
    for (std::string_view name :
         absl::StrSplit(columns[kTexts], ',', absl::SkipWhitespace())) {
      component.texts.emplace_back(Trim(name));
    }
    component.linked_repos = SplitRepos(columns[kLinkedRepo]);
    if (component.sbom_name.empty() || component.display_name.empty() ||
        Trim(columns[kLinkedRepo]).empty()) {
      return absl::InvalidArgumentError(
          absl::StrCat("components.txt: a row lacks its name, display name or "
                       "linked repository: ",
                       line));
    }
    components.push_back(std::move(component));
  }
  return components;
}

absl::StatusOr<absl::flat_hash_map<std::string, std::string>> SbomVersions(
    std::string_view cyclonedx_json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(cyclonedx_json);
  simdjson::dom::element document;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS) {
    return absl::InvalidArgumentError("the SBOM is not JSON");
  }
  simdjson::dom::array components;
  if (document["components"].get(components) != simdjson::SUCCESS) {
    return absl::InvalidArgumentError("the SBOM has no components");
  }
  absl::flat_hash_map<std::string, std::string> versions;
  for (simdjson::dom::element component : components) {
    std::string_view name;
    std::string_view version;
    if (component["name"].get(name) != simdjson::SUCCESS ||
        component["version"].get(version) != simdjson::SUCCESS) {
      return absl::InvalidArgumentError(
          "an SBOM component has no name or no version");
    }
    versions[std::string(name)] = std::string(version);
  }
  return versions;
}

absl::StatusOr<absl::flat_hash_map<std::string, std::string>> LicenceDecls(
    std::string_view licenses_json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(licenses_json);
  simdjson::dom::element document;
  simdjson::dom::object decl;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS ||
      document["decl"].get(decl) != simdjson::SUCCESS) {
    return absl::InvalidArgumentError("licenses.json has no `decl`");
  }
  absl::flat_hash_map<std::string, std::string> decls;
  for (auto field : decl) {
    std::string_view licence;
    if (field.value.get(licence) != simdjson::SUCCESS) {
      return absl::InvalidArgumentError(
          "a `decl` of licenses.json is no string");
    }
    decls[std::string(field.key)] = std::string(licence);
  }
  return decls;
}

absl::StatusOr<absl::flat_hash_map<std::string, std::string>> RepoLicences(
    std::string_view licenses_json) {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> decls =
      LicenceDecls(licenses_json);
  if (!decls.ok()) return decls.status();
  absl::flat_hash_map<std::string, std::string> repos;
  for (auto &[label, licence] : *decls) {
    std::string_view name = label;
    if (absl::ConsumePrefix(&name, "@@")) {
      repos.emplace(std::string(name), std::move(licence));
    }
  }
  return repos;
}

absl::StatusOr<absl::flat_hash_set<std::string>> ExemptRepos(
    std::string_view licenses_json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(licenses_json);
  simdjson::dom::element document;
  simdjson::dom::object exempt;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS ||
      document["exempt"].get(exempt) != simdjson::SUCCESS) {
    return absl::InvalidArgumentError("licenses.json has no `exempt`");
  }
  absl::flat_hash_set<std::string> repos;
  for (auto field : exempt) {
    std::string_view label = field.key;
    // A whole repository (`@@platforms`), not a target or a package of one.
    if (absl::ConsumePrefix(&label, "@@") && !absl::StrContains(label, '/')) {
      repos.emplace(std::string(label));
    }
  }
  return repos;
}

absl::flat_hash_set<std::string> LinkedRepos(std::string_view linked_deps) {
  absl::flat_hash_set<std::string> repos;
  for (std::string_view line : absl::StrSplit(linked_deps, '\n')) {
    line = Trim(line);
    if (!absl::ConsumePrefix(&line, "@@")) continue;
    std::size_t slash = line.find("//");
    if (slash == std::string_view::npos) continue;
    if (slash == 0) {
      // The main repository: ours, except what we carry of others.
      constexpr std::string_view kCarried = "//third_party/";
      if (!absl::StartsWith(line, kCarried)) continue;
      repos.emplace(std::string(line.substr(0, line.find(':'))));
      continue;
    }
    repos.emplace(std::string(line.substr(0, slash)));
  }
  return repos;
}

absl::StatusOr<Sboms> ReadSboms(std::string_view shipped_json,
                                std::string_view testonly_json) {
  Sboms sboms;
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> shipped =
      SbomVersions(shipped_json);
  if (!shipped.ok()) return shipped.status();
  for (auto &[name, version] : *shipped) {
    sboms.shipped_names.insert(name);
    sboms.versions.emplace(name, std::move(version));
  }
  // Second: a name in both keeps the shipped version.
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> testonly =
      SbomVersions(testonly_json);
  if (!testonly.ok()) return testonly.status();
  for (auto &[name, version] : *testonly) {
    sboms.versions.emplace(name, std::move(version));
  }
  return sboms;
}

std::vector<std::string> CheckInputs(const std::vector<Component> &components,
                                     std::string_view linked_deps,
                                     std::string_view licenses_json,
                                     const Sboms &sboms) {
  absl::StatusOr<absl::flat_hash_set<std::string>> exempt =
      ExemptRepos(licenses_json);
  if (!exempt.ok()) return {exempt.status().ToString()};
  return CheckComponents(components, LinkedRepos(linked_deps), *exempt,
                         sboms.shipped_names);
}

std::string Fenced(std::string_view text) {
  std::size_t longest = 0;
  std::size_t run = 0;
  for (char c : text) {
    run = c == '`' ? run + 1 : 0;
    longest = std::max(longest, run);
  }
  std::string fence(std::max(kMinimumFence, longest + 1), '`');
  std::string body(text);
  if (!body.empty() && body.back() != '\n') body.push_back('\n');
  return absl::StrCat(fence, "text\n", body, fence, "\n");
}

namespace {

// The glibc release a Debian version is of: `2.41-12+deb13u6` is `2.41`.
std::string UpstreamVersion(std::string_view debian_version) {
  return std::string(debian_version.substr(0, debian_version.find('-')));
}

}  // namespace

namespace {

// The version that the kernel's FUSE header, if it is in `texts`, gives of
// itself: the protocol's. Else empty.
std::string FuseProtocol(std::string_view texts) {
  static const absl::NoDestructor<RE2> kVersion(
      R"((?ms)^#define FUSE_KERNEL_VERSION (\d+)$)"
      R"(.*^#define FUSE_KERNEL_MINOR_VERSION (\d+)$)");
  std::string major_version;
  std::string minor_version;
  if (!RE2::PartialMatch(texts, *kVersion, &major_version, &minor_version)) {
    return "";
  }
  return absl::StrCat("protocol ", major_version, ".", minor_version);
}

// A component's version: the SBOMs', and for dcfs itself the one place dcfs
// has it. The kernel's FUSE header is fusewire's pin, which is in no SBOM of
// dcfs, and names its version in the component's `texts`.
absl::StatusOr<std::string> VersionOf(const NoticesInput &input,
                                      const Component &component,
                                      std::string_view texts) {
  if (component.sbom_name == "dcfs") return input.dcfs_version;
  auto version = input.versions.find(component.sbom_name);
  if (version == input.versions.end()) {
    std::string protocol = FuseProtocol(texts);
    if (!protocol.empty()) return protocol;
    return absl::NotFoundError(
        absl::StrCat("no version of ", component.sbom_name, " in the SBOMs"));
  }
  return version->second;
}

// Its licence: the row's, else tools/licenses.json's for its repository; the
// note follows.
absl::StatusOr<std::string> LicenceOf(const NoticesInput &input,
                                      const Component &component) {
  std::string licence = component.licence;
  if (licence.empty()) {
    for (const std::string &repo : component.linked_repos) {
      auto declared = input.repo_licences.find(repo);
      if (declared != input.repo_licences.end()) {
        licence = declared->second;
        break;
      }
    }
    if (licence.empty()) {
      return absl::NotFoundError(absl::StrCat(
          "no licence of ", component.sbom_name,
          ": none of its repositories has a decl in tools/licenses.json"));
    }
  }
  if (!component.note.empty()) absl::StrAppend(&licence, "; ", component.note);
  return licence;
}

// The sections of its texts, each in a fence.
absl::StatusOr<std::string> SectionsOf(const NoticesInput &input,
                                       const Component &component) {
  std::string sections;
  for (const std::string &name : component.texts) {
    auto text = input.texts.find(name);
    if (text == input.texts.end()) {
      return absl::NotFoundError(absl::StrCat("the text ", name, " of ",
                                              component.sbom_name,
                                              " was not passed in"));
    }
    absl::StrAppend(&sections, "\n### ", name, "\n\n", Fenced(text->second));
  }
  return sections;
}

}  // namespace

absl::StatusOr<std::string> MakeNotices(const NoticesInput &input) {
  std::string table =
      "| Component | Version | Licence | Text below |\n|---|---|---|---|\n";
  std::string texts;
  for (const Component &component : input.components) {
    absl::StatusOr<std::string> sections = SectionsOf(input, component);
    if (!sections.ok()) return sections.status();
    absl::StatusOr<std::string> version =
        VersionOf(input, component, *sections);
    absl::StatusOr<std::string> licence = LicenceOf(input, component);
    for (const absl::Status &failed : {version.status(), licence.status()}) {
      if (!failed.ok()) return failed;
    }
    absl::StrAppend(&table, "| ", component.display_name, " | ", *version,
                    " | ", *licence, " | ",
                    component.texts.empty()
                        ? std::string("none")
                        : absl::StrJoin(component.texts, ", "),
                    " |\n");
    absl::StrAppend(&texts, *sections);
  }
  auto glibc = input.versions.find("glibc");
  std::string glibc_version =
      glibc == input.versions.end() ? "" : glibc->second;
  std::string head = absl::StrReplaceAll(
      input.head, {{"{{VERSION}}", input.dcfs_version},
                   {"{{TABLE}}", table},
                   {"{{GLIBC}}", glibc_version},
                   {"{{GLIBC_UPSTREAM}}", UpstreamVersion(glibc_version)}});
  return absl::StrCat(head,
                      "\n## Licence texts\n\nVerbatim, from the files of "
                      "the pinned archives named in each heading.\n",
                      texts);
}

std::vector<std::string> CheckComponents(
    const std::vector<Component> &components,
    const absl::flat_hash_set<std::string> &linked_repos,
    const absl::flat_hash_set<std::string> &exempt,
    const absl::flat_hash_set<std::string> &shipped_sbom_names) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> component_repos;
  absl::flat_hash_set<std::string> component_names;
  for (const Component &component : components) {
    component_names.insert(component.sbom_name);
    for (const std::string &repo : component.linked_repos) {
      component_repos.insert(repo);
      if (!linked_repos.contains(repo)) {
        problems.push_back(absl::StrCat(component.sbom_name,
                                        " has notices but its repository ",
                                        repo, " is not in //dcfs:linked_deps"));
      }
    }
  }
  for (const std::string &repo : linked_repos) {
    if (component_repos.contains(repo) || exempt.contains(repo)) continue;
    problems.push_back(absl::StrCat(
        repo,
        " is linked (//dcfs:linked_deps) and carries code but has no "
        "row in components.txt: no notice and no licence text for it"));
  }
  for (const std::string &name : shipped_sbom_names) {
    if (!component_names.contains(name)) {
      problems.push_back(absl::StrCat(
          name, " is in the shipped SBOM but has no row in components.txt"));
    }
  }
  absl::c_sort(problems);
  return problems;
}

}  // namespace dcfs
