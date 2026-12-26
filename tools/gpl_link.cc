// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/gpl_link.h"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "simdjson.h"

namespace dcfs {
namespace {

// The ids a link input may have, beside every BSD one.
constexpr std::array<std::string_view, 9> kAllowed = {
    "PolyForm-Noncommercial-1.0.0",
    "MIT",
    "Apache-2.0",
    "Apache-2.0 WITH LLVM-exception",
    "ISC",
    "zlib",
    "blessing",  // SQLite's: public domain
    "CC0-1.0",   // SipHash's: public domain, or no conditions
    // The kernel's UAPI headers: the note allows a program to include them.
    "GPL-2.0 WITH Linux-syscall-note",
};

constexpr std::string_view kRule = "see docs/rules/licenses/gpl-no-linking.md";

absl::StatusOr<absl::btree_map<std::string, std::string>> ReadPrefixes(
    const simdjson::dom::element &document, std::string_view section) {
  simdjson::dom::object object;
  if (document.at_key(section).get(object) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "tools/licenses.json has no object `" << section << "`";
  }
  absl::btree_map<std::string, std::string> prefixes;
  for (simdjson::dom::key_value_pair entry : object) {
    std::string_view value;
    if (entry.value.get(value) != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "tools/licenses.json: " << entry.key << " is no string";
    }
    prefixes.emplace(entry.key, value);
  }
  return prefixes;
}

bool Names(std::string_view prefix, std::string_view label) {
  if (!absl::ConsumePrefix(&label, prefix)) return false;
  return label.empty() || prefix.ends_with('/') || label.front() == '/' ||
         label.front() == ':';
}

// The longest prefix of `prefixes` that names `label`, or its end.
auto LongestPrefix(const absl::btree_map<std::string, std::string> &prefixes,
                   std::string_view label) {
  auto longest = prefixes.end();
  for (auto entry = prefixes.begin(); entry != prefixes.end(); ++entry) {
    // Prefixes of one label sort by their length.
    if (Names(entry->first, label)) longest = entry;
  }
  return longest;
}

}  // namespace

absl::StatusOr<LicenseTable> ParseLicenseTable(std::string_view json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(json);
  simdjson::dom::element document;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "tools/licenses.json is no JSON";
  }
  LicenseTable table;
  ASSIGN_OR_RETURN(table.declared, ReadPrefixes(document, "decl"));
  ASSIGN_OR_RETURN(table.exempt, ReadPrefixes(document, "exempt"));
  return table;
}

std::string CanonicalLabel(std::string_view label) {
  return absl::StrCat(label.starts_with("@@") ? "" : "@@", label);
}

LicenseVerdict JudgeLicense(std::string_view spdx) {
  if (absl::c_linear_search(kAllowed, spdx) || spdx.starts_with("BSD-")) {
    return LicenseVerdict::kAllowed;
  }
  bool forbidden = spdx.starts_with("GPL") || spdx.starts_with("LGPL") ||
                   spdx.starts_with("AGPL");
  return forbidden ? LicenseVerdict::kForbidden : LicenseVerdict::kUnknown;
}

LabelLicense LicenseOf(std::string_view label, const LicenseTable &table) {
  std::string canonical = CanonicalLabel(label);
  auto declared = LongestPrefix(table.declared, canonical);
  auto exempt = LongestPrefix(table.exempt, canonical);
  bool is_declared = declared != table.declared.end();
  bool is_exempt = exempt != table.exempt.end();
  if (!is_declared && !is_exempt) return {};
  if (!is_declared ||
      (is_exempt && exempt->first.size() > declared->first.size())) {
    return {.verdict = LicenseVerdict::kExempt, .spdx = ""};
  }
  return {.verdict = JudgeLicense(declared->second), .spdx = declared->second};
}

std::vector<std::string> LinkProblems(std::span<const std::string> labels,
                                      const LicenseTable &table) {
  std::vector<std::string> problems;
  absl::btree_set<std::string_view> sorted(labels.begin(), labels.end());
  for (std::string_view label : sorted) {
    LabelLicense license = LicenseOf(label, table);
    switch (license.verdict) {
      case LicenseVerdict::kAllowed:
      case LicenseVerdict::kExempt:
        break;
      case LicenseVerdict::kForbidden:
        problems.push_back(absl::StrCat(
            label, ": ", license.spdx,
            " is linked: AGPL, GPL and LGPL are not linked; fix: drop the "
            "dependency (nothing admits one); ",
            kRule));
        break;
      case LicenseVerdict::kUnknown:
        problems.push_back(absl::StrCat(
            label, ": ", license.spdx,
            " is not in the allowed set of tools/gpl_link.cc; fix: allow it "
            "or forbid it there on purpose; ",
            kRule));
        break;
      case LicenseVerdict::kUndeclared:
        problems.push_back(absl::StrCat(
            label,
            ": no licence declared in tools/licenses.json; fix: declare it: "
            "add its prefix and SPDX id to `decl`, or to `exempt` with the "
            "reason if it carries no linked code; ",
            kRule));
        break;
    }
  }
  return problems;
}

std::vector<ShippedBinary> ShippedBinaries(std::string_view path,
                                           std::string_view text) {
  static const absl::NoDestructor<RE2> kBinary(
      R"re((?ms)^cc_binary\(\n(.*?)^\)$)re");
  static const absl::NoDestructor<RE2> kName(
      R"re((?m)^\s+name = "([^"]+)",\s*$)re");
  static const absl::NoDestructor<RE2> kTestOnly(
      R"re((?m)^\s+testonly = (?:1|True),\s*$)re");
  static const absl::NoDestructor<RE2> kStatic(
      R"re("(?:fully_static_link|-static)")re");
  std::string_view package = path.substr(0, path.rfind('/'));
  if (package.size() == path.size()) package = "";
  std::vector<ShippedBinary> binaries;
  std::string_view body;
  while (RE2::FindAndConsume(&text, *kBinary, &body)) {
    if (RE2::PartialMatch(body, *kTestOnly)) continue;
    std::string_view name;
    RE2::PartialMatch(body, *kName, &name);
    binaries.push_back({.label = absl::StrCat("@@//", package, ":", name),
                        .static_glibc = RE2::PartialMatch(body, *kStatic)});
  }
  return binaries;
}

std::vector<std::string> ShippedListProblems(
    std::span<const std::string> listed,
    std::span<const ShippedBinary> shipped) {
  absl::btree_set<std::string> in_list;
  for (std::string_view label : listed) in_list.insert(CanonicalLabel(label));
  std::vector<std::string> problems;
  for (const ShippedBinary &binary : shipped) {
    if (in_list.erase(binary.label) > 0) continue;
    problems.push_back(absl::StrCat(
        binary.label,
        ": a shipped binary that SHIPPED_BINARIES lacks; fix: add it to the "
        "list in tools/BUILD.bazel"));
  }
  for (std::string_view label : in_list) {
    problems.push_back(absl::StrCat(
        label,
        ": in SHIPPED_BINARIES and no cc_binary that is not testonly; fix: "
        "remove it from the list in tools/BUILD.bazel"));
  }
  return problems;
}

std::vector<std::string> StaticGlibcProblems(
    std::span<const ShippedBinary> shipped) {
  std::vector<std::string> problems;
  for (const ShippedBinary &binary : shipped) {
    if (!binary.static_glibc) continue;
    problems.push_back(absl::StrCat(
        binary.label,
        ": links glibc statically (fully_static_link or -static takes the "
        "sysroot's libc.a, LGPL); fix: make the rule testonly, or link it "
        "dynamically"));
  }
  return problems;
}

}  // namespace dcfs
