// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/parser_proof/linked_licences.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/types/span.h"
#include "bedrock/status.h"
#include "simdjson.h"

namespace dcfs {
namespace {

constexpr std::string_view kDcfsLicence = "PolyForm-Noncommercial-1.0.0";

// Under one of these a file may be linked with code under either licence.
constexpr std::string_view kEitherSide[] = {"MIT",
                                            "BSD-2-Clause",
                                            "BSD-3-Clause",
                                            "ISC",
                                            "zlib",
                                            "blessing",
                                            "CC0-1.0",
                                            "Apache-2.0 WITH LLVM-exception",
                                            "GPL-2.0 WITH Linux-syscall-note"};

// GPL-2.0-only does not go with Apache-2.0, nor with dcfs's licence.
constexpr std::string_view kWithTheKernel[] = {"GPL-2.0", "GPL-2.0-only",
                                               "GPL-2.0-or-later"};
constexpr std::string_view kWithDcfs[] = {kDcfsLicence, "Apache-2.0"};

// Of a row of third_party_files.txt: the path, the licence, and the rest.
constexpr std::size_t kColumnsRead = 3;

bool MayBeLinked(std::string_view expression, ModuleSide side) {
  absl::Span<const std::string_view> of_side =
      side == ModuleSide::kKernel
          ? absl::Span<const std::string_view>(kWithTheKernel)
          : absl::Span<const std::string_view>(kWithDcfs);
  return absl::c_any_of(absl::StrSplit(expression, " OR "),
                        [&](std::string_view licence) {
                          return absl::c_linear_search(kEitherSide, licence) ||
                                 absl::c_linear_search(of_side, licence);
                        });
}

// The licence of the file of `label`, or nullopt if none is declared.
std::optional<std::string_view> LicenceOf(std::string_view label,
                                          const DeclaredLicences &licences) {
  std::size_t slashes = label.find("//");
  if (slashes == std::string_view::npos) return std::nullopt;
  std::string_view repository = label.substr(0, slashes);
  if (repository != "@@") {
    auto declared = licences.repositories.find(repository);
    if (declared == licences.repositories.end()) return std::nullopt;
    return declared->second;
  }
  std::string path =
      absl::StrReplaceAll(label.substr(slashes + 2), {{":", "/"}});
  auto declared = licences.files.find(path);
  return declared == licences.files.end() ? kDcfsLicence
                                          : std::string_view(declared->second);
}

}  // namespace

absl::StatusOr<DeclaredLicences> ParseDeclaredLicences(
    std::string_view third_party_files, std::string_view licenses_json) {
  DeclaredLicences licences;
  for (std::string_view line : absl::StrSplit(third_party_files, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> columns =
        absl::StrSplit(line, absl::MaxSplits(" | ", kColumnsRead - 1));
    if (columns.size() != kColumnsRead) {
      return InvalidArgumentErrorBuilder()
             << "third_party_files.txt: a row lacks a column: " << line;
    }
    licences.files[columns[0]] = std::string(columns[1]);
  }

  simdjson::dom::parser parser;
  simdjson::padded_string padded(licenses_json);
  simdjson::dom::element document;
  simdjson::dom::object declared;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS ||
      document["decl"].get(declared) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "licenses.json has no `decl`";
  }
  for (auto field : declared) {
    std::string_view licence;
    if (field.value.get(licence) != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "a `decl` of licenses.json is no string";
    }
    // A part of a repository, or of this one, has `//` in its key: a file of
    // such a repository is then refused as undeclared.
    if (!absl::StrContains(field.key, "//")) {
      licences.repositories[field.key] = std::string(licence);
    }
  }
  return licences;
}

std::vector<std::string> RefusedInModule(absl::Span<const std::string> labels,
                                         ModuleSide side,
                                         const DeclaredLicences &licences) {
  std::vector<std::string> refused;
  for (const std::string &label : labels) {
    std::optional<std::string_view> licence = LicenceOf(label, licences);
    if (!licence.has_value()) {
      refused.push_back(absl::StrCat(
          label, ": its repository has no licence in tools/licenses.json"));
    } else if (!MayBeLinked(*licence, side)) {
      refused.push_back(absl::StrCat(label, ": ", *licence));
    }
  }
  return refused;
}

}  // namespace dcfs
