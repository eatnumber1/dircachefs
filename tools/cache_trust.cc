// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/cache_trust.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

namespace {

using Key = std::pair<std::string, std::string>;  // tag, label

constexpr std::string_view kExternal = "external";
constexpr std::string_view kNoSandbox = "no-sandbox";
constexpr std::string_view kModuleFile = "module-file";
constexpr std::string_view kModuleLabel = "//:MODULE.bazel";
constexpr size_t kFields = 4;
constexpr size_t kReasonField = 2;
constexpr size_t kRowField = 3;

const absl::btree_set<std::string> &Tags() {
  static const absl::NoDestructor<absl::btree_set<std::string>> kTags(
      absl::btree_set<std::string>{"external", "no-sandbox", "no-remote-exec",
                                   "requires-network", "local", "no-cache",
                                   "no-remote-cache", "no-remote", "exclusive",
                                   std::string(kModuleFile)});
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

// The lines of the allowlist, and a refusal for each that is not one.
std::vector<Line> Parse(std::string_view text, std::vector<Refusal> *problems) {
  std::vector<Line> lines;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields =
        absl::StrSplit(line, " | ", absl::AllowEmpty());
    if (fields.size() != kFields) {
      problems->emplace_back(
          Phrase("tools/cache_trust_allow.txt: `", line,
                 "` is not a line of the form tag | label | reason | row"),
          Phrase("write it as `tag | label | reason | row`, or delete it"),
          Rule("tools/cache_trust_allow.txt"));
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

// What a line says that does not depend on the tests: the tag is listed, the
// reason is there and the row has a file.
void CheckFields(const Line &line,
                 absl::FunctionRef<bool(const std::string &)> row_exists,
                 std::vector<Refusal> *problems) {
  if (!Tags().contains(line.tag)) {
    problems->emplace_back(
        Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
               line.label, "` names the tag ", line.tag,
               ", which is not one the list covers"),
        Phrase("use a tag the header of tools/cache_trust_allow.txt lists"),
        Rule("tools/cache_trust_allow.txt"));
  }
  if (line.reason.empty()) {
    problems->emplace_back(
        Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
               line.label, "` has no reason"),
        Phrase("say in the third field why the test needs the tag"),
        Rule("tools/cache_trust_allow.txt"));
  }
  if (!row_exists(line.row)) {
    problems->emplace_back(
        Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
               line.label, "` names the row ", line.row,
               ", which has no file docs/plan/followups/", line.row, ".tsv"),
        Phrase("name a row that has its file (ls docs/plan/followups/); a new "
               "row comes from f-number allocate"),
        Rule("tools/cache_trust_allow.txt"));
  }
}

// Whether the line is still true of the tests: the guest line while a guest
// test carries no-sandbox, any other while its test carries its tag.
void CheckStale(const Line &line,
                const absl::btree_map<std::string, GuestRule> &rules,
                bool guest_sandbox, std::vector<Refusal> *problems) {
  if (line.label == kCacheTrustGuestTests) {
    if (line.tag != kNoSandbox || !guest_sandbox) {
      problems->emplace_back(
          Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
                 line.label, "` is stale: no guest test carries ", line.tag),
          Phrase("delete the line"), Rule("tools/cache_trust_allow.txt"));
    }
    return;
  }
  auto found = rules.find(line.label);
  if (found == rules.end()) {
    problems->emplace_back(
        Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
               line.label, "` is stale: ", line.label, " no longer exists"),
        Phrase("delete the line"), Rule("tools/cache_trust_allow.txt"));
  } else if (!CarriesTag(found->second, line.tag) ||
             IsGuestSandbox(found->second, line.tag)) {
    problems->emplace_back(
        Phrase("tools/cache_trust_allow.txt line `", line.tag, " | ",
               line.label, "` is stale: ", line.label, " no longer carries ",
               line.tag),
        Phrase("delete the line"), Rule("tools/cache_trust_allow.txt"));
  }
}

void CheckTest(const std::string &label, const GuestRule &rule,
               const absl::btree_set<Key> &listed,
               std::vector<Refusal> *problems) {
  for (const std::string &tag : rule.tags) {
    if (!Tags().contains(tag) || IsGuestSandbox(rule, tag) ||
        listed.contains({tag, label})) {
      continue;
    }
    problems->emplace_back(
        Phrase("test ", label, " carries the tag ", tag,
               " with no line in tools/cache_trust_allow.txt"),
        Phrase("take the tag off ", label,
               " and declare what it needs in its target instead; only a "
               "no-remote-exec line may be added, by a `Grows:` trailer that "
               "the reviewer judges"),
        Rule("tools/cache_trust_allow.txt"));
  }
  if (HandedModuleFile(rule) &&
      !listed.contains({std::string(kExternal), label}) &&
      !listed.contains({std::string(kModuleFile), label})) {
    problems->emplace_back(
        Phrase("test ", label,
               " is handed //:MODULE.bazel, so it may read the tree by its "
               "real path, but has neither an `external | ",
               label, " | reason | row` line nor a `module-file | ", label,
               " | reason | row` line in tools/cache_trust_allow.txt"),
        Phrase("stop handing ", label,
               " //:MODULE.bazel and declare the files it reads as its data "
               "instead; where it must keep it, it needs an existing "
               "`external` line and the `external` tag, or an existing "
               "`module-file` line, and a new line needs a `Grows:` trailer "
               "that the reviewer judges"),
        Rule("tools/cache_trust_allow.txt"));
  }
}

}  // namespace

std::vector<Refusal> CacheTrustProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::string_view allowlist,
    absl::FunctionRef<bool(const std::string &)> row_exists) {
  std::vector<Refusal> problems;
  std::vector<Line> lines = Parse(allowlist, &problems);
  absl::btree_set<Key> listed;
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
    problems.emplace_back(
        Phrase("a guest test carries no-sandbox with no line `no-sandbox | "
               "<guest tests> | reason | row` in tools/cache_trust_allow.txt"),
        Phrase("put the guest line `no-sandbox | <guest tests> | reason | "
               "row` back; it is a new line of a shrink-only list, so it "
               "needs a `Grows:` trailer that the reviewer judges"),
        Rule("tools/cache_trust_allow.txt"));
  }
  for (const Line &line : lines) {
    CheckFields(line, row_exists, &problems);
    CheckStale(line, rules, guest_sandbox, &problems);
  }
  return problems;
}

}  // namespace dcfs
