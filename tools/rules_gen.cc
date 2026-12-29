// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rules_gen.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "groundrules/rule_file.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr size_t kColumns = 80;
constexpr std::string_view kRulesDirectory = "docs/rules/";
// What the path of a shared rule has before kRulesDirectory.
constexpr std::string_view kSharedPrefix =
    "https://github.com/eatnumber1/bedrock/blob/main/";
constexpr std::string_view kTemplate = "/_sections.md";
constexpr std::string_view kIndexSlot = "<!-- index list -->";
constexpr std::string_view kBackground = "<!-- background -->";
constexpr std::string_view kAuthorsGuide = "docs/rules/authors-guide.md";
constexpr std::string_view kCheckedTable = "docs/rules/mechanized.md";
constexpr std::string_view kUseIndex = "docs/rules/when.md";
constexpr std::string_view kReviewerPrefix = "docs/rules/reviewer-";
constexpr std::string_view kAllRules = "the rule files under docs/rules/";
// The most characters of a rule that a check enforces.
constexpr size_t kCheckedRuleChars = 200;
// Stands for a space that WrapText may not end a line at.
constexpr char kFixedSpace = '\0';

struct Topic {
  std::string_view name;
  std::string_view page;   // empty if the topic has none
  std::string_view label;  // of its links in a topic index
};
constexpr std::array<Topic, 6> kTopics = {{
    {.name = "agents", .page = "", .label = "AGENTS.md"},
    {.name = "design", .page = "docs/design.md", .label = "design"},
    {.name = "google", .page = "", .label = ""},
    {.name = "licenses", .page = "docs/licenses.md", .label = "licenses"},
    {.name = "process", .page = "docs/plan/process.md", .label = "process"},
    {.name = "style", .page = "docs/style.md", .label = "style"},
}};

constexpr auto kKinds =
    std::to_array<std::string_view>({"local", "enforces", "overrides", "law"});
constexpr auto kStubKinds = std::to_array<std::string_view>({"law"});
constexpr auto kLayouts = std::to_array<std::string_view>({"block", "bullet"});
constexpr auto kWho = std::to_array<std::string_view>(
    {"everyone", "session", "integration", "worker"});

// The keys of a rule file, each list in the order of the alphabet.
constexpr auto kRequired = std::to_array<std::string_view>(
    {"audience", "id", "kind", "layout", "mechanized", "order", "section",
     "strength", "title"});
constexpr auto kStubRequired = std::to_array<std::string_view>(
    {"audience", "id", "kind", "mechanized", "order", "section", "source",
     "strength", "title"});
constexpr auto kOptional = std::to_array<std::string_view>(
    {"applies_when", "exception_to", "index", "index_label", "index_note",
     "index_order", "index_text", "index_with", "purpose", "waits_for", "who"});
constexpr auto kUseKeys =
    std::to_array<std::string_view>({"purpose", "who", "applies_when"});

bool Has(const RuleFile &file, std::string_view key) {
  return file.values.contains(key) || file.lists.contains(key);
}

// The value of `key`, empty if the file does not have it.
std::string_view Value(const RuleFile &file, std::string_view key) {
  auto found = file.values.find(key);
  return found == file.values.end() ? std::string_view() : found->second;
}

std::span<const std::string> List(const RuleFile &file, std::string_view key) {
  auto found = file.lists.find(key);
  if (found == file.lists.end()) return {};
  return found->second;
}

bool IsStub(const RuleFile &file) { return Has(file, "source"); }

// The checks of `rule` that dcfs runs.
std::vector<std::string_view> ChecksOf(const RuleEntry &rule) {
  std::vector<std::string_view> checks;
  for (std::string_view label : List(rule.file, "mechanized")) {
    if (!IsOnlyRunByOthers(label)) checks.push_back(OwnCheck(label));
  }
  return checks;
}

bool IsChecked(const RuleEntry &rule) { return !ChecksOf(rule).empty(); }

std::string Id(const RuleEntry &rule) {
  return absl::StrCat("rule-", rule.name);
}

std::optional<int> Number(std::string_view text) {
  int number = 0;
  if (text.empty() || !absl::c_all_of(text, absl::ascii_isdigit) ||
      !absl::SimpleAtoi(text, &number)) {
    return std::nullopt;
  }
  return number;
}

// The number at `key` of a file that was found to have one there.
int NumberAt(const RuleEntry &rule, std::string_view key) {
  return Number(Value(rule.file, key)).value_or(0);
}

std::string_view TextOf(const FileTexts &files, std::string_view path) {
  auto found = files.find(path);
  return found == files.end() ? std::string_view() : found->second;
}

std::string TemplatePath(std::string_view topic) {
  return absl::StrCat(kRulesDirectory, topic, kTemplate);
}

std::string IndexTemplatePath(std::string_view index) {
  return absl::StrCat(kRulesDirectory, "_index-", index, ".md");
}

// ---- What is wrong with the rule files ----------------------------------

class Problems {
 public:
  explicit Problems(std::string_view path) : path_(path) {}

  template <typename... Parts>
  void Add(const Parts &...parts) {
    found_.push_back(absl::StrCat(path_, ": ", parts...));
  }
  bool empty() const { return found_.empty(); }
  void MoveTo(std::vector<std::string> &all) && {
    absl::c_move(found_, std::back_inserter(all));
  }

 private:
  std::string path_;
  std::vector<std::string> found_;
};

// Those of `keys` that the file has, or has not.
std::vector<std::string_view> KeysThat(const RuleFile &file, bool has,
                                       std::span<const std::string_view> keys) {
  std::vector<std::string_view> found;
  for (std::string_view key : keys) {
    if (Has(file, key) == has) found.push_back(key);
  }
  return found;
}

void CheckOneOf(std::string_view key, std::string_view value,
                std::span<const std::string_view> allowed, Problems &problems) {
  if (absl::c_linear_search(allowed, value)) return;
  problems.Add(key, " ", value, " is not one of ",
               absl::StrJoin(allowed, ", "));
}

void CheckKnownKeys(const RuleFile &file, Problems &problems) {
  absl::btree_set<std::string_view> unknown;
  for (const auto &[key, value] : file.values) unknown.insert(key);
  for (const auto &[key, value] : file.lists) unknown.insert(key);
  if (IsStub(file)) {
    for (std::string_view key : kStubRequired) unknown.erase(key);
  } else {
    for (std::string_view key : kRequired) unknown.erase(key);
    for (std::string_view key : kOptional) unknown.erase(key);
  }
  for (std::string_view key : unknown) problems.Add("unknown key ", key);
}

void CheckUse(const RuleFile &file, Problems &problems) {
  std::vector<std::string_view> present = KeysThat(file, true, kUseKeys);
  std::vector<std::string_view> missing = KeysThat(file, false, kUseKeys);
  if (present.empty()) return;
  if (!missing.empty()) {
    problems.Add("has ", absl::StrJoin(present, ", "), " but lacks ",
                 absl::StrJoin(missing, ", "));
    return;
  }
  for (std::string_view key : kUseKeys) {
    if (Value(file, key).empty() && List(file, key).empty()) {
      problems.Add(key, " is empty");
    }
  }
  for (std::string_view one : List(file, "who")) {
    CheckOneOf("who", one, kWho, problems);
  }
  static const absl::NoDestructor<RE2> kRuss(R"(\bruss\b)");
  static const absl::NoDestructor<RE2> kDate(R"(\b\d{4}-\d\d-\d\d\b)");
  std::string_view purpose = Value(file, "purpose");
  if (RE2::PartialMatch(purpose, *kRuss) &&
      !RE2::PartialMatch(purpose, *kDate)) {
    problems.Add("purpose names russ with no date");
  }
}

void CheckStubValues(const RuleFile &file, Problems &problems) {
  CheckOneOf("kind", Value(file, "kind"), kStubKinds, problems);
  static const absl::NoDestructor<RE2> kSource(R"([a-z]+#[^\s#]+)");
  if (!RE2::FullMatch(Value(file, "source"), *kSource)) {
    problems.Add("source ", Value(file, "source"), " is not <guide>#<anchor>");
  }
}

void CheckOwnValues(const RuleFile &file, Problems &problems) {
  CheckOneOf("kind", Value(file, "kind"), kKinds, problems);
  CheckOneOf("layout", Value(file, "layout"), kLayouts, problems);
  if (List(file, "audience").empty()) problems.Add("audience is empty");
  if (Has(file, "index_text") && Has(file, "index_with")) {
    problems.Add("has both index_text and index_with");
  }
}

void CheckValues(const RuleEntry &rule, Problems &problems) {
  const RuleFile &file = rule.file;
  static const absl::NoDestructor<RE2> kName("[a-z0-9-]+");
  if (!RE2::FullMatch(rule.name, *kName)) {
    problems.Add("the file name is not lowercase letters, digits and hyphens");
  }
  if (Value(file, "id") != Id(rule)) {
    problems.Add("id ", Value(file, "id"), " is not ", Id(rule));
  }
  CheckOneOf("strength", Value(file, "strength"), kStrengths, problems);
  if (IsStub(file)) {
    CheckStubValues(file, problems);
  } else {
    CheckOwnValues(file, problems);
  }
  for (std::string_view one : List(file, "audience")) {
    CheckOneOf("audience", one, kAudiences, problems);
  }
  for (std::string_view key : {"order", "index_order"}) {
    if (Has(file, key) && !Number(Value(file, key)).has_value()) {
      problems.Add(key, " ", Value(file, key), " is not a number");
    }
  }
  std::string_view section = Value(file, "section");
  if (section.empty() || absl::StrContains(section, ' ')) {
    problems.Add("section '", section, "' is not a slot key");
  }
  if (Value(file, "title").empty()) problems.Add("title is empty");
}

void CheckBody(const RuleEntry &rule, Problems &problems) {
  const RuleFile &file = rule.file;
  std::string_view text = absl::StripAsciiWhitespace(
      std::string_view(file.body).substr(0, file.body.find(kBackground)));
  if (text.empty()) {
    problems.Add("has no text above its background");
  } else if (IsChecked(rule) && !IsStub(file) &&
             !rule.path.starts_with(kSharedPrefix) &&
             text.size() > kCheckedRuleChars) {
    problems.Add(
        "a check enforces this rule, so its text is one line of at most ",
        kCheckedRuleChars, " characters; put the rest below a ", kBackground,
        " line");
  }
}

void CheckRule(const RuleEntry &rule, Problems &problems) {
  std::vector<std::string_view> missing =
      IsStub(rule.file) ? KeysThat(rule.file, false, kStubRequired)
                        : KeysThat(rule.file, false, kRequired);
  if (!missing.empty()) {
    problems.Add("front matter lacks ", absl::StrJoin(missing, ", "));
    return;
  }
  CheckKnownKeys(rule.file, problems);
  CheckValues(rule, problems);
  CheckUse(rule.file, problems);
  if (problems.empty()) CheckBody(rule, problems);
}

// ---- Templates ----------------------------------------------------------

// The key of the slot `<!-- rules: KEY -->`, if `line` is one.
std::optional<std::string_view> SlotKey(std::string_view line) {
  if (!absl::ConsumePrefix(&line, "<!-- rules: ") ||
      !absl::ConsumeSuffix(&line, " -->") || line.empty() ||
      absl::StrContains(line, ' ')) {
    return std::nullopt;
  }
  return line;
}

struct Slot {
  std::string_view key;
  std::string_view heading;  // the one above it, or empty
};

std::vector<Slot> TemplateSlots(std::string_view text) {
  std::vector<Slot> slots;
  std::string_view heading;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.starts_with('#')) {
      heading = absl::StripAsciiWhitespace(
          line.substr(std::min(line.find_first_not_of('#'), line.size())));
    }
    if (std::optional<std::string_view> key = SlotKey(line)) {
      slots.push_back({.key = *key, .heading = heading});
    }
  }
  return slots;
}

// The names of the topic indexes that have a template.
std::vector<std::string> IndexNames(const FileTexts &files) {
  static const absl::NoDestructor<RE2> kPath(
      "docs/rules/_index-([a-z0-9-]+)[.]md");
  std::vector<std::string> names;
  for (const auto &[path, text] : files) {
    std::string name;
    if (RE2::FullMatch(path, *kPath, &name)) names.push_back(name);
  }
  return names;
}

// ---- Reading the rule files ---------------------------------------------

// The rules of a topic: the paths of the files of each name. Two files have one
// name if one is shared.
using RulePaths = absl::btree_map<std::string, std::vector<std::string>>;

// Finds the topics among the files, and the rules of each.
absl::btree_map<std::string, RulePaths> RulesByTopic(const FileTexts &files) {
  static const absl::NoDestructor<RE2> kPath("docs/rules/([^/]+)/([^/]+)[.]md");
  absl::btree_map<std::string, RulePaths> topics;
  for (const auto &[path, text] : files) {
    std::string topic;
    std::string name;
    if (!RE2::FullMatch(absl::StripPrefix(path, kSharedPrefix), *kPath, &topic,
                        &name)) {
      continue;
    }
    RulePaths &rules = topics[topic];
    if (!name.starts_with('_')) rules[name].push_back(path);
  }
  return topics;
}

// The rules that have been read, by their place: a slot or an index, and an
// order in it.
using Places = absl::btree_map<std::pair<std::string, int>, std::string>;

// Puts the rule at `path` in its place, which one rule may have. `kind` is what
// the place is in: a section or an index.
void Place(std::string_view kind, std::string_view name, int order,
           const std::string &path, Places &places, Problems &problems) {
  auto [place, added] = places.try_emplace({std::string(name), order}, path);
  if (added) return;
  problems.Add(kind, " ", name, " order ", order, " is also ", place->second,
               "'s");
}

// Checks that the template of `topic` has the slot of the rule, and that no
// rule in `places` is at its place there.
void CheckSlot(const RuleEntry &rule,
               const absl::btree_set<std::string_view> &slots, Places &places,
               Problems &problems) {
  std::string_view section = Value(rule.file, "section");
  if (!slots.contains(section)) {
    problems.Add("section ", section, " has no <!-- rules: ", section,
                 " --> slot in ", TemplatePath(rule.topic));
    return;
  }
  Place("section", section, NumberAt(rule, "order"), rule.path, places,
        problems);
}

// The text of an error of ParseRuleFile, without its code.
std::string WhatIsWrong(const absl::Status &status) {
  std::string text =
      status.ToString(absl::StatusToStringMode::kWithNoExtraData);
  return std::string(absl::StripPrefix(text, "INVALID_ARGUMENT: "));
}

// The keys of the slots of the template `text`, each once.
absl::btree_set<std::string_view> SlotKeys(std::string_view path,
                                           std::string_view text,
                                           RulesRead &read) {
  absl::btree_set<std::string_view> keys;
  for (const Slot &slot : TemplateSlots(text)) {
    if (keys.insert(slot.key).second) continue;
    read.problems.push_back(
        absl::StrCat(path, ": slot ", slot.key, " appears twice"));
  }
  return keys;
}

// Reads the rules at `paths` of `topic`.
void ReadTopic(const FileTexts &files, const std::string &topic,
               const RulePaths &paths, RulesRead &read) {
  std::string template_path = TemplatePath(topic);
  if (!files.contains(template_path)) {
    read.problems.push_back(absl::StrCat(template_path, ": is missing"));
    return;
  }
  absl::btree_set<std::string_view> slots =
      SlotKeys(template_path, TextOf(files, template_path), read);

  Places places;
  for (const auto &[name, files_of_name] : paths) {
    const std::string &path = files_of_name.front();
    Problems problems(path);
    if (files_of_name.size() > 1) {
      problems.Add("is also ", files_of_name.back());
    }
    absl::StatusOr<RuleFile> file = ParseRuleFile(TextOf(files, path));
    if (!file.ok()) {
      problems.Add(WhatIsWrong(file.status()));
    } else {
      RuleEntry rule = {
          .path = path, .topic = topic, .name = name, .file = *std::move(file)};
      CheckRule(rule, problems);
      if (problems.empty()) CheckSlot(rule, slots, places, problems);
      if (problems.empty()) read.rules.push_back(std::move(rule));
    }
    std::move(problems).MoveTo(read.problems);
  }
}

const RuleEntry *absl_nullable FindLead(std::span<const RuleEntry> rules,
                                        std::string_view name) {
  // Of two topics' rules with one name, the later one leads.
  const RuleEntry *lead = nullptr;
  for (const RuleEntry &rule : rules) {
    if (rule.name == name && Has(rule.file, "index_text")) lead = &rule;
  }
  return lead;
}

// Checks that `rule`, if it is on the line of another one, is in its index.
void CheckLead(const RuleEntry &rule, std::span<const RuleEntry> rules,
               Problems &problems) {
  if (!Has(rule.file, "index_with")) return;
  std::string_view name = Value(rule.file, "index_with");
  const RuleEntry *lead = FindLead(rules, name);
  if (lead == nullptr) {
    problems.Add("index_with ", name, " is not a rule with an index_text");
  } else if (Value(lead->file, "index") != Value(rule.file, "index")) {
    problems.Add("index_with ", name, " is in index ",
                 Value(lead->file, "index"), ", not ",
                 Value(rule.file, "index"));
  }
}

// The index keys that `rule` lacks.
std::vector<std::string_view> MissingIndexKeys(const RuleEntry &rule) {
  static constexpr auto kKeys =
      std::to_array<std::string_view>({"index", "index_order"});
  std::vector<std::string_view> missing = KeysThat(rule.file, false, kKeys);
  if (!Has(rule.file, "index_text") && !Has(rule.file, "index_with")) {
    missing.emplace_back("index_text or index_with");
  }
  return missing;
}

void CheckIndexTemplates(const FileTexts &files,
                         std::span<const std::string> indexes,
                         std::vector<std::string> &problems) {
  for (const std::string &index : indexes) {
    std::string path = IndexTemplatePath(index);
    std::vector<std::string_view> lines =
        absl::StrSplit(TextOf(files, path), '\n');
    if (absl::c_linear_search(lines, kIndexSlot)) continue;
    problems.push_back(absl::StrCat(path, ": has no ", kIndexSlot, " line"));
  }
}

// Checks the index keys of the rules. A rule without any is wrong once an index
// has a template, one with some of them always.
void CheckIndexes(const FileTexts &files, RulesRead &read) {
  std::vector<std::string> indexes = IndexNames(files);
  CheckIndexTemplates(files, indexes, read.problems);
  Places places;
  for (const RuleEntry &rule : read.rules) {
    if (IsStub(rule.file)) continue;
    std::vector<std::string_view> missing = MissingIndexKeys(rule);
    constexpr size_t kIndexKeys = 3;
    if (missing.size() == kIndexKeys && indexes.empty()) continue;

    Problems problems(rule.path);
    std::string_view index = Value(rule.file, "index");
    if (!missing.empty()) {
      problems.Add("front matter lacks ", absl::StrJoin(missing, ", "));
    } else if (!absl::c_linear_search(indexes, index)) {
      problems.Add("index ", index, " has no ", IndexTemplatePath(index));
    } else {
      Place("index", index, NumberAt(rule, "index_order"), rule.path, places,
            problems);
      CheckLead(rule, read.rules, problems);
    }
    std::move(problems).MoveTo(read.problems);
  }
}

// ---- Making the pages ---------------------------------------------------

std::string Link(std::string_view label, const RuleEntry &rule) {
  std::string_view root = rule.path.starts_with(kSharedPrefix) ? "" : "/";
  return absl::StrCat("[", label, "](", root, rule.path, ")");
}

std::string TitleLink(const RuleEntry &rule) {
  return Link(EscapeBrackets(Value(rule.file, "title")), rule);
}

// The comment that opens a page, which says what the page is made from.
std::string Header(std::string_view source) {
  return absl::StrCat(
      WrapText(absl::StrCat("<!-- Generated by //tools:rules_gen from ", source,
                            "; do not edit. -->"),
               "     "),
      "\n\n");
}

// The rule's text above its background, and a link to the file if it has one.
std::string ShownText(const RuleEntry &rule) {
  std::string_view body = rule.file.body;
  size_t end = body.find(kBackground);
  std::string text(body.substr(0, end));
  text.erase(text.find_last_not_of('\n') + 1);
  if (end == std::string_view::npos) return text;
  return absl::StrCat(text, " ", Link("details", rule));
}

std::string Bullet(std::string_view text) {
  std::string item = "- ";
  bool first = true;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (!first) absl::StrAppend(&item, line.empty() ? "\n" : "\n  ");
    absl::StrAppend(&item, line);
    first = false;
  }
  return item;
}

using RuleList = std::vector<const RuleEntry *absl_nonnull>;

// The rules that `keep` holds for, in the order of `rules`.
RuleList RulesThat(std::span<const RuleEntry> rules,
                   absl::FunctionRef<bool(const RuleEntry &)> keep) {
  RuleList kept;
  for (const RuleEntry &rule : rules) {
    if (keep(rule)) kept.push_back(&rule);
  }
  return kept;
}

// Sorts by the number at `key`, then by name.
void SortBy(std::string_view key, RuleList &rules) {
  absl::c_sort(rules, [key](const RuleEntry *absl_nonnull a,
                            const RuleEntry *absl_nonnull b) {
    return std::pair(NumberAt(*a, key), a->name) <
           std::pair(NumberAt(*b, key), b->name);
  });
}

// The rules of one slot, sorted: bullets make a list, blocks are paragraphs.
std::string SlotText(std::span<const RuleEntry *absl_nonnull const> rules) {
  std::string text;
  bool after_bullet = false;
  for (const RuleEntry *rule : rules) {
    bool bullet = Value(rule->file, "layout") == "bullet";
    if (!text.empty()) {
      absl::StrAppend(&text, bullet && after_bullet ? "\n" : "\n\n");
    }
    std::string shown = ShownText(*rule);
    absl::StrAppend(&text, bullet ? Bullet(shown) : shown);
    after_bullet = bullet;
  }
  return text;
}

// The rules of `rules` in the slot `key` of `topic`, sorted.
RuleList RulesOfSlot(std::span<const RuleEntry *absl_nonnull const> rules,
                     std::string_view topic, std::string_view key) {
  RuleList members;
  for (const RuleEntry *rule : rules) {
    if (rule->topic == topic && Value(rule->file, "section") == key) {
      members.push_back(rule);
    }
  }
  SortBy("order", members);
  return members;
}

std::string GuidePage(const FileTexts &files, std::string_view topic,
                      std::span<const RuleEntry *absl_nonnull const> rules) {
  std::vector<std::string> lines;
  for (std::string_view line :
       absl::StrSplit(TextOf(files, TemplatePath(topic)), '\n')) {
    std::optional<std::string_view> key = SlotKey(line);
    lines.push_back(key.has_value() ? SlotText(RulesOfSlot(rules, topic, *key))
                                    : std::string(line));
  }
  return absl::StrCat(
      Header(absl::StrCat(kRulesDirectory, topic, "/ (prose in _sections.md)")),
      absl::StrJoin(lines, "\n"));
}

// The end of the code span that starts at `start`: past the next run of as many
// backticks. If there is none, the end of the run at `start`.
size_t CodeSpanEnd(std::string_view text, size_t start) {
  auto run_end = [text](size_t at) {
    return std::min(text.find_first_not_of('`', at), text.size());
  };
  size_t opening_end = run_end(start);
  for (size_t at = text.find('`', opening_end); at != std::string_view::npos;
       at = text.find('`', run_end(at))) {
    if (run_end(at) - at == opening_end - start) return run_end(at);
  }
  return opening_end;
}

// `text` as a list item, wrapped. A code span stays on one line, and so does a
// link that fits on one. A longer link may end a line in its label.
std::string WrapItem(std::string_view text) {
  std::string item(text);
  auto fix_spaces = [&item](size_t start, size_t end) {
    std::replace(item.begin() + static_cast<ptrdiff_t>(start),
                 item.begin() + static_cast<ptrdiff_t>(end), ' ', kFixedSpace);
  };
  for (size_t start = item.find('`'); start != std::string::npos;) {
    size_t end = CodeSpanEnd(item, start);
    fix_spaces(start, end);
    start = item.find('`', end);
  }

  constexpr size_t kIndent = 2;
  static const absl::NoDestructor<RE2> kLink(R"((\[[^\]\n]*\]\([^)\s]*\)))");
  std::string searched = item;
  std::string_view rest = searched;
  std::string_view link;
  while (RE2::FindAndConsume(&rest, *kLink, &link)) {
    if (link.size() + kIndent > kColumns) continue;
    auto start = static_cast<size_t>(link.data() - searched.data());
    fix_spaces(start, start + link.size());
  }
  std::string wrapped = WrapText(absl::StrCat("- ", item), "  ");
  absl::c_replace(wrapped, kFixedSpace, ' ');
  return wrapped;
}

std::string Entry(const RuleEntry &rule) {
  return WrapItem(absl::StrCat(
      TitleLink(rule),
      Value(rule.file, "strength") == "guidance" ? " (guidance)" : ""));
}

// Adds an entry for each of `rules` in `topic`, below the headings of its
// template. Slots that follow each other below one heading have it once.
void AddEntries(const FileTexts &files, std::string_view topic,
                std::span<const RuleEntry *absl_nonnull const> rules,
                std::vector<std::string> &lines) {
  std::optional<std::string_view> above;
  for (const Slot &slot : TemplateSlots(TextOf(files, TemplatePath(topic)))) {
    RuleList members = RulesOfSlot(rules, topic, slot.key);
    if (members.empty()) continue;
    if (above != slot.heading) {
      if (!lines.empty()) lines.emplace_back();
      lines.push_back(absl::StrCat("## ", slot.heading, "\n"));
    }
    above = slot.heading;
    for (const RuleEntry *rule : members) lines.push_back(Entry(*rule));
  }
}

std::string SectionedList(
    const FileTexts &files,
    std::span<const RuleEntry *absl_nonnull const> rules) {
  std::vector<std::string> lines;
  for (const Topic &topic : kTopics) {
    AddEntries(files, topic.name, rules, lines);
  }
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

// The rules that `audience` reads in an index, since no check enforces them.
RuleList UncheckedRulesOf(std::string_view audience,
                          std::span<const RuleEntry> rules) {
  return RulesThat(rules, [audience](const RuleEntry &rule) {
    return !IsChecked(rule) &&
           absl::c_linear_search(List(rule.file, "audience"), audience);
  });
}

std::string AuthorsGuide(const FileTexts &files,
                         std::span<const RuleEntry> rules) {
  return absl::StrCat(
      Header(kAllRules),
      "# Authors' guide to the rules\n\n"
      "Every rule an author follows that no check enforces, by\n"
      "section of the guide. A check says what to do when its rule is broken; "
      "the\nrules that have one are in\n"
      "[the table of checked rules](/docs/rules/mechanized.md).\n\n",
      SectionedList(files, UncheckedRulesOf("author", rules)));
}

std::string ReviewerIndex(const FileTexts &files, std::string_view audience,
                          std::span<const RuleEntry> rules) {
  RuleList own = UncheckedRulesOf(audience, rules);
  return absl::StrCat(
      Header(kAllRules), "# Rules for ", audience,
      " review\n\nThe rules of this kind that no check enforces, by section "
      "of\nthe guide. A rule a check enforces is in\n"
      "[the table of checked rules](/docs/rules/mechanized.md).\n\n",
      own.empty() ? "Every rule of this kind has a check.\n"
                  : SectionedList(files, own));
}

std::string CheckedTable(std::span<const RuleEntry> rules) {
  std::vector<std::string> rows;
  for (const RuleEntry *rule : RulesThat(rules, IsChecked)) {
    rows.push_back(absl::StrCat("| ", TitleLink(*rule), " | `",
                                absl::StrJoin(ChecksOf(*rule), "`, `"), "` |"));
  }
  return absl::StrCat(Header(kAllRules),
                      "# Rules a check enforces\n\n"
                      "| Rule | Check |\n|---|---|\n",
                      absl::StrJoin(rows, "\n"), "\n");
}

bool SaysWhen(const RuleEntry &rule) { return Has(rule.file, "applies_when"); }

std::string UseIndex(std::span<const RuleEntry> rules) {
  std::vector<std::pair<std::string_view, std::string>> items;
  for (const RuleEntry *rule : RulesThat(rules, SaysWhen)) {
    std::string_view when = Value(rule->file, "applies_when");
    when = when.substr(0, when.find_last_not_of('.') + 1);
    items.emplace_back(when, TitleLink(*rule));
  }
  absl::c_sort(items);
  std::string page = absl::StrCat(
      Header(kAllRules),
      "# When each rule applies\n\n"
      "Read the rules whose line fits what you are about to do. Only\n"
      "the rules that say when they apply are here.\n\n");
  for (const auto &[when, link] : items) {
    absl::StrAppend(&page, WrapItem(absl::StrCat(when, ": ", link)), "\n");
  }
  return page;
}

// The link of a rule in a topic index. Its label is the rule's index_label,
// else its title if `titled`, else its topic, with the section for the style
// guide, whose sections have numbers.
std::string IndexLink(const RuleEntry &rule, bool titled) {
  std::string link;
  if (Has(rule.file, "index_label")) {
    link = Link(Value(rule.file, "index_label"), rule);
  } else if (titled) {
    link = TitleLink(rule);
  } else {
    const auto *topic = absl::c_find_if(
        kTopics, [&rule](const Topic &one) { return one.name == rule.topic; });
    // ReadRules reads the rules of these topics only.
    link =
        Link(rule.topic == "style"
                 ? absl::StrCat(topic->label, " ", Value(rule.file, "section"))
                 : std::string(topic->label),
             rule);
  }
  if (!Has(rule.file, "index_note")) return link;
  return absl::StrCat(link, " ", Value(rule.file, "index_note"));
}

// The line of `lead` with the links of those of its rules that no check
// enforces, or nothing if each has a check.
std::optional<std::string> IndexLine(const RuleEntry &lead,
                                     std::span<const RuleEntry> rules) {
  RuleList members = RulesThat(rules, [&lead](const RuleEntry &rule) {
    return Value(rule.file, "index_with") == lead.name;
  });
  SortBy("index_order", members);
  members.insert(members.begin(), &lead);
  std::string_view text = Value(lead.file, "index_text");
  bool titled = text.ends_with(':');
  std::vector<std::string> links;
  for (const RuleEntry *rule : members) {
    if (!IsChecked(*rule)) links.push_back(IndexLink(*rule, titled));
  }
  if (links.empty()) return std::nullopt;
  return WrapItem(
      absl::StrCat(text, " ", absl::StrJoin(links, ", "), titled ? "." : ""));
}

std::string IndexPage(const FileTexts &files, std::string_view index,
                      std::span<const RuleEntry> rules) {
  RuleList leads = RulesThat(rules, [index](const RuleEntry &rule) {
    return Has(rule.file, "index_text") && Value(rule.file, "index") == index;
  });
  SortBy("index_order", leads);
  std::vector<std::string> lines;
  for (const RuleEntry *lead : leads) {
    std::optional<std::string> line = IndexLine(*lead, rules);
    if (line.has_value()) lines.push_back(*std::move(line));
  }
  std::string path = IndexTemplatePath(index);
  return absl::StrCat(
      Header(absl::StrCat(path, " and the rules' front matter")),
      absl::StrReplaceAll(TextOf(files, path),
                          {{kIndexSlot, absl::StrJoin(lines, "\n")}}));
}

// The audiences of the rules that have a reviewer index. An author has the
// authors' guide, and the orchestrator reads its rules in index-process.md.
absl::btree_set<std::string_view> ReviewingAudiences(
    std::span<const RuleEntry> rules) {
  absl::btree_set<std::string_view> audiences;
  for (const RuleEntry &rule : rules) {
    for (std::string_view audience : List(rule.file, "audience")) {
      audiences.insert(audience);
    }
  }
  audiences.erase("author");
  audiences.erase("orchestrator");
  return audiences;
}

}  // namespace

bool IsOnlyRunByOthers(std::string_view label) {
  return (label.starts_with("//checks:") && label.ends_with(".bzl")) ||
         label == "//tools:style_matchers_test" ||
         label == "//tools/own_mistakes:own_mistakes" ||
         label == "groundrules:module_pins" ||
         label == "groundrules:shell_sleeps" ||
         label == "groundrules:time_verdicts" ||
         label == "groundrules:twin_tests" ||
         label == "groundrules:uncached_tests" ||
         label == "groundrules:unrun_tests";
}

std::string_view OwnCheck(std::string_view label) {
  if (label == "//tools/banned_symbols:banned_symbols_test.bzl") {
    return "//tools:banned_symbols_test";
  }
  if (label == "//tools/agents:bash_guard_test") {
    return "//tools/agents:hook_test";
  }
  if (label == "//tools/coverage:diff_coverage_test") {
    return "//tools/diff_coverage:check_test";
  }
  if (label == "groundrules:totw_citations") {
    return "//tools:totw_citations_test";
  }
  // The lint is bedrock's, and its options must be, too.
  if (label == "//tools:style_matchers_test") {
    return "//tools:lint_config_test";
  }
  return label;
}

std::string SharedRulePath(std::string_view path) {
  return absl::StrCat(
      kSharedPrefix,
      path.substr(std::min(path.rfind(kRulesDirectory), path.size())));
}

std::vector<std::string> GuidePagePaths() {
  std::vector<std::string> paths;
  for (const Topic &topic : kTopics) {
    if (!topic.page.empty()) paths.emplace_back(topic.page);
  }
  return paths;
}

RulesRead ReadRules(const FileTexts &files) {
  RulesRead read;
  for (const auto &[topic, paths] : RulesByTopic(files)) {
    if (absl::c_none_of(kTopics, [&topic](const Topic &one) {
          return one.name == topic;
        })) {
      read.problems.push_back(absl::StrCat(
          kRulesDirectory, topic, ": is no topic that tools/rules_gen.cc has"));
      continue;
    }
    ReadTopic(files, topic, paths, read);
  }

  absl::btree_set<std::string> ids;
  for (const RuleEntry &rule : read.rules) ids.insert(Id(rule));
  for (const RuleEntry &rule : read.rules) {
    for (const std::string &one : List(rule.file, "exception_to")) {
      if (ids.contains(one)) continue;
      read.problems.push_back(
          absl::StrCat(rule.path, ": exception_to ", one, " is no rule"));
    }
  }
  CheckIndexes(files, read);
  return read;
}

FileTexts RulePages(const FileTexts &files) {
  std::vector<RuleEntry> rules = ReadRules(files).rules;
  FileTexts pages;
  if (rules.empty()) return pages;

  RuleList all = RulesThat(rules, [](const RuleEntry &) { return true; });
  for (const Topic &topic : kTopics) {
    if (topic.page.empty() ||
        absl::c_none_of(rules, [&](const RuleEntry &rule) {
          return rule.topic == topic.name;
        })) {
      continue;
    }
    pages[topic.page] = GuidePage(files, topic.name, all);
  }
  pages[kAuthorsGuide] = AuthorsGuide(files, rules);
  for (std::string_view audience : ReviewingAudiences(rules)) {
    pages[absl::StrCat(kReviewerPrefix, audience, ".md")] =
        ReviewerIndex(files, audience, rules);
  }
  pages[kCheckedTable] = CheckedTable(rules);
  if (absl::c_any_of(rules, SaysWhen)) pages[kUseIndex] = UseIndex(rules);
  for (const std::string &index : IndexNames(files)) {
    pages[absl::StrCat(kRulesDirectory, "index-", index, ".md")] =
        IndexPage(files, index, rules);
  }
  return pages;
}

std::vector<StalePage> StaleRulePages(const FileTexts &files) {
  FileTexts pages = RulePages(files);
  std::vector<StalePage> stale;
  for (const auto &[path, page] : pages) {
    auto found = files.find(path);
    if (found == files.end()) {
      stale.push_back({.path = path, .reason = "is missing"});
    } else if (found->second != page) {
      stale.push_back({.path = path, .reason = "is stale"});
    }
  }
  static const absl::NoDestructor<RE2> kIndexPage(
      "docs/rules/(when|(reviewer|index)-[a-z0-9-]+)[.]md");
  for (const auto &[path, text] : files) {
    if (RE2::FullMatch(path, *kIndexPage) && !pages.contains(path)) {
      stale.push_back({.path = path,
                       .reason = "is generated from no rule",
                       .orphan = true});
    }
  }
  return stale;
}

std::string WrapText(std::string_view text, std::string_view indent) {
  std::string wrapped;
  size_t column = 0;
  for (std::string_view word :
       absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty())) {
    if (column > 0 && column + 1 + word.size() > kColumns) {
      absl::StrAppend(&wrapped, "\n", indent);
      column = indent.size();
    } else if (column > 0) {
      absl::StrAppend(&wrapped, " ");
      ++column;
    }
    absl::StrAppend(&wrapped, word);
    column += word.size();
  }
  return wrapped;
}

std::string EscapeBrackets(std::string_view title) {
  return absl::StrReplaceAll(title, {{"[", "\\["}, {"]", "\\]"}});
}

}  // namespace dcfs
