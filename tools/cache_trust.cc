// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/cache_trust.h"

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

namespace {

using Key = std::pair<std::string, std::string>;  // tag, label

constexpr std::string_view kAllowlist = "tools/cache_trust_allow.txt";
constexpr std::string_view kExternal = "external";
constexpr std::string_view kNoSandbox = "no-sandbox";
constexpr std::string_view kModuleFile = "module-file";
constexpr std::string_view kModuleLabel = "//:MODULE.bazel";
constexpr size_t kFields = 4;
constexpr size_t kReasonField = 2;
constexpr size_t kRowField = 3;

const std::set<std::string> &Tags() {
  static const auto *const kTags =
      new std::set<std::string>{"external",        "no-sandbox",
                                "no-remote-exec",  "requires-network",
                                "local",           "no-cache",
                                "no-remote-cache", "no-remote",
                                "exclusive",       std::string(kModuleFile)};
  return *kTags;
}

struct Line {
  std::string tag;
  std::string label;
  std::string reason;
  std::string row;
};

// Whether a rule is handed MODULE.bazel, in its args, its environment or its
// data: the only way it reaches the workspace through the file's real path.
// (//:MODULE.bazel.lock is another file and does not count.)
bool HandedModuleFile(const GuestRule &rule) {
  auto names_file = [](const std::string &value) {
    size_t at = value.find(kModuleLabel);
    return at != std::string::npos &&
           (at + kModuleLabel.size() == value.size() ||
            value[at + kModuleLabel.size()] == ')');
  };
  return absl::c_any_of(rule.args, names_file) ||
         absl::c_any_of(rule.env_values, names_file) ||
         absl::c_any_of(rule.data, names_file);
}

// Whether the rule has the tag, the pseudo-tag module-file being the hand-over
// of MODULE.bazel.
bool CarriesTag(const GuestRule &rule, std::string_view tag) {
  if (tag == kModuleFile) return HandedModuleFile(rule);
  return absl::c_linear_search(rule.tags, std::string(tag));
}

// A guest test's no-sandbox is covered by the one guest line.
bool IsGuestSandbox(const GuestRule &rule, std::string_view tag) {
  return tag == kNoSandbox && IsGuestTest(rule);
}

// The lines of the allowlist, and a message for each that is not one.
std::vector<Line> Parse(std::string_view text,
                        std::vector<std::string> *problems) {
  std::vector<Line> lines;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields =
        absl::StrSplit(line, " | ", absl::AllowEmpty());
    if (fields.size() != kFields) {
      problems->push_back(absl::StrCat(
          kAllowlist, ": `", line,
          "` is not a line of the form tag | label | reason | row"));
      continue;
    }
    lines.push_back(
        {.tag = fields[0],
         .label = fields[1],
         .reason =
             std::string(absl::StripAsciiWhitespace(fields[kReasonField])),
         .row = std::string(absl::StripAsciiWhitespace(fields[kRowField]))});
  }
  return lines;
}

std::string Where(const Line &line) {
  return absl::StrCat(kAllowlist, " line `", line.tag, " | ", line.label, "`");
}

// What a line says that does not depend on the tests: the tag is listed, the
// reason is there and the row has a file.
void CheckFields(const Line &line,
                 absl::FunctionRef<bool(const std::string &)> row_exists,
                 std::vector<std::string> *problems) {
  if (!Tags().contains(line.tag)) {
    problems->push_back(absl::StrCat(
        Where(line), " names the tag ", line.tag,
        ", which is not one the list covers; fix: use a tag the header of ",
        kAllowlist, " lists"));
  }
  if (line.reason.empty()) {
    problems->push_back(
        absl::StrCat(Where(line), " has no reason: say why the test needs it"));
  }
  if (!row_exists(line.row)) {
    problems->push_back(absl::StrCat(
        Where(line), " names the row ", line.row,
        ", which has no file docs/plan/followups/", line.row,
        ".tsv; fix: name a row that has its file (ls docs/plan/followups/); a "
        "new row comes from f-number allocate"));
  }
}

// Whether the line is still true of the tests: the guest line while a guest
// test carries no-sandbox, any other while its test carries its tag.
void CheckStale(const Line &line, const std::map<std::string, GuestRule> &rules,
                bool guest_sandbox, std::vector<std::string> *problems) {
  std::string stale = absl::StrCat(Where(line), " is stale: ");
  if (line.label == kCacheTrustGuestTests) {
    if (line.tag != kNoSandbox || !guest_sandbox) {
      problems->push_back(absl::StrCat(stale, "no guest test carries ",
                                       line.tag, "; delete the line"));
    }
    return;
  }
  auto found = rules.find(line.label);
  if (found == rules.end()) {
    problems->push_back(
        absl::StrCat(stale, line.label, " no longer exists; delete the line"));
  } else if (!CarriesTag(found->second, line.tag) ||
             IsGuestSandbox(found->second, line.tag)) {
    problems->push_back(absl::StrCat(stale, line.label, " no longer carries ",
                                     line.tag, "; delete the line"));
  }
}

void CheckTest(const std::string &label, const GuestRule &rule,
               const std::set<Key> &listed,
               std::vector<std::string> *problems) {
  for (const std::string &tag : rule.tags) {
    if (!Tags().contains(tag) || IsGuestSandbox(rule, tag) ||
        listed.contains({tag, label})) {
      continue;
    }
    problems->push_back(absl::StrCat(
        label, " carries the tag ", tag, " with no line in ", kAllowlist,
        ": remove the tag, or add `", tag, " | ", label, " | reason | row`"));
  }
  if (HandedModuleFile(rule) &&
      !listed.contains({std::string(kExternal), label}) &&
      !listed.contains({std::string(kModuleFile), label})) {
    problems->push_back(absl::StrCat(
        label,
        " is handed //:MODULE.bazel, so it may read the tree by its "
        "real path, but has neither an `external | ",
        label, " | reason | row` line (tag it external) nor a `module-file | ",
        label, " | reason | row` line (it reads only that file) in ",
        kAllowlist));
  }
}

}  // namespace

std::vector<std::string> CacheTrustProblems(
    const std::map<std::string, GuestRule> &rules, std::string_view allowlist,
    absl::FunctionRef<bool(const std::string &)> row_exists) {
  std::vector<std::string> problems;
  std::vector<Line> lines = Parse(allowlist, &problems);
  std::set<Key> listed;
  for (const Line &line : lines) {
    listed.insert({line.tag, line.label});
  }
  bool guest_sandbox = false;
  for (const auto &[label, rule] : rules) {
    CheckTest(label, rule, listed, &problems);
    guest_sandbox = guest_sandbox || (CarriesTag(rule, kNoSandbox) &&
                                      IsGuestSandbox(rule, kNoSandbox));
  }
  if (guest_sandbox && !listed.contains({std::string(kNoSandbox),
                                         std::string(kCacheTrustGuestTests)})) {
    problems.push_back(absl::StrCat(
        "a guest test carries no-sandbox with no line `no-sandbox | ",
        kCacheTrustGuestTests, " | reason | row` in ", kAllowlist,
        ": add the guest line"));
  }
  for (const Line &line : lines) {
    CheckFields(line, row_exists, &problems);
    CheckStale(line, rules, guest_sandbox, &problems);
  }
  return problems;
}

}  // namespace dcfs
