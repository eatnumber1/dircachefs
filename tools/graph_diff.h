// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The build-graph half of the test-weakening check (followup F1603): what
// the tip of a range loosens in the tests of the base's graph, both read from
// `bazel query --noimplicit_deps --output=streamed_jsonproto
// --noproto:flatten_selects "filter('^//', deps(set(ROOTS)))"`. The presubmit's
// query must use these options, the ones of //tools:test_graph_jsonproto_query:
// flattened, a select() is one list of every branch and nothing is judged by
// condition. A test is a rule whose class ends in `_test`, or a test_suite;
// its record is what a range can loosen (docs/rules/process/test-weakening.md).
// Attributes the graph lacks have Bazel's defaults.

// A select() is read branch by branch, by condition, in: args (the elements of
// a concatenation joined under each condition, an element falling to its
// default for a condition it does not name), data and srcs, tags,
// target_compatible_with, deps, env, and a suite's tests. An attribute read
// as one value (size, timeout, flaky, local, shard_count, exec_properties)
// REFUSES the graph when it is a select(), and so does a test whose data or
// srcs reach a filegroup or alias with a select() in its srcs, data or actual:
// ParseTestGraph returns an error naming the label and the attribute, and
// there is no verdict.

// What is not read at all: the attributes that choose how a test is built or
// where it runs (linkstatic, defines, mem, mem_args, config_settings,
// features, optimize). Tags and a suite's tests are sets keyed by condition,
// with no fall-through (Bazel does not make them configurable).

// env is a dict: under each condition the elements of a concatenation are
// merged in order, a later element's key overriding an earlier one's (as
// Starlark's dict union does), and any key added, removed or changed under a
// combination of conditions is a finding naming it, as for the four below.
// data, srcs, deps and target_compatible_with are compared over every
// combination of conditions that can hold at once (a choice of one condition,
// or none, from each distinct select): under one, each element of a
// concatenation gives its branch for the condition it names, else its default.
// A value that shifts under a combination and under a subset of it is told
// once, under the subset. A product over 4096 is a finding, not a truncation,
// when the two sides differ; sides that are the same shift nothing.
// The conditions of ONE select are taken as mutually exclusive. Where one
// refines another (in this tree coverage_asan_build refines asan_build and
// coverage_build, coverage_ubsan_build refines ubsan_build and coverage_build:
// test/qemu/BUILD.bazel), Bazel lets the most specific win when several
// match, and a change in another element that bites only when two conditions
// of one select hold together is not compared. Reading the config_settings'
// refinement is a condition of wiring the tool into the presubmit (row F1603).
// args are not compared so: their elements are joined in order into one list,
// so an element's change shows under its own conditions whatever the others
// hold, while a value of these four sets can hide behind another element
// that gives the same value, and only a combination of the two shows it.

// A test_suite's tags filter its tests as Bazel documents (BE, general#
// test_suite): a test needs all the positive tags (`+tag` is `tag`) and none
// of the negative (`-tag`), its size counts as a tag, the package's implicit
// tests leave out a `manual` one, the tests listed in `tests` are filtered but
// the suites among them are not. As in Bazel's source, a bare `manual` among
// the suite's tags is no filter (`+manual` is), and the `local` attribute is
// no tag there.
#ifndef DCFS_TOOLS_GRAPH_DIFF_H_
#define DCFS_TOOLS_GRAPH_DIFF_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "simdjson.h"

namespace dcfs {

// The values of one entry of an attribute: a plain list is one branch under
// `//conditions:default`; a select() is one branch for each of its conditions,
// and `a + select(...)` is a list of elements, each its own branches.
struct Branch {
  size_t element = 0;  // which of the concatenated lists
  std::string condition;
  std::vector<std::string> values;
};

// One select() (or plain list) of a concatenation: the values of each of its
// conditions, `//conditions:default` for a plain list.
using Element = absl::btree_map<std::string, absl::btree_set<std::string>>;
using Elements = std::vector<Element>;

// The dicts of one entry of a dict attribute: each condition's dict, the
// default's (`//conditions:default`) for a plain dict. A concatenation is a
// list of these, a later element's key overriding an earlier one's.
using DictElement =
    absl::btree_map<std::string, absl::btree_map<std::string, std::string>>;
using DictElements = std::vector<DictElement>;

// What a range can loosen in one test or test_suite.
struct TestRecord {
  std::string rule_class;
  std::string size = {};     // "medium" where the graph has none
  std::string timeout = {};  // what the size gives where the graph has none
  bool timeout_explicit = false;  // the BUILD file or its macro set it
  bool flaky = false;
  bool local = false;    // the attribute; the tag `local` is in `tags`
  int shard_count = -1;  // Bazel's "not set": one shard
  absl::btree_set<std::string> tags = {};
  Elements target_compatible_with = {};  // `@@` read as `@`
  Elements deps = {};                    // direct, unexpanded
  absl::btree_map<std::string, std::string> exec_properties = {};
  std::vector<Branch> args = {};
  DictElements env = {};  // read branch by branch like the lists
  // A test_suite's members (its `tests` and its `$implicit_tests`).
  absl::btree_set<std::string> members = {};
  // Those of them listed in `tests`; the rest are chosen by the suite's tags.
  absl::btree_set<std::string> explicit_members = {};
  // The files of data and srcs, through filegroup and alias rules.
  Elements files = {};
};

// The records of a graph, by label.
struct TestGraph {
  absl::btree_map<std::string, TestRecord> tests;
};

// The refusal of a line simdjson did not read as an object, by `error`: bad
// input (kInvalidArgument, saying to regenerate the graph) for the codes that
// mean the line is not what it should be, an internal error (kInternal, saying
// to report it) for any other, such as MEMALLOC or CAPACITY.
absl::Status RefuseUnparsedLine(size_t line_number, simdjson::error_code error);

// The tests of a graph read as streamed_jsonproto: one JSON object per line.
// An error Status says which line is not one, or that the file holds no rule
// (a graph of nothing would let every test pass as new).
absl::StatusOr<TestGraph> ParseTestGraph(std::string_view text);

// Whether the graph holds what the query of tools/graph_query.bzl prints. The
// query prints only GRAPH_ATTRIBUTES, so the parser would read an attribute
// the query left out as an absent one (a test with no size is a medium one).
// An error Status names the attribute of the list that no rule printed, or
// the attribute that a test rule of the graph (a rule class ending in _test)
// lacks though every test prints it, and says to fix GRAPH_ATTRIBUTES.
absl::Status CheckGraphAttributes(std::string_view text);

// The kinds of finding, in the order the report sorts them within a label.
enum class GraphFindingKind {
  kGone,
  kRuleClass,
  kTag,
  kFlaky,
  kCompatibleWith,
  kSize,
  kTimeout,
  kShardCount,
  kArgs,
  kExpectedSkips,
  kEnv,
  kExecProperties,
  kFiles,
  kDeps,
  kMembers,
  kCombinations,
};

struct GraphFinding {
  std::string label;
  GraphFindingKind kind = GraphFindingKind::kGone;
  std::string what;  // what the tip loosens
  std::string fix;   // the way out the check accepts
};

// What the tip of a range loosens in the tests of its base, by label and
// kind. Anything that only makes a test stricter or adds a test is silent.
std::vector<GraphFinding> DiffTestGraphs(const TestGraph &base,
                                         const TestGraph &tip);

struct GraphDiffReport {
  size_t base_tests = 0;
  size_t tip_tests = 0;
  std::vector<GraphFinding> findings;

  bool Accepted() const { return findings.empty(); }
};

// The exit code of a range with findings.
inline constexpr int kGraphDiffRejected = 3;

GraphDiffReport CompareTestGraphs(const TestGraph &base, const TestGraph &tip);

// The text the merge record quotes: ACCEPTED or REJECTED, the counts, and a
// line `LABEL: WHAT; fix: FIX; see docs/rules/process/test-weakening.md` for
// each finding.
std::string FormatGraphDiffReport(const GraphDiffReport &report);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GRAPH_DIFF_H_
