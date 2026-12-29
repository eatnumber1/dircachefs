// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest tests of //tools:test_graph and what their own sources read, for
// the checks that classify them (no_remote_exec_accel_test,
// test_needs_test).
#ifndef TOOLS_GUEST_TEST_GRAPH_H_
#define TOOLS_GUEST_TEST_GRAPH_H_

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"

namespace dcfs {

// The runner of a QEMU guest. A label of bedrock's is written here, and in what
// ReadGuestGraph returns, by the name that a BUILD file of dcfs gives it.
constexpr std::string_view kGuestRunner =
    "@bedrock//test/qemu:run_qemu_of_a_test";
constexpr std::string_view kGuestForceTcg = "DCFS_FORCE_TCG";

// Every way a guest script or program learns which accelerator it runs under
// (what run_qemu decides in its "using tcg" branch and hands on): the
// host's variable that forces TCG, the guest's copy of the choice (guest/init
// exports DCFS_ACCEL from dcfs_accel= on the kernel command line), and what
// the guest sees of
// the hypervisor. A line reads a switch when it holds all the words of one.
struct GuestSwitch {
  std::string_view name;
  std::vector<std::string_view> words;
  // If not empty, a line must also match this regular expression.
  std::string_view regex = {};
  // If not empty, the source file whose lines do not count.
  std::string_view except_in = {};
};

// Every switch the accelerator reads are made of.
const std::vector<GuestSwitch> &GuestSwitches();

struct GuestRule {
  std::string name;  // the rule's own label
  std::string kind;
  std::string timeout;  // the `timeout` class, if the rule sets one
  std::string generator;
  std::string location;
  std::vector<std::string> srcs;
  std::vector<std::string> hdrs;
  std::vector<std::string> deps;
  std::vector<std::string> implementation_deps;
  std::string actual;  // what an alias stands for
  std::vector<std::string> data;
  std::vector<std::string> args;
  std::string modules;       // the `modules` label attribute, if any
  std::string initramfs;     // a _tla_trace_test's initramfs label
  std::string guest_script;  // a _tla_trace_test's guest_script, if any
  std::string cmd;           // a genrule's command
  bool unit = false;         // a _tla_trace_test's `unit = True`
  std::vector<std::string> outs;
  std::vector<std::string> tags;
  std::vector<std::string> inputs;  // every <rule-input>
  absl::btree_set<std::string> env_names;
  std::vector<std::string> env_values;
  // The cc_binary rules that belong to a test, in order: those of its macro
  // call, and, as a test made in a list comprehension has a binary whose
  // generator is named for the binary, the one that is named for the test:
  // `<label>_bin`, and for a UML target `<label without _uml>_bin` (the UML
  // target is `<name>_uml`, the binary `<name>_bin`).
  std::vector<std::string> binaries_beside;
  // The rule's own lines of the XML, as stripped, one per line: every
  // attribute, for a check that compares what two rules are made of.
  std::string xml;
};

// The rules of the XML a genquery of the test graph prints, by label.
absl::btree_map<std::string, GuestRule> ReadGuestGraph(const std::string &xml);

// The file a label names, under the repository root.
std::filesystem::path GuestPathOf(const std::string &label,
                                  const std::filesystem::path &root);

// The cc_binary rules a test runs: those beside it (binaries_beside) and, for
// a _tla_trace_test, those its own initramfs packs. The one resolution of a
// test's binary, for the checks that read its sources.
std::vector<std::string> GuestBinaries(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules);

// The label of the guest script a UML target runs, which uml_test_target
// passes as `--e2e NAME`, the path of the program of its image if it runs one
// (qemu_test's guest_binary), or "".
std::string E2eScript(const GuestRule &test);

// The labels of the sources of one guest test: a qemu_cc_test's binary and
// the repository libraries it links, a qemu_test's guest script (a UML
// guest's is the one --e2e names) and the files it sources. A file a script
// sources that is in none of the places the guest finds it is dropped (by the
// callers that pass no `problems`: guest_script_closure_test) or, with
// `problems`, added to it as a line.
std::vector<std::string> GuestOwnFiles(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::filesystem::path &root,
    std::vector<std::string> *problems = nullptr);

// Whether the binary of a guest test links `library`, itself or through another
// library. A library of bedrock has no file in this tree, so its label is all
// that a check can see of it.
bool GuestLinks(const std::string &label,
                const absl::btree_map<std::string, GuestRule> &rules,
                std::string_view library);

// What the files of a tree read of some switches. A check makes one for its
// run, which looks at each file once: a guest test links the same shared files
// as a thousand others.
class GuestReader {
 public:
  // The files are those under `root`, and do not change while this lives.
  GuestReader(std::filesystem::path root, std::vector<GuestSwitch> switches);

  // "file:line reads SWITCH" for each code line of the file with the label
  // `file` that reads one of the switches; a comment is not a read. So a line
  // starting with `*` is code in shell (a case pattern) and in C++ (a
  // dereference) alike.
  const std::vector<std::string> &ReadsOf(const std::string &file);

  // Whether the file with the label `file` exists.
  bool Exists(const std::string &file);

  const std::filesystem::path &root() const { return root_; }

 private:
  std::filesystem::path root_;
  std::vector<GuestSwitch> switches_;
  // By label. The vectors are owned apart: ReadsOf returns a reference to one,
  // which an insertion into the table does not move.
  absl::flat_hash_map<std::string, std::unique_ptr<std::vector<std::string>>>
      reads_;
  absl::flat_hash_map<std::string, bool> exists_;
};

// The own files of a guest test that are files of the tree (a label that is a
// rule is generated: not one), each as its label. One that is not under the
// reader's root, and a sourced file that is not, add a line to problems: a
// check never skips a file it cannot read.
std::vector<std::string> ExistingGuestOwnFiles(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, GuestReader &reader,
    std::vector<std::string> *problems);

// Whether the rule boots QEMU through run_qemu: a qemu_test's _host_sh_test
// (bedrock's @bedrock//test/qemu:host_sh.bzl), or formal/trace.bzl's
// _tla_trace_test, which builds its arguments in its implementation. The
// host-only tests of the runner (a fake qemu) are the first kind too.
bool RunsQemu(const GuestRule &rule);

// The rule that makes the initramfs of a guest test, or null: for a
// qemu_cc_test the `<name>_initramfs` beside it, for a _tla_trace_test the
// rule whose output is its `initramfs` label, or the rule it names.
const GuestRule *GuestInitramfsOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules);

// Whether the rule is the UML guest of a test that has no QEMU target
// (uml_test_target in test/qemu/qemu_test.bzl): a cc_test of the UML runner,
// whose --label, the label of its rows in test_needs.txt, is its own. A UML
// target whose --label is another's is that test's second way of running,
// and its rows are that test's.
bool IsUmlGuestTest(const GuestRule &rule);

// A guest test: a rule that boots QEMU with a modules bundle (the host-only
// tests of the runner use a fake qemu and have none), or the UML guest of a
// test that has no QEMU target.
bool IsGuestTest(const GuestRule &rule);

// The name of the modules bundle of a guest test (modules_<name>.cpio.gz): in
// the `modules` attribute of a _tla_trace_test, in the arguments of a
// qemu_test, in the data of a UML guest (which has no modules to load, and
// names its archive only for this check). Empty for a guest test that names
// none.
std::optional<std::string> GuestModulesBundle(const GuestRule &rule);

// The guest's CPUs, from the cpu:N tag qemu_test sets; 1 without one.
int GuestCpus(const GuestRule &rule);

// What the own files of a guest test read of the accelerator, as `reader`, one
// of GuestSwitches(), returns it. A file that does not exist adds a line to
// problems.
std::vector<std::string> AcceleratorReads(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, GuestReader &reader,
    std::vector<std::string> *problems);

}  // namespace dcfs

#endif  // TOOLS_GUEST_TEST_GRAPH_H_
