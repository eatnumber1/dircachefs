// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each check runs: one that nobody calls would pass in every other test.
#include "tools/repo_shape/checks.h"

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/refusal_testonly.h"
#include "tools/repo_shape/clean_tree_testonly.h"
#include "tools/repo_shape/graph_checks.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::StartsWith;

// CleanTree, with a package, a function of the tests, and `files`.
SourceTree Tree(SourceTree::Files files) {
  constexpr std::string_view kLicence =
      "SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0\n";
  files.try_emplace("AGENTS.md", "[a](docs/rules/style/a.md)\n");
  files.try_emplace("docs/rules/style/a.md",
                    "---\napplies_when: You write.\n---\n");
  files.try_emplace("bench/BUILD.bazel", absl::StrCat("# ", kLicence));
  files.try_emplace(
      "dcfs/testonly/peek.h",
      absl::StrCat("// ", kLicence, "namespace dcfs {\nint Peek(int);\n}\n"));
  files.try_emplace(
      "tools/comment_names_outside.txt",
      "# Names in the header.\n# shrink-only: no\nPolyForm\tthe licence\n");
  for (const auto &[path, text] : CleanTree()) files.try_emplace(path, text);
  absl::btree_set<std::string> binaries;
  for (const auto &[path, unused] : files) {
    if (path.ends_with(".bin")) binaries.insert(path);
  }
  return SourceTree(files, binaries);
}

// What each check says of `tree`, by its name.
absl::btree_map<std::string, std::vector<std::string>> TextsByCheck(
    const SourceTree &tree) {
  std::vector<CheckResult> results = DeclaredFileChecks(tree);
  absl::c_move(EveryFileChecks(tree), std::back_inserter(results));
  absl::btree_map<std::string, std::vector<std::string>> texts;
  for (const CheckResult &result : results) {
    texts[std::string(result.name)] = TextsOfRealRules(result.refusals);
  }
  return texts;
}

// A file that breaks the rule of one check.
struct Fault {
  std::string path;
  std::string text;
};

// A fault for each check, by the check's name.
absl::btree_map<std::string, Fault> Faults() {
  // More lines than a comment may have, and more words than a line may.
  constexpr int kMany = 20;
  std::string comment;
  std::string long_line;
  for (int i = 0; i < kMany; ++i) {
    absl::StrAppend(&comment, "// c\n");
    absl::StrAppend(&long_line, "words ");
  }
  return {
      {"absl_prefixed_status_macros",
       {.path = "bench/a.cc", .text = "ABSL_RETURN_IF_ERROR(g());\n"}},
      {"absl_std_aliases",
       {.path = "dcfs/a.cc", .text = "absl::string_view f();\n"}},
      {"agents_md_links",
       {.path = "AGENTS.md", .text = "[gone](docs/gone.md)\n"}},
      {"agents_md_rules_say_when",
       {.path = "docs/rules/style/a.md", .text = "x\n"}},
      {"approved_binaries", {.path = "blob/a.bin", .text = "x"}},
      {"ascii_only", {.path = "dcfs/a.cc", .text = "// \xe2\x80\x94\n"}},
      {"bazel_through_the_gate",
       {.path = "tools/a.sh", .text = "bazel test //a\n"}},
      {"carried_copies",
       {.path = "tools/a.c",
        .text = "// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0\n"}},
      {"code_after_main",
       {.path = "tools/a.py",
        .text = "if __name__ == '__main__':\n  f()\nx = 1\n"}},
      {"comment_names",
       {.path = "dcfs/a.cc", .text = "// Asks the GoneThing.\n"}},
      {"debug_logging",
       {.path = "dcfs/a.cc", .text = "void f() { DLOG(INFO) << 1; }\n"}},
      {"disabled_checks_listed",
       {.path = "test/qemu/guest/a.sh", .text = "disabled other-bug why\n"}},
      {"errno_outside_wrappers",
       {.path = "dcfs/a.cc", .text = "int f() { return errno; }\n"}},
      {"explicit_test_tier",
       {.path = "test/BUILD.bazel", .text = "a_test()\n"}},
      {"fail_takes_refusals", {.path = "tools/a.bzl", .text = "fail(\"x\")\n"}},
      {"filesystem_choices",
       {.path = "dcfs/a.cc", .text = "bool b = type == EXT4_SUPER_MAGIC;\n"}},
      {"first_person_in_docs", {.path = "docs/a.md", .text = "We do it.\n"}},
      {"fixed_arrays",
       {.path = "dcfs/a.cc",
        .text = "void f(int n) {\n  std::vector<int> v(n);\n}\n"}},
      {"followup_defects",
       {.path = "docs/plan/followups/F1.tsv", .text = "x\n"}},
      {"formal_model_registry",
       {.path = "tools/repo_shape_models.txt", .text = "a | gone | - | -\n"}},
      {"guest_limit_table",
       {.path = "test/qemu/guest_limits_unmeasured.txt",
        .text = "//a:gone_test\n"}},
      {"guest_scripts_used", {.path = "test/qemu/guest/a.sh", .text = ""}},
      {"guest_shell_lines",
       {.path = "test/qemu/guest/a.sh", .text = "echo one\n"}},
      {"guest_sleeps", {.path = "test/qemu/guest/a.sh", .text = "sleep 1\n"}},
      {"kernel_citation_form",
       {.path = "dcfs/a.cc", .text = "// fs/ext4/namei.c:12\n"}},
      {"kernel_fact_pins",
       {.path = "dcfs/a.cc", .text = "// It is kept (fs/fuse/dir.c).\n"}},
      {"long_comment_blocks",
       {.path = "dcfs/a.cc", .text = absl::StrCat(comment, "int x;\n")}},
      {"long_lines",
       {.path = "docs/a.md", .text = absl::StrCat(long_line, "\n")}},
      {"ltp_overlay", {.path = "third_party/ltp/README.md", .text = ""}},
      {"markdown_form", {.path = "docs/a.md", .text = "* a bullet\n"}},
      {"new_guest_script_thin_glue",
       {.path = "test/qemu/guest/a.sh", .text = "f() {\n:\n}\n"}},
      {"no_new_guest_shell", {.path = "test/qemu/a.sh", .text = ""}},
      {"no_test_only_comments",
       {.path = "dcfs/a.h", .text = "// only in tests\n"}},
      {"no_testonly_friends",
       {.path = "dcfs/a.h", .text = "class A { friend int Peek(int); };\n"}},
      {"no_alpine_labels",
       {.path = "test/BUILD.bazel", .text = "# @alpine_qemu\n"}},
      {"node_hash_without_reason",
       {.path = "dcfs/a.cc", .text = "absl::node_hash_map<int, int> by_id;\n"}},
      {"nodiscard_on_status",
       {.path = "dcfs/a.h", .text = "[[nodiscard]] absl::Status f();\n"}},
      {"one_copy_of_each_library",
       {.path = "dcfs/shipped_deps.txt", .text = "mystery+\n"}},
      {"project_prefix", {.path = "dcfs/a.h", .text = "DcfsThing f();\n"}},
      {"python_frozen", {.path = "tools/a.py", .text = ""}},
      {"refusal_clause",
       {.path = "tools/refusals.bzl",
        .text = "def a_refusal():\n    return 1\n"}},
      {"repo_line_citations",
       {.path = "dcfs/a.cc", .text = "// dcfs/a.cc:1\n"}},
      {"repository_rules_reproducible",
       {.path = "tools/a.bzl", .text = "r = repository_rule()\n"}},
      {"rule_links",
       {.path = "docs/rules/style/a.md", .text = "[gone](gone.md)\n"}},
      {"rule_waits",
       {.path = "docs/rules/style/a.md", .text = "---\nwaits_for: F1\n---\n"}},
      {"scan_covers_cxx", {.path = "bench/a.cc", .text = ""}},
      {"shell_absent_defaults",
       {.path = "test/qemu/guest/a.sh", .text = "n=$(count) || echo 0\n"}},
      {"shell_in_the_tree", {.path = "tools/a.sh", .text = ""}},
      {"shrink_only_markers", {.path = "tools/a.txt", .text = "a row\n"}},
      {"spdx_licenses", {.path = "bench/a.py", .text = "x = 1\n"}},
      {"split_code_spans", {.path = "docs/a.md", .text = "a `b\nc` d\n"}},
      {"step_numbers_in_comments",
       {.path = "dcfs/a.cc", .text = "// Added for step 23.2.\n"}},
      {"style_findings_last",
       {.path = "test/BUILD.bazel", .text = "cc_library()\n"}},
      {"third_party_readmes",
       {.path = "third_party/bare/BUILD.bazel", .text = ""}},
      {"unsafe_buffer_pragma",
       {.path = "dcfs/a.cc",
        .text = "#pragma clang unsafe_buffer_usage begin\n"}},
      {"unseeded_random",
       {.path = "dcfs/a_test.cc", .text = "absl::BitGen rng;\n"}},
      {"waiting_loops",
       {.path = "tools/a.cc", .text = "void f() { while (g()) sleep(1); }\n"}},
      {"warning_suppressions",
       {.path = "tools/a.bzl", .text = "x = [\"-w\"]\n"}},
      {"xfstests_slow_shards",
       {.path = "test/qemu/guest/xfstests.slow", .text = "generic/001\n"}},
  };
}

// A new check needs a fault above, and one that is no longer run has one left.
TEST(Checks, HaveAFaultEach) {
  absl::btree_set<std::string> run;
  for (const auto &[name, unused] : TextsByCheck(Tree({}))) run.insert(name);
  absl::btree_set<std::string> with_fault;
  for (const auto &[name, unused] : Faults()) with_fault.insert(name);
  EXPECT_THAT(run, ContainerEq(with_fault));
}

TEST(Checks, PassATreeWithoutAFault) {
  for (const auto &[name, texts] : TextsByCheck(Tree({}))) {
    EXPECT_THAT(texts, IsEmpty()) << name;
  }
}

TEST(Checks, OfTheGraphRefuseTheirFaults) {
  TestGraph graph;
  graph["//a:lib"].kind = "cc_library";
  graph["//a:lib"].srcs = {"//a:lib.cc"};
  graph["//a:t"].kind = "cc_test";
  graph["//a:t"].srcs = {"//dcfs:main.cc"};
  SourceTree tree =
      Tree({{"a/lib.cc", "int main() {}\nABSL_FLAG(int, x, 0, \"\");\n"},
            {"docs/rules/style/b.md",
             "---\nmechanized: [repo_shape:gone, repo_shape:mechanized_labels, "
             "repo_shape:ascii_only, repo_shape:absl_std_aliases, "
             "repo_shape:python_parses, repo_shape:fds_never_paths]\n---\n"}});
  absl::btree_map<std::string_view, std::vector<std::string>> texts;
  for (const CheckResult &result : TestGraphChecks(tree, graph)) {
    texts[result.name] = TextsOfRealRules(result.refusals);
  }
  EXPECT_THAT(
      texts,
      ElementsAre(
          Pair("host_tests_kernel_layer", ElementsAre(StartsWith("//a:t: "))),
          Pair("library_defines_main", ElementsAre(StartsWith("a/lib.cc: "))),
          Pair("mechanized_labels",
               ElementsAre(HasSubstr("names the check repo_shape:gone,")))));
}

TEST(Checks, OfTheShippedSourcesRefuseTheirFaults) {
  absl::btree_map<std::string_view, std::vector<std::string>> texts;
  SourceTree shipped(
      {{"dcfs/a.cc", "void F() {\n  syscalls::open(getenv(\"A\"));\n}\n"}});
  SourceTree tree =
      Tree({{"bedrock/syscalls.h", "int open(std::string_view path);\n"},
            {"bedrock/backing_syscalls.h", "int Open(const char *path);\n"}});
  for (const CheckResult &result : ShippedSourceChecks(tree, shipped)) {
    texts[result.name] = TextsOfRealRules(result.refusals);
  }
  EXPECT_THAT(
      texts,
      ElementsAre(
          Pair("approved_settings", ElementsAre(StartsWith("dcfs/a.cc:2: "))),
          Pair("fds_never_paths", ElementsAre(StartsWith("dcfs/a.cc:2: ")))));
}

TEST(Checks, RefuseTheirFaults) {
  for (const auto &[name, fault] : Faults()) {
    EXPECT_THAT(TextsByCheck(Tree({{fault.path, fault.text}}))[name],
                Not(IsEmpty()))
        << name;
  }
}

}  // namespace
}  // namespace dcfs
