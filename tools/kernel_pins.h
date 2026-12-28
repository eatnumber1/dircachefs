// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The graph half of the check of the kernel facts the code cites (row F4066,
// docs/rules/style/kernel-citation-form.md): a comment of a product source
// that says `Pinned: Suite.Case` rests on a case that exists, that runs
// without dcfs (no test target that holds it reaches a label of
// tools/kernel_fact_dcfs.txt, by any edge of //tools:test_graph), and that
// runs on every kernel of @bedrock//test/env:kernel.bzl, before a landing or
// every night; bedrock's CI does that for a case of its own. The form half,
// which asks that a comment have a form, is //tools/repo_shape
// (kernel_fact_pins).
#ifndef DCFS_TOOLS_KERNEL_PINS_H_
#define DCFS_TOOLS_KERNEL_PINS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

// A case a comment pins and where the comment is.
struct PinnedCase {
  std::string name;   // Suite.Case
  std::string place;  // file:line
};

// The `Pinned: Suite.Case [, Suite.Case...]` of each line of the source
// `path` that has `Pinned:` (a comment's; any line, as the form half reads a
// later line of a block comment that has no star), with their places.
std::vector<PinnedCase> PinnedCasesOf(std::string_view path,
                                      std::string_view text);

// Whether `path` is a source whose comments are read for kernel facts:
// dcfs/*.cc, *.h and *.sql, no test, nothing under testonly/ and nothing
// under released_schemas/, whose files are frozen copies of schema.sql that
// may not be edited to add a form. The form half reads the same.
bool IsProductSource(std::string_view path);

// The `Suite.Case` of each TEST, TEST_F and TEST_P the source defines.
std::vector<std::string> DefinedCasesOf(std::string_view text);

// The kernels of @bedrock//test/env:kernel.bzl: the keys of KERNEL_RELEASES and
// the DEFAULT_KERNEL, which BUILD hands to the test, so that none is spelt
// anew.
struct Kernels {
  std::vector<std::string> names;
  std::string default_name;
};

// What the pins are judged against besides the graph.
struct KernelPinWorld {
  // The labels of tools/kernel_fact_dcfs.txt: what a native case must not
  // reach.
  absl::btree_set<std::string> dcfs;
  Kernels kernels;
  // The labels of the manual tests something runs every night: a target that
  // is manual and not among them runs neither before a landing nor nightly.
  absl::btree_set<std::string> run_every_night;
  // The cases that fusewire's tests hold, each on every kernel, by its own CI
  // (//kernel:fact_cases.txt there): a pin may name one.
  absl::btree_set<std::string> fusewire;
  // The sources of bedrock's guest tests. Its CI runs each on every kernel
  // before a landing (//test/bedrock:other_kernels there), and none has dcfs.
  absl::btree_set<std::string> bedrock_tests;
};

// fusewire's list: the series of the kernels its cases run on, and the cases.
struct ModuleCases {
  std::vector<std::string> series;
  absl::btree_set<std::string> cases;
};

// Reads the list: a line `kernels SERIES...`, one `Suite.Case` per line, and
// `#` comments.
ModuleCases ModuleCasesOf(std::string_view text);

// The labels of tools/kernel_fact_dcfs.txt (one per line, `#` comments).
absl::btree_set<std::string> DcfsLabelsOf(std::string_view text);

// What is wrong with the pins, one line each, saying how to fix it. `defined`
// holds, for each `Suite.Case` of the test sources, the paths of the files
// that define it; a case of `world.fusewire` needs none. A label of the set
// that the graph does not hold is a problem too, so that the set cannot go
// stale into silence.
std::vector<std::string> KernelPinProblems(
    const std::vector<PinnedCase> &pins,
    const absl::btree_map<std::string, std::vector<std::string>> &defined,
    const absl::btree_map<std::string, GuestRule> &rules,
    const KernelPinWorld &world);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PINS_H_
