// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/graph_diff.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/inlined_vector.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "tools/graph_attributes.h"

namespace dcfs {
namespace {

constexpr std::string_view kRegenerate =
    "the graph is the output of `bazel query --noimplicit_deps "
    "--output=streamed_jsonproto \"filter('^//', deps(set(ROOTS)))\"`, "
    "one JSON object per line";

// A JSON value of a line of the stream, read by simdjson's DOM parser (a line
// went through protobuf's Struct before, which took 28 s of the 29 s it takes
// to read this repository's graph: row F1616); empty where a field is absent.
using Json = std::optional<simdjson::dom::element>;

// The value if it is there and of `type`, else null.
const simdjson::dom::element *As(const Json &json,
                                 simdjson::dom::element_type type) {
  if (!json.has_value() || json->type() != type) return nullptr;
  return &*json;
}

bool IsObject(const Json &json) {
  return As(json, simdjson::dom::element_type::OBJECT) != nullptr;
}

// A field of an object; an absent one is the empty Json, whose accessors give
// "", false, 0 and empty lists.
Json Field(const Json &object, std::string_view name) {
  const simdjson::dom::element *members =
      As(object, simdjson::dom::element_type::OBJECT);
  simdjson::dom::element field;
  if (members == nullptr ||
      members->at_key(name).get(field) != simdjson::SUCCESS) {
    return std::nullopt;
  }
  return field;
}

// The string of a value; "" if it is not one.
std::string StringOf(const Json &json) {
  std::string_view string;
  const simdjson::dom::element *element =
      As(json, simdjson::dom::element_type::STRING);
  if (element != nullptr) static_cast<void>(element->get(string));
  return std::string(string);
}

bool BoolOf(const Json &json) {
  bool value = false;
  const simdjson::dom::element *element =
      As(json, simdjson::dom::element_type::BOOL);
  if (element != nullptr) static_cast<void>(element->get(value));
  return value;
}

// The elements of a list; none if it is not one.
std::vector<Json> ListOf(const Json &json) {
  std::vector<Json> elements;
  simdjson::dom::array array;
  const simdjson::dom::element *element =
      As(json, simdjson::dom::element_type::ARRAY);
  if (element == nullptr) return elements;
  static_cast<void>(element->get(array));
  for (simdjson::dom::element item : array) elements.emplace_back(item);
  return elements;
}

// The string of a field; "" if it is absent or not a string.
std::string StringField(const Json &object, std::string_view name) {
  return StringOf(Field(object, name));
}

// The strings of a list field; absent is empty, as Bazel prints an empty list.
std::vector<std::string> StringsField(const Json &object,
                                      std::string_view name) {
  std::vector<std::string> strings;
  for (const Json &element : ListOf(Field(object, name))) {
    strings.push_back(StringOf(element));
  }
  return strings;
}

// The pairs of a dict field (`{"key": K, "value": V}` objects).
absl::btree_map<std::string, std::string> DictField(const Json &object,
                                                    std::string_view name) {
  absl::btree_map<std::string, std::string> pairs;
  for (const Json &pair : ListOf(Field(object, name))) {
    pairs[StringField(pair, "key")] = StringField(pair, "value");
  }
  return pairs;
}

// How deep a line may nest: the object is the first level.
constexpr int kMaxDepth = 100;

// The keys of an object that a check holds without allocating: most have
// fewer.
constexpr size_t kInlineKeys = 32;

// Why a line is refused, if it is: what the tool does not read though simdjson
// does (a library takes the last of two equal keys, or a float, or a depth of
// a thousand). The refusals simdjson makes itself are those of the parse.
// `depth` is the level of `value`.
// NOLINTBEGIN(misc-no-recursion): a value holds values, to kMaxDepth.
std::string_view WhyRefused(const simdjson::dom::element &value, int depth) {
  using simdjson::dom::element_type;
  switch (value.type()) {
    case element_type::DOUBLE:
    case element_type::UINT64:
      return "a number that is not an integer of 32 bits";
    case element_type::INT64: {
      int64_t number = 0;
      static_cast<void>(value.get(number));
      if (number < std::numeric_limits<int>::min() ||
          number > std::numeric_limits<int>::max()) {
        return "a number that is not an integer of 32 bits";
      }
      return "";
    }
    case element_type::ARRAY:
    case element_type::OBJECT:
      break;
    default:
      return "";
  }
  if (depth > kMaxDepth) return "nested deeper than 100 levels";
  simdjson::dom::array array;
  if (value.get(array) == simdjson::SUCCESS) {
    for (simdjson::dom::element element : array) {
      std::string_view why = WhyRefused(element, depth + 1);
      if (!why.empty()) return why;
    }
    return "";
  }
  simdjson::dom::object object;
  static_cast<void>(value.get(object));
  absl::InlinedVector<std::string_view, kInlineKeys> keys;
  for (auto [key, element] : object) {
    keys.push_back(key);
    std::string_view why = WhyRefused(element, depth + 1);
    if (!why.empty()) return why;
  }
  std::ranges::sort(keys);
  if (std::ranges::adjacent_find(keys) != keys.end()) {
    return "a duplicate key in an object";
  }
  return "";
}

// NOLINTEND(misc-no-recursion)

bool IsTestClass(std::string_view rule_class) {
  return rule_class == "test_suite" || absl::EndsWith(rule_class, "_test");
}

// Bazel's timeout of a test that sets none: its size's.
std::string_view TimeoutOfSize(std::string_view size) {
  if (size == "small") return "short";
  if (size == "large") return "long";
  if (size == "enormous") return "eternal";
  return "moderate";
}

// The branches of each of the data, srcs and actual attributes of a rule.
using Inputs = std::vector<std::vector<Branch>>;

// A filegroup or an alias: what its label stands for, in a data or srcs.
struct Plain {
  std::vector<std::string> inputs;
  std::string selected;  // an attribute that is a select(), if any
};

absl::Status Refuse(size_t line_number, std::string_view why) {
  return absl::InvalidArgumentError(
      absl::StrCat("graph line ", line_number, ": ", why, "; ", kRegenerate));
}

// The scalar attributes of a test rule; false if `name` is not one.
bool ReadScalar(const std::string &name, const Json &attribute,
                TestRecord &record) {
  if (name == graph_attribute::kSize) {
    record.size = StringField(attribute, "stringValue");
  } else if (name == graph_attribute::kTimeout) {
    record.timeout = StringField(attribute, "stringValue");
    record.timeout_explicit = BoolOf(Field(attribute, "explicitlySpecified"));
  } else if (name == graph_attribute::kFlaky) {
    record.flaky = BoolOf(Field(attribute, "booleanValue"));
  } else if (name == graph_attribute::kLocal) {
    record.local = BoolOf(Field(attribute, "booleanValue"));
  } else if (name == graph_attribute::kShardCount) {
    Json count = Field(attribute, "intValue");
    const simdjson::dom::element *element =
        As(count, simdjson::dom::element_type::INT64);
    int64_t number = 0;
    if (element != nullptr) {
      static_cast<void>(element->get(number));
      record.shard_count = static_cast<int>(number);
    }
  } else {
    return false;
  }
  return true;
}

constexpr std::string_view kDefaultCondition = "//conditions:default";

// The strings of a branch's value: a list, or the one string of a STRING.
std::vector<std::string> ValuesOf(const Json &holder) {
  std::vector<std::string> values = StringsField(holder, "stringListValue");
  const std::string &single = StringField(holder, "stringValue");
  if (values.empty() && !single.empty()) values.push_back(single);
  return values;
}

// The branches of a list attribute: its select() read entry by entry when the
// query kept the selects, else the one default branch.
std::vector<Branch> BranchesOf(const Json &attribute) {
  std::vector<Branch> branches;
  const Json &selector = Field(attribute, "selectorList");
  if (IsObject(selector)) {
    size_t element = 0;
    for (const Json &part : ListOf(Field(selector, "elements"))) {
      for (const Json &entry : ListOf(Field(part, "entries"))) {
        branches.push_back({.element = element,
                            .condition = StringField(entry, "label"),
                            .values = ValuesOf(entry)});
      }
      ++element;
    }
    return branches;
  }
  branches.push_back({.condition = std::string(kDefaultCondition),
                      .values = ValuesOf(attribute)});
  return branches;
}

// The elements of a dict attribute: its select() read entry by entry when the
// query kept the selects, else the one default dict. A plain dict among a
// select()'s elements is the query's own entry for it.
DictElements DictElementsOf(const Json &attribute) {
  DictElements elements;
  const Json &selector = Field(attribute, "selectorList");
  if (!IsObject(selector)) {
    elements.push_back({{std::string(kDefaultCondition),
                         DictField(attribute, "stringDictValue")}});
    return elements;
  }
  for (const Json &part : ListOf(Field(selector, "elements"))) {
    DictElement &element = elements.emplace_back();
    for (const Json &entry : ListOf(Field(part, "entries"))) {
      element[StringField(entry, "label")] =
          DictField(entry, "stringDictValue");
    }
  }
  return elements;
}

// The values under each condition, joined over the elements in order.
using Joined = absl::btree_map<std::string, std::vector<std::string>>;

// The values of `branches` under each of `conditions`: each element of the
// concatenation gives its own branch for the condition, or else its default
// branch (an element that has neither gives nothing; a plain list is a default
// branch only). No args is the empty list under every condition.
Joined JoinBranches(const std::vector<Branch> &args,
                    const absl::btree_set<std::string> &conditions) {
  std::vector<absl::btree_map<std::string, const std::vector<std::string> *>>
      elements;
  for (const Branch &branch : args) {
    if (elements.size() <= branch.element) elements.resize(branch.element + 1);
    elements[branch.element][branch.condition] = &branch.values;
  }
  Joined joined;
  for (const std::string &condition : conditions) {
    std::vector<std::string> &list = joined[condition];
    for (const auto &element : elements) {
      auto chosen = element.find(condition);
      if (chosen == element.end()) chosen = element.find(kDefaultCondition);
      if (chosen != element.end()) {
        list.insert(list.end(), chosen->second->begin(), chosen->second->end());
      }
    }
  }
  return joined;
}

// `value`, or `value [condition]` where the condition is not the default.
std::string Keyed(const std::string &condition, const std::string &value) {
  if (condition == kDefaultCondition) return value;
  return absl::StrCat(value, " [", condition, "]");
}

// A constraint as `@platforms//:incompatible`: the query prints `@@` for the
// main repository's own name for a module.
std::string Canonical(std::string label) {
  if (absl::StartsWith(label, "@@")) label.erase(0, 1);
  return label;
}

// The elements of the attributes `attributes`: each element of each
// concatenation is the set of values of each of its conditions.
Elements ElementsOf(const Inputs &attributes, bool canonical) {
  Elements elements;
  for (const std::vector<Branch> &branches : attributes) {
    size_t first = elements.size();
    for (const Branch &branch : branches) {
      if (elements.size() <= first + branch.element) {
        elements.resize(first + branch.element + 1);
      }
      absl::btree_set<std::string> &set =
          elements[first + branch.element][branch.condition];
      for (const std::string &value : branch.values) {
        set.insert(canonical ? Canonical(value) : value);
      }
    }
  }
  return elements;
}

// Puts the keyed values of `branches` into `set`.
void InsertKeyed(const std::vector<Branch> &branches,
                 absl::btree_set<std::string> &set) {
  for (const Branch &branch : branches) {
    for (const std::string &value : branch.values) {
      set.insert(Keyed(branch.condition, value));
    }
  }
}

// The list, dict and label attributes of a rule; `inputs` takes the labels
// of data and srcs (and an alias's `actual`) with the condition they are
// under.
void ReadCollection(const std::string &name, const Json &attribute,
                    TestRecord &record, Inputs &inputs) {
  std::vector<Branch> branches = BranchesOf(attribute);
  if (name == graph_attribute::kTests) {
    InsertKeyed(branches, record.explicit_members);
    InsertKeyed(branches, record.members);
  } else if (name == graph_attribute::kImplicitTests) {
    InsertKeyed(branches, record.members);
  } else if (name == graph_attribute::kTags) {
    InsertKeyed(branches, record.tags);
  } else if (name == graph_attribute::kTargetCompatibleWith) {
    record.target_compatible_with = ElementsOf({branches}, true);
  } else if (name == graph_attribute::kDeps) {
    record.deps = ElementsOf({branches}, false);
  } else if (name == graph_attribute::kArgs) {
    record.args = std::move(branches);
  } else if (name == graph_attribute::kExecProperties) {
    record.exec_properties = DictField(attribute, "stringDictValue");
  } else if (name == graph_attribute::kEnv) {
    record.env = DictElementsOf(attribute);
  } else if (name == graph_attribute::kActual ||
             name == graph_attribute::kData || name == graph_attribute::kSrcs) {
    inputs.push_back(std::move(branches));
  }
}

constexpr std::string_view kRule = "docs/rules/process/test-weakening.md";

// The attributes of a test the tool reads as one value, not branch by branch.
constexpr std::string_view kReadWhole[] = {
    graph_attribute::kSize,       graph_attribute::kTimeout,
    graph_attribute::kFlaky,      graph_attribute::kLocal,
    graph_attribute::kShardCount, graph_attribute::kExecProperties,
};

// The attributes of a filegroup or an alias the tool takes the labels of.
constexpr std::string_view kReadAsLabels[] = {
    graph_attribute::kSrcs, graph_attribute::kData, graph_attribute::kActual};

bool IsReadWhole(std::string_view name) {
  return std::ranges::find(kReadWhole, name) != std::end(kReadWhole);
}

bool IsReadAsLabels(std::string_view name) {
  return std::ranges::find(kReadAsLabels, name) != std::end(kReadAsLabels);
}

// Refuses the graph: `attribute` of `label` is a select() the tool would read
// wrongly (as empty, or as one list of every branch), and says so.
absl::Status RefuseSelect(std::string_view label, std::string_view attribute) {
  return absl::InvalidArgumentError(absl::StrCat(
      label, ": its ", attribute,
      " is a select(), which tools/graph_diff.cc does not read branch by "
      "branch; fix: take the select off ",
      attribute, ", or teach tools/graph_diff.cc to read it; see ", kRule));
}

// Refuses the graph: `test` reaches `label`, a filegroup or an alias whose
// `attribute` is a select(), which the tool would merge into one union.
absl::Status RefuseReached(std::string_view test, std::string_view label,
                           std::string_view attribute) {
  return absl::InvalidArgumentError(absl::StrCat(
      test, ": its data and srcs reach ", label, ", whose ", attribute,
      " is a select(), which tools/graph_diff.cc does not read branch by "
      "branch; fix: take the select off ",
      attribute, " of ", label, ", or teach tools/graph_diff.cc to read it; ",
      "see ", kRule));
}

// Fills `record` from the attributes of a rule, and `inputs` with the labels
// its data and srcs name. `plain` is a filegroup or an alias, whose labels are
// all it is read for: an attribute of it that is a select() is put in
// `selected`, for the tests that reach it to refuse. The name of an attribute
// of a test that is a select() and is read whole is returned, for the caller
// to refuse the graph with.
std::string ReadAttributes(const Json &rule, bool plain, TestRecord &record,
                           Inputs &inputs, std::string &selected) {
  for (const Json &attribute : ListOf(Field(rule, "attribute"))) {
    const std::string &name = StringField(attribute, "name");
    if (IsObject(Field(attribute, "selectorList"))) {
      if (plain && IsReadAsLabels(name)) selected = name;
      if (!plain && IsReadWhole(name)) return name;
    }
    if (!ReadScalar(name, attribute, record)) {
      ReadCollection(name, attribute, record, inputs);
    }
  }
  return "";
}

// What a label stands for: its files, and the first filegroup or alias on the
// way that has a select(), with the attribute.
struct Expanded {
  absl::btree_set<std::string> files;
  std::string select_label;
  std::string select_attribute;
};

// The files of one label: itself, unless it is a filegroup or an alias, which
// stand for what they hold. A filegroup is taken once, which ends a cycle.
Expanded ExpandOne(const absl::flat_hash_map<std::string, Plain> &plain,
                   const std::string &start) {
  Expanded expanded;
  absl::flat_hash_set<std::string> seen;
  std::vector<std::string> pending = {start};
  while (!pending.empty()) {
    std::string label = std::move(pending.back());
    pending.pop_back();
    auto rule = plain.find(label);
    if (rule == plain.end()) {
      expanded.files.insert(std::move(label));
    } else if (seen.insert(label).second) {
      if (!rule->second.selected.empty()) {
        expanded.select_label = label;
        expanded.select_attribute = rule->second.selected;
      }
      pending.insert(pending.end(), rule->second.inputs.begin(),
                     rule->second.inputs.end());
    }
  }
  return expanded;
}

// What each filegroup or alias label expands to, once.
using Expansions = absl::flat_hash_map<std::string, Expanded>;

// The files of the labels of each element of `test`; refuses a label that
// reaches a select().
absl::StatusOr<Elements> ExpandUnderConditions(
    const std::string &test,
    const absl::flat_hash_map<std::string, Plain> &plain,
    Expansions &expansions, const Inputs &inputs) {
  Elements files = ElementsOf(inputs, false);
  for (Element &element : files) {
    for (auto &[condition, labels] : element) {
      absl::btree_set<std::string> expanded_files;
      for (const std::string &label : labels) {
        auto [expanded, fresh] = expansions.try_emplace(label);
        if (fresh) expanded->second = ExpandOne(plain, label);
        if (!expanded->second.select_label.empty()) {
          return RefuseReached(test, expanded->second.select_label,
                               expanded->second.select_attribute);
        }
        expanded_files.insert(expanded->second.files.begin(),
                              expanded->second.files.end());
      }
      labels = std::move(expanded_files);
    }
  }
  return files;
}

constexpr std::string_view kWaiver = "say why in a `Weakens: REASON` trailer";

// The tags whose gain makes a test run less, or less strictly: `manual` and
// `postsubmit` take it out of a presubmit's run, `flaky` lets it fail,
// `external`, `local` and `no-sandbox` let it read what Bazel does not fence.
// The tags that only change where a test runs (exclusive, the cache and
// network ones, no-remote-exec: tools/cache_trust_allow.txt) are not here;
// nor are `xfstests` and `quiet-only`, which other CI jobs run
// (tools/ci_test_driver.cc, .github/ci/noisy.sh).
constexpr std::string_view kWeakeningTags[] = {
    "manual", "postsubmit", "flaky", "external", "local", "no-sandbox",
};

constexpr std::string_view kSizes[] = {"small", "medium", "large", "enormous"};
constexpr std::string_view kTimeouts[] = {"short", "moderate", "long",
                                          "eternal"};

// The place of `value` in `order`; a value not in it is past the end.
size_t Rank(std::span<const std::string_view> order, std::string_view value) {
  return static_cast<size_t>(std::ranges::find(order, value) - order.begin());
}

void Add(std::vector<GraphFinding> &findings, const std::string &label,
         GraphFindingKind kind, std::string what, std::string_view fix) {
  findings.push_back({.label = label,
                      .kind = kind,
                      .what = std::move(what),
                      .fix = absl::StrCat(fix, ", or ", kWaiver)});
}

constexpr std::string_view kExpectedSkipsFlag = "--expected-skips=";
// Names a finding lists before it says "and N more".
constexpr size_t kListed = 5;

// The first names of `names`, and how many more there are.
std::string Listed(const std::vector<std::string> &names) {
  if (names.size() <= kListed) return absl::StrJoin(names, ", ");
  return absl::StrCat(
      absl::StrJoin(names.begin(), names.begin() + kListed, ", "), " and ",
      names.size() - kListed, " more");
}

// shard_count 0 and -1 leave it to Bazel, which runs one shard.
std::string ShardsOf(int shard_count) {
  return absl::StrCat(shard_count <= 0 ? 1 : shard_count);
}

// The args' conditions of both sides, and the default: the conditions the
// two lists are compared under.
absl::btree_set<std::string> ArgsConditions(const std::vector<Branch> &before,
                                            const std::vector<Branch> &after) {
  absl::btree_set<std::string> conditions = {std::string(kDefaultCondition)};
  for (const std::vector<Branch> *args : {&before, &after}) {
    for (const Branch &branch : *args) conditions.insert(branch.condition);
  }
  return conditions;
}

// The `--expected-skips=` names of one condition's args, as a set; `?NAME`
// stays as it is.
absl::btree_set<std::string> ExpectedSkips(
    const std::vector<std::string> &args) {
  absl::btree_set<std::string> names;
  for (const std::string &arg : args) {
    std::string_view rest = arg;
    if (!absl::ConsumePrefix(&rest, kExpectedSkipsFlag)) continue;
    for (std::string_view name : absl::StrSplit(rest, ',', absl::SkipEmpty())) {
      names.insert(std::string(name));
    }
  }
  return names;
}

// The ordered entries of one condition's args but the `--expected-skips=`
// ones, which are a set of names and so are told from the rest by their
// prefix.
std::vector<std::string> Remainder(const std::vector<std::string> &args) {
  std::vector<std::string> entries;
  for (const std::string &arg : args) {
    if (!absl::StartsWith(arg, kExpectedSkipsFlag)) entries.push_back(arg);
  }
  return entries;
}

// The entries of `from` beyond the copies `other` has, sorted.
std::vector<std::string> Surplus(const std::vector<std::string> &from,
                                 const std::vector<std::string> &other) {
  absl::btree_map<std::string, int> spare;
  for (const std::string &entry : other) ++spare[entry];
  absl::btree_set<std::string> surplus;
  for (const std::string &entry : from) {
    if (spare[entry] > 0) {
      --spare[entry];
    } else {
      surplus.insert(entry);
    }
  }
  return {surplus.begin(), surplus.end()};
}

// How one condition's args changed.
std::string ListChange(const std::vector<std::string> &was,
                       const std::vector<std::string> &now) {
  std::vector<std::string> parts;
  std::vector<std::string> dropped = Surplus(was, now);
  std::vector<std::string> added = Surplus(now, was);
  if (!dropped.empty()) parts.push_back("dropped " + Listed(dropped));
  if (!added.empty()) parts.push_back("added " + Listed(added));
  if (parts.empty()) parts.emplace_back("reordered");
  return absl::StrJoin(parts, "; ");
}

// The conditions a change holds under, and what it is.
using Grouped = std::vector<std::pair<std::string, std::vector<std::string>>>;

// Adds `condition` to the entry of `what`.
void Group(Grouped &grouped, const std::string &what,
           const std::string &condition) {
  auto same = std::ranges::find(grouped, what, &Grouped::value_type::first);
  if (same == grouped.end()) {
    grouped.emplace_back(what, std::vector<std::string>{condition});
  } else {
    same->second.push_back(condition);
  }
}

// `[c1, c2]`, or nothing where a change holds under every condition (or there
// is only the default).
std::string Under(const std::vector<std::string> &holds, size_t of) {
  if (holds.size() == of) return "";
  return absl::StrCat("[", absl::StrJoin(holds, ", "), "]");
}

// The change texts of `grouped`, each with the conditions it holds under.
std::vector<std::string> Described(const Grouped &grouped, size_t conditions,
                                   bool name_first) {
  std::vector<std::string> texts;
  for (const auto &[what, holds] : grouped) {
    std::string where = Under(holds, conditions);
    if (where.empty()) {
      texts.push_back(what);
    } else {
      texts.push_back(name_first ? absl::StrCat(what, " ", where)
                                 : absl::StrCat(where, " ", what));
    }
  }
  return texts;
}

// The expected skips each condition of `now` has that `was` has not, by name
// with the conditions it is grown under.
void GrownSkips(const std::string &condition,
                const std::vector<std::string> &was,
                const std::vector<std::string> &now, Grouped &grown) {
  absl::btree_set<std::string> had = ExpectedSkips(was);
  for (const std::string &name : ExpectedSkips(now)) {
    if (!had.contains(name)) Group(grown, name, condition);
  }
}

// Any change of the args list under any condition, and the expected skips
// grown (a name removed is silent). A change that holds under several
// conditions, or under all, is one text naming them.
void DiffArgs(const std::string &label, const TestRecord &before,
              const TestRecord &after, std::vector<GraphFinding> &findings) {
  absl::btree_set<std::string> conditions =
      ArgsConditions(before.args, after.args);
  Joined was = JoinBranches(before.args, conditions);
  Joined now = JoinBranches(after.args, conditions);
  Grouped changes;
  Grouped grown;
  for (const std::string &condition : conditions) {
    std::vector<std::string> then = Remainder(was[condition]);
    std::vector<std::string> later = Remainder(now[condition]);
    if (then != later) Group(changes, ListChange(then, later), condition);
    GrownSkips(condition, was[condition], now[condition], grown);
  }
  if (!changes.empty()) {
    Add(findings, label, GraphFindingKind::kArgs,
        absl::StrCat(
            "its args changed: ",
            absl::StrJoin(Described(changes, conditions.size(), false), " / ")),
        "put them back");
  }
  if (!grown.empty()) {
    std::vector<std::string> names = Described(grown, conditions.size(), true);
    std::ranges::sort(names);
    Add(findings, label, GraphFindingKind::kExpectedSkips,
        absl::StrCat("its expected skips grew by ", Listed(names)),
        "take the names out of expected_skips");
  }
}

// The keys of a dict removed or given another value, and (if `added_too`)
// the keys added, each as a text, in key order.
std::vector<std::string> DictChanges(
    const absl::btree_map<std::string, std::string> &before,
    const absl::btree_map<std::string, std::string> &after, bool added_too) {
  std::vector<std::string> changes;
  for (const auto &[key, value] : before) {
    auto now = after.find(key);
    if (now == after.end()) {
      changes.push_back(absl::StrCat(key, " (removed)"));
    } else if (now->second != value) {
      changes.push_back(
          absl::StrCat(key, " (was ", value, ", now ", now->second, ")"));
    }
  }
  if (added_too) {
    for (const auto &[key, value] : after) {
      if (!before.contains(key)) {
        changes.push_back(absl::StrCat(key, " (added)"));
      }
    }
  }
  return changes;
}

// A key of a dict removed, or with another value.
void DiffDict(const std::string &label, std::string_view attribute,
              GraphFindingKind kind,
              const absl::btree_map<std::string, std::string> &before,
              const absl::btree_map<std::string, std::string> &after,
              std::vector<GraphFinding> &findings) {
  std::vector<std::string> lost = DictChanges(before, after, false);
  if (lost.empty()) return;
  Add(findings, label, kind,
      absl::StrCat("its ", attribute, " lost or changed ", Listed(lost)),
      "restore it");
}

// The elements of `before` that `after` lacks.
std::vector<std::string> Lost(const absl::btree_set<std::string> &before,
                              const absl::btree_set<std::string> &after) {
  std::vector<std::string> lost;
  for (const std::string &element : before) {
    if (!after.contains(element)) lost.push_back(element);
  }
  return lost;
}

// The most combinations of the selects of one attribute that are compared.
constexpr size_t kMaxCombinations = 4096;

using Combination = absl::btree_set<std::string>;  // the conditions that hold

// The sets of the conditions the elements of either side name, one set for
// each distinct select.
std::vector<Combination> SelectsOf(const Elements &before,
                                   const Elements &after) {
  absl::btree_set<Combination> selects;
  for (const Elements *side : {&before, &after}) {
    for (const Element &element : *side) {
      Combination keys;
      for (const auto &[condition, values] : element) {
        if (condition != kDefaultCondition) keys.insert(condition);
      }
      if (!keys.empty()) selects.insert(std::move(keys));
    }
  }
  return {selects.begin(), selects.end()};
}

// How many ways there are to choose a condition, or none, of each select.
size_t CombinationsOf(const std::vector<Combination> &selects) {
  size_t count = 1;
  for (const Combination &select : selects) {
    count *= select.size() + 1;
    if (count > kMaxCombinations) break;
  }
  return count;
}

// Whether the conditions of `combination` name two of one select, which no
// configuration can hold.
bool Contradicts(const Combination &combination,
                 const std::vector<Combination> &selects) {
  return std::ranges::any_of(selects, [&](const Combination &select) {
    size_t held = 0;
    for (const std::string &condition : select) {
      held += combination.contains(condition);
    }
    return held > 1;
  });
}

// The combinations of conditions that can hold at once: a choice of one
// condition, or none, from each select.
std::vector<Combination> CombinationsHolding(
    const std::vector<Combination> &selects) {
  absl::btree_set<Combination> all = {Combination{}};
  for (const Combination &select : selects) {
    absl::btree_set<Combination> grown = all;
    for (const Combination &chosen : all) {
      for (const std::string &condition : select) {
        Combination with = chosen;
        with.insert(condition);
        grown.insert(std::move(with));
      }
    }
    all = std::move(grown);
  }
  std::vector<Combination> holding;
  for (const Combination &combination : all) {
    if (!Contradicts(combination, selects)) holding.push_back(combination);
  }
  return holding;
}

// The values the elements give when the conditions of `combination` hold:
// each element's branch for the first of them it names, else its default's.
absl::btree_set<std::string> ValuesUnder(const Elements &elements,
                                         const Combination &combination) {
  absl::btree_set<std::string> values;
  for (const Element &element : elements) {
    auto chosen = element.find(kDefaultCondition);
    for (auto branch = element.begin(); branch != element.end(); ++branch) {
      if (combination.contains(branch->first)) {
        chosen = branch;
        break;
      }
    }
    if (chosen != element.end()) {
      values.insert(chosen->second.begin(), chosen->second.end());
    }
  }
  return values;
}

// The name of a combination in a finding.
std::string Named(const Combination &combination) {
  if (combination.empty()) return std::string(kDefaultCondition);
  return absl::StrJoin(combination, " and ");
}

// Whether `holding` has a proper subset of `combination`, whose finding is
// then the one told.
bool HasSmaller(const Combination &combination,
                const std::vector<Combination> &holding) {
  return std::ranges::any_of(holding, [&](const Combination &other) {
    return std::ranges::includes(combination, other) && other != combination;
  });
}

// The values of `from`'s elements that `to`'s lack under some combination of
// `holding`, each with the combinations it shifts under. A value that shifts
// under a combination and under a subset of it is told under the subset only.
Grouped ShiftedUnder(const Elements &from, const Elements &to,
                     const std::vector<Combination> &holding) {
  absl::btree_map<std::string, std::vector<Combination>> shifted_under;
  for (const Combination &combination : holding) {
    absl::btree_set<std::string> other = ValuesUnder(to, combination);
    for (const std::string &value : ValuesUnder(from, combination)) {
      if (!other.contains(value)) shifted_under[value].push_back(combination);
    }
  }
  Grouped shifted;
  for (const auto &[value, combinations] : shifted_under) {
    for (const Combination &combination : combinations) {
      if (!HasSmaller(combination, combinations)) {
        Group(shifted, value, Named(combination));
      }
    }
  }
  return shifted;
}

// The finding for an attribute whose selects make too many combinations.
void AddTooMany(std::vector<GraphFinding> &findings, const std::string &label,
                std::string_view attribute,
                const std::vector<Combination> &selects) {
  size_t total = 1;
  for (const Combination &select : selects) total *= select.size() + 1;
  Add(findings, label, GraphFindingKind::kCombinations,
      absl::StrCat("its ", attribute, " has ", total,
                   " combinations of its select()s, more than the ",
                   kMaxCombinations, " it can compare"),
      absl::StrCat("take selects off ", attribute));
}

// The values of `before`'s elements that `after`'s lack under some combination
// of conditions (or, if `gained`, the other way round), each with the
// combinations it shifts under, sorted. Elements that are the same shift
// nothing. More than kMaxCombinations to compare, of elements that differ, is
// a finding, and no values.
std::vector<std::string> Shifted(const std::string &label,
                                 std::string_view attribute,
                                 const Elements &before, const Elements &after,
                                 bool gained,
                                 std::vector<GraphFinding> &findings) {
  if (before == after) return {};
  std::vector<Combination> selects = SelectsOf(before, after);
  if (CombinationsOf(selects) > kMaxCombinations) {
    AddTooMany(findings, label, attribute, selects);
    return {};
  }
  std::vector<Combination> holding = CombinationsHolding(selects);
  Grouped shifted = gained ? ShiftedUnder(after, before, holding)
                           : ShiftedUnder(before, after, holding);
  std::vector<std::string> names = Described(shifted, holding.size(), true);
  std::ranges::sort(names);
  return names;
}

// The dict the elements give when the conditions of `combination` hold: each
// element's dict for the first of them it names, else its default's, a later
// element's key overriding an earlier one's.
absl::btree_map<std::string, std::string> EnvUnder(
    const DictElements &elements, const Combination &combination) {
  absl::btree_map<std::string, std::string> merged;
  for (const DictElement &element : elements) {
    auto chosen = element.find(kDefaultCondition);
    for (auto branch = element.begin(); branch != element.end(); ++branch) {
      if (combination.contains(branch->first)) {
        chosen = branch;
        break;
      }
    }
    if (chosen == element.end()) continue;
    for (const auto &[key, value] : chosen->second) merged[key] = value;
  }
  return merged;
}

// The conditions the env elements name, as the shape SelectsOf reads.
Elements ShapeOf(const DictElements &before, const DictElements &after) {
  Elements shape;
  for (const DictElements *side : {&before, &after}) {
    for (const DictElement &element : *side) {
      Element conditions;
      for (const auto &[condition, dict] : element) conditions[condition];
      shape.push_back(std::move(conditions));
    }
  }
  return shape;
}

// The changes of env under each of `holding`, each told once under the
// smallest combination it holds under.
Grouped EnvChangedUnder(const DictElements &before, const DictElements &after,
                        const std::vector<Combination> &holding) {
  absl::btree_map<std::string, std::vector<Combination>> changed_under;
  for (const Combination &combination : holding) {
    for (const std::string &change :
         DictChanges(EnvUnder(before, combination),
                     EnvUnder(after, combination), true)) {
      changed_under[change].push_back(combination);
    }
  }
  Grouped changed;
  for (const auto &[change, combinations] : changed_under) {
    for (const Combination &combination : combinations) {
      if (!HasSmaller(combination, combinations)) {
        Group(changed, change, Named(combination));
      }
    }
  }
  return changed;
}

// Any key of env added, removed or changed under some combination of
// conditions. More than kMaxCombinations to compare, of envs that differ, is a
// finding.
void DiffEnv(const std::string &label, const DictElements &before,
             const DictElements &after, std::vector<GraphFinding> &findings) {
  if (before == after) return;
  std::vector<Combination> selects = SelectsOf(ShapeOf(before, after), {});
  if (CombinationsOf(selects) > kMaxCombinations) {
    AddTooMany(findings, label, "env", selects);
    return;
  }
  std::vector<Combination> holding = CombinationsHolding(selects);
  Grouped changed = EnvChangedUnder(before, after, holding);
  if (changed.empty()) return;
  Add(findings, label, GraphFindingKind::kEnv,
      absl::StrCat("its env changed ",
                   Listed(Described(changed, holding.size(), true))),
      "restore it");
}

// Whether the test has the tag, or for `local` the attribute of that name.
bool HasTag(const TestRecord &test, const std::string &tag) {
  return test.tags.contains(tag) || (tag == "local" && test.local);
}

// The tags of the weakening set that `after` has and `before` has not.
// A suite's tags filter its members, so a suite gaining any tag counts.
std::vector<std::string> GainedTags(const TestRecord &before,
                                    const TestRecord &after) {
  std::vector<std::string> gained;
  if (after.rule_class == "test_suite") {
    for (const std::string &tag : after.tags) {
      if (!before.tags.contains(tag)) gained.push_back(tag);
    }
    return gained;
  }
  for (std::string_view tag : kWeakeningTags) {
    std::string name(tag);
    if (HasTag(after, name) && !HasTag(before, name)) {
      gained.push_back(name);
    }
  }
  return gained;
}

// A tag of the weakening set gained.
void DiffTags(const std::string &label, const TestRecord &before,
              const TestRecord &after, std::vector<GraphFinding> &findings) {
  std::vector<std::string> gained = GainedTags(before, after);
  if (gained.empty()) return;
  Add(findings, label, GraphFindingKind::kTag,
      absl::StrCat("it gained the tags ", absl::StrJoin(gained, ", ")),
      "drop the tags");
}

// Files or suite members dropped.
void DiffDropped(const std::string &label, GraphFindingKind kind,
                 std::string_view what, std::string_view where,
                 const std::vector<std::string> &lost,
                 std::vector<GraphFinding> &findings) {
  if (lost.empty()) return;
  Add(findings, label, kind,
      absl::StrCat("it dropped the ", what, " ", Listed(lost), " from ", where),
      "put them back");
}

// The tags a suite's filter sees of a test: its tags and its size, which
// Bazel counts as a tag there.
absl::btree_set<std::string> FilterTags(const TestRecord &test) {
  absl::btree_set<std::string> tags = test.tags;
  tags.insert(test.size);
  return tags;
}

// Whether the suite whose tags are `suite_tags` takes in a test with `tags`,
// by Bazel's test_suite expansion (TestTargetUtils.sortTagsBySense and
// TestExpansionFunction): the test has all the positive tags and none of the
// negative ones (`-tag`); `+tag` is `tag`; a bare `manual` is skipped, being
// a property of the suite and not a filter, while `+manual` requires the tag.
// A test of the package's implicit list is also left out when it is `manual`.
bool SuiteTakesIn(const absl::btree_set<std::string> &suite_tags,
                  const absl::btree_set<std::string> &tags, bool implicit) {
  if (implicit && tags.contains("manual")) return false;
  for (const std::string &tag : suite_tags) {
    if (tag == "manual") continue;
    std::string_view name = tag;
    if (absl::ConsumePrefix(&name, "-")) {
      if (tags.contains(std::string(name))) return false;
    } else {
      absl::ConsumePrefix(&name, "+");
      if (!tags.contains(std::string(name))) return false;
    }
  }
  return true;
}

// Whether the tip's suite is no longer to hold `member` because the member
// gained `manual`, which is the member's own finding: Bazel leaves a manual
// test out of a suite that has no `tests` of it. A member listed in `tests`
// is not in that list.
bool LeftOutByItsTag(const TestRecord &before, const std::string &member,
                     const TestGraph &base, const TestGraph &tip) {
  auto was = base.tests.find(member);
  if (before.explicit_members.contains(member) || was == base.tests.end()) {
    return false;
  }
  auto now = tip.tests.find(member);
  if (now == tip.tests.end()) return false;  // gone: that test's finding
  std::vector<std::string> gained = GainedTags(was->second, now->second);
  return std::ranges::find(gained, "manual") != gained.end();
}

// A suite member dropped. One whose test is gone is that test's finding, and
// so is one its gained tag takes out; one a suite that gained a tag drops
// from its `$implicit_tests` is that tag's.
void DiffMembers(const std::string &label, const TestRecord &before,
                 const TestRecord &after, const TestGraph &base,
                 const TestGraph &tip, std::vector<GraphFinding> &findings) {
  bool retagged = !GainedTags(before, after).empty();
  std::vector<std::string> members;
  for (const std::string &member : Lost(before.members, after.members)) {
    bool by_tag = (retagged && !before.explicit_members.contains(member)) ||
                  LeftOutByItsTag(before, member, base, tip);
    if (tip.tests.contains(member) && !by_tag) members.push_back(member);
  }
  DiffDropped(label, GraphFindingKind::kMembers, "members", "its tests",
              members, findings);
}

// The members of a suite that the tip's tags of the member no longer pass,
// though its base tags do: Bazel does not take them out of the graph's
// `$implicit_tests`, so it is judged here, by the tip suite's tags on both
// sides (the suite gaining a tag is its own finding). The tests listed in
// `tests` are filtered too, the suites among them are not. A member that
// gained a weakening tag, or whose size rose, is that member's finding.
void DiffFiltered(const std::string &label, const TestRecord &before,
                  const TestRecord &after, const TestGraph &base,
                  const TestGraph &tip, std::vector<GraphFinding> &findings) {
  std::vector<std::string> left;
  for (const std::string &member : after.members) {
    auto was = base.tests.find(member);
    auto now = tip.tests.find(member);
    if (!before.members.contains(member) || was == base.tests.end() ||
        now == tip.tests.end() || now->second.rule_class == "test_suite") {
      continue;
    }
    bool implicit = !after.explicit_members.contains(member);
    bool explained =
        !GainedTags(was->second, now->second).empty() ||
        Rank(kSizes, now->second.size) > Rank(kSizes, was->second.size);
    if (SuiteTakesIn(after.tags, FilterTags(was->second), implicit) &&
        !SuiteTakesIn(after.tags, FilterTags(now->second), implicit) &&
        !explained) {
      left.push_back(member);
    }
  }
  if (left.empty()) return;
  Add(findings, label, GraphFindingKind::kMembers,
      absl::StrCat("it leaves out the members ", Listed(left),
                   ", which no longer carry its tags"),
      "restore their tags");
}

// A size or a timeout that went up on Bazel's order.
void DiffRaised(const std::string &label, std::string_view attribute,
                GraphFindingKind kind, std::span<const std::string_view> order,
                const std::string &before, const std::string &after,
                std::vector<GraphFinding> &findings) {
  if (Rank(order, after) <= Rank(order, before)) return;
  Add(findings, label, kind,
      absl::StrCat("its ", attribute, " rose from ", before, " to ", after),
      absl::StrCat("restore the ", attribute));
}

// A test of the base that the tip still has.
void DiffTest(const std::string &label, const TestRecord &before,
              const TestRecord &after, const TestGraph &base,
              const TestGraph &tip, std::vector<GraphFinding> &findings) {
  if (before.rule_class != after.rule_class) {
    Add(findings, label, GraphFindingKind::kRuleClass,
        absl::StrCat("its rule class changed from ", before.rule_class, " to ",
                     after.rule_class),
        "restore it");
  }
  DiffTags(label, before, after, findings);
  if (!before.flaky && after.flaky) {
    Add(findings, label, GraphFindingKind::kFlaky, "it is flaky now",
        "turn flaky off");
  }
  std::vector<std::string> constraints =
      Shifted(label, "target_compatible_with", before.target_compatible_with,
              after.target_compatible_with, true, findings);
  if (!constraints.empty()) {
    Add(findings, label, GraphFindingKind::kCompatibleWith,
        absl::StrCat("it gained target_compatible_with ", Listed(constraints)),
        "take it out again");
  }
  if (ShardsOf(before.shard_count) != ShardsOf(after.shard_count)) {
    Add(findings, label, GraphFindingKind::kShardCount,
        absl::StrCat("its shard_count changed from ",
                     ShardsOf(before.shard_count), " to ",
                     ShardsOf(after.shard_count)),
        "restore it");
  }
  DiffArgs(label, before, after, findings);
  DiffEnv(label, before.env, after.env, findings);
  DiffDict(label, "exec_properties", GraphFindingKind::kExecProperties,
           before.exec_properties, after.exec_properties, findings);
  DiffDropped(label, GraphFindingKind::kFiles, "files", "its data and srcs",
              Shifted(label, "data and srcs", before.files, after.files, false,
                      findings),
              findings);
  DiffDropped(label, GraphFindingKind::kDeps, "deps", "its deps",
              Shifted(label, "deps", before.deps, after.deps, false, findings),
              findings);
  DiffMembers(label, before, after, base, tip, findings);
  DiffFiltered(label, before, after, base, tip, findings);
  DiffRaised(label, "size", GraphFindingKind::kSize, kSizes, before.size,
             after.size, findings);
  // A timeout the size derives rises with it: the size is the one finding.
  bool derived = !after.timeout_explicit &&
                 Rank(kSizes, after.size) > Rank(kSizes, before.size);
  if (!derived) {
    DiffRaised(label, "timeout", GraphFindingKind::kTimeout, kTimeouts,
               before.timeout, after.timeout, findings);
  }
}

// What a line of the stream adds to the graph being read.
struct GraphBuilder {
  TestGraph graph;
  absl::flat_hash_map<std::string, Plain> plain;
  absl::btree_map<std::string, Inputs> test_inputs;
  bool any_rule = false;
  simdjson::dom::parser parser;  // kept between lines, for its buffers
};

// Reads a test or a test_suite.
absl::Status ReadTest(const Json &rule, GraphBuilder &builder) {
  const std::string &name = StringField(rule, "name");
  TestRecord record = {.rule_class = StringField(rule, "ruleClass")};
  Inputs inputs;
  std::string unused;
  std::string whole = ReadAttributes(rule, false, record, inputs, unused);
  if (!whole.empty()) return RefuseSelect(name, whole);
  if (record.size.empty()) record.size = "medium";
  if (record.timeout.empty()) {
    record.timeout = std::string(TimeoutOfSize(record.size));
  }
  builder.graph.tests[name] = std::move(record);
  builder.test_inputs[name] = std::move(inputs);
  return absl::OkStatus();
}

// Reads a filegroup or an alias.
void ReadPlain(const Json &rule, GraphBuilder &builder) {
  TestRecord unused;
  Inputs inputs;
  Plain &stands_for = builder.plain[StringField(rule, "name")];
  ReadAttributes(rule, true, unused, inputs, stands_for.selected);
  for (const std::vector<Branch> &branches : inputs) {
    for (const Branch &branch : branches) {
      stands_for.inputs.insert(stands_for.inputs.end(), branch.values.begin(),
                               branch.values.end());
    }
  }
}

// Reads the rule of a line (an object), if it is one.
absl::Status ReadRule(const Json &rule, size_t line_number,
                      GraphBuilder &builder) {
  const std::string &name = StringField(rule, "name");
  const std::string &rule_class = StringField(rule, "ruleClass");
  if (name.empty() || rule_class.empty()) {
    return Refuse(line_number, "a rule without a name or a ruleClass");
  }
  builder.any_rule = true;
  if (IsTestClass(rule_class)) return ReadTest(rule, builder);
  if (rule_class == "filegroup" || rule_class == "alias") {
    ReadPlain(rule, builder);
  }
  return absl::OkStatus();
}

// Reads one line of the stream.
absl::Status ReadLine(std::string_view line, size_t line_number,
                      GraphBuilder &builder) {
  // simdjson drops a leading byte-order mark; the tool refuses one.
  if (absl::StartsWith(line, "\xEF\xBB\xBF")) {
    return RefuseUnparsedLine(line_number, simdjson::TAPE_ERROR);
  }
  simdjson::dom::element document;
  simdjson::error_code error =
      builder.parser.parse(line.data(), line.size()).get(document);
  if (error != simdjson::SUCCESS ||
      document.type() != simdjson::dom::element_type::OBJECT) {
    return RefuseUnparsedLine(line_number, error);
  }
  std::string_view why = WhyRefused(document, 1);
  if (!why.empty()) return Refuse(line_number, why);
  Json rule = Field(document, "rule");
  if (!rule.has_value()) {
    return absl::OkStatus();  // a source or a generated file
  }
  if (!IsObject(rule)) {
    return Refuse(line_number, "its `rule` is not an object");
  }
  return ReadRule(rule, line_number, builder);
}

}  // namespace

absl::Status RefuseUnparsedLine(size_t line_number,
                                simdjson::error_code error) {
  switch (error) {
    case simdjson::UTF8_ERROR:
      return Refuse(line_number, "a string that is not valid UTF-8");
    case simdjson::NUMBER_ERROR:
    case simdjson::BIGINT_ERROR:
      return Refuse(line_number, "a number that is not an integer of 32 bits");
    case simdjson::DEPTH_ERROR:
      return Refuse(line_number, "nested deeper than 100 levels");
    case simdjson::SUCCESS:  // parsed, but not an object
    case simdjson::EMPTY:
    case simdjson::TAPE_ERROR:
    case simdjson::STRING_ERROR:
    case simdjson::T_ATOM_ERROR:
    case simdjson::F_ATOM_ERROR:
    case simdjson::N_ATOM_ERROR:
    case simdjson::UNCLOSED_STRING:
    case simdjson::UNESCAPED_CHARS:
      return Refuse(line_number, "not a JSON object");
    default:
      return absl::InternalError(absl::StrCat(
          "graph line ", line_number,
          ": simdjson failed: ", simdjson::error_message(error),
          "; fix: report this to the owner of tools/graph_diff.cc with "
          "the line number; see docs/rules/process/test-weakening.md"));
  }
}

absl::StatusOr<TestGraph> ParseTestGraph(std::string_view text) {
  GraphBuilder builder;
  size_t line_number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++line_number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty()) continue;
    RETURN_IF_ERROR(ReadLine(line, line_number, builder));
  }
  if (!builder.any_rule) {
    return absl::InvalidArgumentError(
        absl::StrCat("graph holds no rule; ", kRegenerate));
  }
  Expansions expansions;
  for (const auto &[name, inputs] : builder.test_inputs) {
    ASSIGN_OR_RETURN(
        builder.graph.tests[name].files,
        ExpandUnderConditions(name, builder.plain, expansions, inputs));
  }
  return std::move(builder.graph);
}

namespace {

// The way out of a graph that lacks an attribute of the query.
constexpr std::string_view kAttributeFix =
    "fix: the query prints the attributes of GRAPH_ATTRIBUTES in "
    "tools/graph_query.bzl; put the attribute there, or if Bazel names it "
    "otherwise now, change it there and in tools/graph_diff.cc; see ";

// The names of the attributes a rule prints.
absl::flat_hash_set<std::string> PrintedBy(const simdjson::dom::element &rule) {
  absl::flat_hash_set<std::string> names;
  for (const Json &attribute : ListOf(Field(rule, "attribute"))) {
    names.insert(StringField(attribute, "name"));
  }
  return names;
}

// Ok unless `rule` is a test (not a test_suite) that prints too little.
absl::Status CheckTestPrints(const simdjson::dom::element &rule,
                             const absl::flat_hash_set<std::string> &names) {
  std::string rule_class = StringField(rule, "ruleClass");
  if (rule_class == "test_suite" || !absl::EndsWith(rule_class, "_test")) {
    return absl::OkStatus();
  }
  for (std::string_view name : graph_attribute::kOfEveryTest) {
    if (!names.contains(name)) {
      return InvalidArgumentErrorBuilder()
             << StringField(rule, "name") << ": a " << rule_class
             << " that prints no " << name << ", which every test prints; "
             << kAttributeFix << kRule;
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status CheckGraphAttributes(std::string_view text) {
  absl::flat_hash_set<std::string> printed;
  simdjson::dom::parser parser;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    simdjson::dom::element document;
    if (line.empty() || parser.parse(line.data(), line.size()).get(document) !=
                            simdjson::SUCCESS) {
      continue;  // ParseTestGraph refuses a line that is not an object
    }
    Json rule = Field(document, "rule");
    if (!rule.has_value() || !IsObject(rule)) continue;
    absl::flat_hash_set<std::string> names = PrintedBy(*rule);
    RETURN_IF_ERROR(CheckTestPrints(*rule, names));
    printed.insert(names.begin(), names.end());
  }
  for (std::string_view name : graph_attribute::kAll) {
    if (!printed.contains(name)) {
      return InvalidArgumentErrorBuilder()
             << "the graph has no " << name
             << " in any rule, though tools/graph_diff.cc reads it and no "
                "rule prints it; "
             << kAttributeFix << kRule;
    }
  }
  return absl::OkStatus();
}

std::vector<GraphFinding> DiffTestGraphs(const TestGraph &base,
                                         const TestGraph &tip) {
  std::vector<GraphFinding> findings;
  for (const auto &[label, before] : base.tests) {
    auto after = tip.tests.find(label);
    if (after == tip.tests.end()) {
      Add(findings, label, GraphFindingKind::kGone,
          "it is gone from the graph (a deleted test or suite; a rename is "
          "one gone and one added)",
          "restore it");
    } else {
      DiffTest(label, before, after->second, base, tip, findings);
    }
  }
  std::ranges::sort(findings, [](const GraphFinding &a, const GraphFinding &b) {
    return std::tie(a.label, a.kind, a.what) <
           std::tie(b.label, b.kind, b.what);
  });
  return findings;
}

GraphDiffReport CompareTestGraphs(const TestGraph &base, const TestGraph &tip) {
  return {.base_tests = base.tests.size(),
          .tip_tests = tip.tests.size(),
          .findings = DiffTestGraphs(base, tip)};
}

std::string FormatGraphDiffReport(const GraphDiffReport &report) {
  std::string text =
      absl::StrCat("graph_diff: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
                   "\ntests: ", report.base_tests, " at base, ",
                   report.tip_tests, " at tip\n");
  if (report.Accepted()) {
    absl::StrAppend(&text, "no findings\n");
    return text;
  }
  for (const GraphFinding &finding : report.findings) {
    absl::StrAppend(&text, finding.label, ": ", finding.what,
                    "; fix: ", finding.fix, "; see ", kRule, "\n");
  }
  return text;
}

}  // namespace dcfs
