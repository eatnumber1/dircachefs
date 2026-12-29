// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/licence_checks.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_join.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/mutation/sha256.h"
#include "tools/repo_shape/carried_copies.h"

namespace dcfs {
namespace {

constexpr Literal kManifest("tools/carried_copies.txt");
constexpr Rule kCarriedRule("docs/rules/style/carried-third-party.md");

// A row of the manifest: carried_copies.h says what its fields are.
struct CarriedRow {
  std::string_view path;
  std::string_view status;
  std::string_view upstream;
  std::string_view pin;
  std::string_view sha256;
};

std::optional<Refusal> UpstreamProblem(const CarriedRow &row) {
  static const absl::NoDestructor<RE2> kHash("[0-9a-f]{64}");
  std::string_view missing;
  if (row.upstream.empty() || row.upstream == "-") {
    missing = "upstream";
  } else if (row.pin.empty() || row.pin == "-") {
    missing = "pin";
  }
  if (!missing.empty()) {
    return Refusal(Phrase::About(row.path, "is a carried copy and its row in ",
                                 kManifest.view(), " has no ", missing),
                   Phrase("write the ", missing, " of the copy in its row"),
                   kCarriedRule);
  }
  if (!RE2::FullMatch(row.sha256, *kHash)) {
    return Refusal(
        Phrase::About(row.path, "has `", row.sha256,
                      "` for the upstream sha256 in ", kManifest.view()),
        Phrase("write the 64 hex digits of the upstream file's sha256"),
        kCarriedRule);
  }
  return std::nullopt;
}

std::optional<Refusal> HashProblem(const SourceTree &tree,
                                   const CarriedRow &row) {
  const std::optional<std::string> &bytes = tree.files().find(row.path)->second;
  if (!bytes.has_value()) {
    return Refusal(
        Phrase::About(row.path,
                      "is listed unmodified and its bytes were not read"),
        Phrase("add its kind to CONTENT_FILES of tools/tree_files.bzl"),
        kCarriedRule);
  }
  std::string actual = Sha256Hex(*bytes);
  if (actual == row.sha256) return std::nullopt;
  return Refusal(
      Phrase::About(row.path, "is listed unmodified but its sha256 is ", actual,
                    ", not the upstream's ", row.sha256),
      Phrase("restore the upstream bytes, or mark the row modified and make "
             "the file match every rule of ours, tests first included"),
      kCarriedRule);
}

std::optional<Refusal> CarriedRowProblem(const SourceTree &tree,
                                         const std::vector<std::string> &row) {
  static constexpr std::array<std::string_view, 3> kStatuses = {
      "unmodified", "modified", "ours"};
  constexpr size_t kFields = 5;
  if (row.size() != kFields) {
    return Refusal(
        Phrase::About(kManifest.view(), "has the row `",
                      absl::StrJoin(row, " | "),
                      "`, which is not path | status | upstream | pin | "
                      "sha256"),
        Phrase("write all five fields of the row"), kCarriedRule);
  }
  std::array<std::string_view, kFields> fields;
  absl::c_copy(row, fields.begin());
  const auto &[path, status, upstream, pin, sha256] = fields;
  CarriedRow carried = {.path = path,
                        .status = status,
                        .upstream = upstream,
                        .pin = pin,
                        .sha256 = sha256};
  if (!absl::c_contains(kStatuses, carried.status)) {
    return Refusal(Phrase::About(carried.path, "has status `", carried.status,
                                 "` in ", kManifest.view(), ", not one of ",
                                 absl::StrJoin(kStatuses, ", ")),
                   Phrase("set the status of its row"), kCarriedRule);
  }
  if (!tree.IsFile(carried.path)) {
    return Refusal(
        Phrase::About(carried.path, "is listed in ", kManifest.view(),
                      " but is not a tracked file"),
        Phrase("remove its row from ", kManifest.view()), kCarriedRule);
  }
  if (carried.status == "ours") return std::nullopt;
  std::optional<Refusal> problem = UpstreamProblem(carried);
  if (problem.has_value() || carried.status == "modified") return problem;
  return HashProblem(tree, carried);
}

bool NeedsCarriedRow(std::string_view path) {
  if (path.starts_with("tools/") || path.starts_with("test/qemu/")) {
    return path.ends_with(".c");
  }
  return path.starts_with("third_party/") &&
         (path.ends_with(".c") || IsCxxFile(path));
}

}  // namespace

std::vector<Refusal> CarriedCopies(const SourceTree &tree) {
  if (!tree.IsFile(kManifest.view())) {
    return {Refusal(Phrase::About(kManifest.view(), "is missing"),
                    Phrase("create it with a row for every carried third-party "
                           "copy and every .c file of ours"),
                    kCarriedRule)};
  }
  std::vector<Refusal> refusals;
  absl::btree_set<std::string> seen;
  for (const std::vector<std::string> &row :
       TableRows(tree, kManifest.view())) {
    if (!seen.insert(row[0]).second) {
      refusals.emplace_back(
          Phrase::About(row[0], "has two rows in ", kManifest.view()),
          Phrase("remove one"), kCarriedRule);
    }
    std::optional<Refusal> problem = CarriedRowProblem(tree, row);
    if (problem.has_value()) refusals.push_back(*problem);
  }
  for (const auto &[path, unused] : tree.files()) {
    if (!NeedsCarriedRow(path) || seen.contains(path)) continue;
    refusals.emplace_back(
        Phrase::About(path, "is a C or C++ source file with no row in ",
                      kManifest.view()),
        Phrase("add a row: unmodified, modified or ours"), kCarriedRule);
  }
  return refusals;
}

}  // namespace dcfs
