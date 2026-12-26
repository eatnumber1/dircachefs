// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/debs_lock.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "simdjson.h"

namespace dcfs {
namespace {

// One fetched package: the line of its file, and the keys it depends on.
struct Deb {
  std::string line;
  std::vector<std::string> depends_on = {};
};

absl::Status JsonError(std::string_view what, simdjson::error_code error) {
  return InvalidArgumentErrorBuilder()
         << what << ": " << simdjson::error_message(error);
}

// The one spelling of a package's name and version. A repository's target_name
// has a dash where `depends_on` and `lock_content` have another character
// ("1-2.5-4-b1", "1:2.5-4+b1").
std::string PackageKey(std::string_view name) {
  std::string key(absl::StripPrefix(name, "/"));
  for (char &c : key) {
    if (!absl::ascii_isalnum(static_cast<unsigned char>(c)) && c != '.') {
      c = '-';
    }
  }
  return key;
}

absl::StatusOr<std::string_view> StringField(simdjson::dom::element attributes,
                                             std::string_view field) {
  std::string_view value;
  simdjson::error_code error = attributes[field].get_string().get(value);
  if (error != simdjson::SUCCESS) return JsonError(field, error);
  return value;
}

absl::StatusOr<Deb> ReadDeb(simdjson::dom::element attributes) {
  simdjson::dom::array urls;
  simdjson::error_code error = attributes["urls"].get_array().get(urls);
  if (error != simdjson::SUCCESS) return JsonError("urls", error);
  if (urls.size() != 1) {
    return InvalidArgumentErrorBuilder()
           << "a package has " << urls.size() << " urls, not one";
  }
  std::string_view url;
  error = urls.at(0).get_string().get(url);
  if (error != simdjson::SUCCESS) return JsonError("urls", error);
  ASSIGN_OR_RETURN(std::string_view sha256, StringField(attributes, "sha256"));
  Deb deb = {.line = absl::StrCat(url.substr(url.rfind('/') + 1), " ", sha256)};

  simdjson::dom::array depends_on;
  error = attributes["depends_on"].get_array().get(depends_on);
  if (error != simdjson::SUCCESS) return JsonError("depends_on", error);
  for (simdjson::dom::element dependency : depends_on) {
    std::string_view name;
    error = dependency.get_string().get(name);
    if (error != simdjson::SUCCESS) return JsonError("depends_on", error);
    deb.depends_on.push_back(PackageKey(name));
  }
  return deb;
}

// The keys of the packages that `lock_content` names for `set`.
absl::StatusOr<std::vector<std::string>> NamedPackages(
    std::string_view lock_content, std::string_view set) {
  simdjson::dom::parser parser;
  simdjson::dom::object packages;
  simdjson::error_code error =
      parser
          .parse(simdjson::padded_string(
              lock_content))["dependency_sets"][set]["sets"]["amd64"]
          .get_object()
          .get(packages);
  if (error != simdjson::SUCCESS) {
    return JsonError(absl::StrCat("the dependency set ", set), error);
  }
  std::vector<std::string> keys;
  for (simdjson::dom::key_value_pair package : packages) {
    std::string_view version;
    error = package.value.get_string().get(version);
    if (error != simdjson::SUCCESS) return JsonError(package.key, error);
    keys.push_back(PackageKey(absl::StrCat(package.key, "=", version)));
  }
  if (keys.empty()) {
    return NotFoundErrorBuilder()
           << "the dependency set " << set << " names no package";
  }
  return keys;
}

// The lines of the packages `todo` and of all that they depend on.
absl::StatusOr<absl::btree_set<std::string>> Closure(
    const absl::flat_hash_map<std::string, Deb> &debs,
    std::vector<std::string> todo) {
  absl::flat_hash_set<std::string> seen(todo.begin(), todo.end());
  absl::btree_set<std::string> lines;
  while (!todo.empty()) {
    std::string key = todo.back();
    todo.pop_back();
    auto deb = debs.find(key);
    if (deb == debs.end()) {
      return NotFoundErrorBuilder()
             << "no repository fetches the package " << key;
    }
    lines.insert(deb->second.line);
    for (const std::string &dependency : deb->second.depends_on) {
      if (seen.insert(dependency).second) todo.push_back(dependency);
    }
  }
  return lines;
}

}  // namespace

absl::StatusOr<std::string> LockedDebs(std::string_view module_lock,
                                       std::string_view set) {
  simdjson::dom::parser parser;
  simdjson::dom::object repositories;
  simdjson::error_code error =
      parser
          .parse(simdjson::padded_string(
              module_lock))["moduleExtensions"]
                           ["@@rules_distroless+//apt:extensions.bzl%apt"]
                           ["general"]["generatedRepoSpecs"]
          .get_object()
          .get(repositories);
  if (error != simdjson::SUCCESS) return JsonError("the apt extension", error);

  absl::flat_hash_map<std::string, Deb> debs;
  std::string_view lock_content;
  for (simdjson::dom::key_value_pair repository : repositories) {
    ASSIGN_OR_RETURN(std::string_view rule,
                     StringField(repository.value, "repoRuleId"));
    simdjson::dom::element attributes;
    error = repository.value["attributes"].get(attributes);
    if (error != simdjson::SUCCESS) return JsonError(repository.key, error);
    if (absl::EndsWith(rule, "deb_import.bzl%deb_import")) {
      ASSIGN_OR_RETURN(std::string_view name,
                       StringField(attributes, "target_name"));
      ASSIGN_OR_RETURN(debs[PackageKey(name)], ReadDeb(attributes));
    } else if (repository.key == set) {
      ASSIGN_OR_RETURN(lock_content, StringField(attributes, "lock_content"));
    }
  }
  if (lock_content.empty()) {
    return NotFoundErrorBuilder()
           << "MODULE.bazel.lock has no dependency set " << set;
  }

  ASSIGN_OR_RETURN(std::vector<std::string> todo,
                   NamedPackages(lock_content, set));
  ASSIGN_OR_RETURN(absl::btree_set<std::string> lines,
                   Closure(debs, std::move(todo)));
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

}  // namespace dcfs
