// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of test/qemu/test_needs.txt (`//label | need | evidence`) and the
// sets of guest tests they sort, for //tools:test_needs_test and
// //tools:test_needs_fit.
#ifndef TOOLS_TEST_NEEDS_ROWS_H_
#define TOOLS_TEST_NEEDS_ROWS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "tools/guest_test_graph.h"
#include "tools/refusal.h"

namespace dcfs {

struct NeedRow {
  int line = 0;
  std::string label;
  std::string need;
  std::string evidence;
};

// The rows of the file and a refusal (tools/refusal.h) for each line that is
// not one.
std::vector<NeedRow> ParseNeedRows(const std::string &text,
                                   std::vector<Refusal> *problems);

// The label of the test that the rule `label` is a kernel variant of, or the
// label itself if it is none: a rule tagged dcfs-kernel-6-12 or
// dcfs-kernel-7-3 is its base test, the rule of its name less `_6_12` or
// `_latest`, on another kernel.
std::string VariantBaseLabel(const std::string &label, const GuestRule &rule);

// The rows with those of the kernel variants (test/qemu/kernel_variants.bzl)
// added: a rule tagged dcfs-kernel-6-12 or dcfs-kernel-7-3 is its base test,
// the rule of its name less `_6_12` or `_latest`, on another kernel, so it has
// the base's rows, which the file holds once.
std::vector<NeedRow> WithVariantRows(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::vector<NeedRow> rows);

// The hash of a test's name that shards the xfstests lists
// (guest/xfstests.shard.awk): Java's String.hashCode over the bytes.
uint32_t NameHash(std::string_view name);

// The shard, 1..k, of a test's name when the lists are sharded k ways.
int NeedShardOf(std::string_view name, int k);

// A guest kernel, by the label a guest test names it with among its inputs
// (//test/env:kernel), and the needs it provides (the needs of the files of
// `need | why` rows that build it, third_party/linux/qemu/provides*.txt).
struct NeedKernel {
  std::string label;
  absl::btree_set<std::string> provides;
};

// The problems of the rows against the kernels the guest tests run on. The
// first kernel is the default, the one a test runs on when it names none of
// them. A test whose rows have a need that some kernel provides and its own
// does not cannot run there; and a test on a kernel that provides a need the
// default does not (the kernel is not the default for that need: no NFS
// client) must have a row of it, or it would be listed as fitting any
// kernel. A test that names two kernels is a problem too, and so is an empty
// list of kernels: with none, no test could be checked.
std::vector<Refusal> NeedKernelProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels);

// The tests of a family (guest tests on the first kernel whose target name
// starts with `family`: the kernel facts) that lack a variant they can have.
// A kernel is a series kernel when it provides nothing the first does not (the
// 6.12, not the one with no NFS client); a family test with rows all of which
// such a kernel provides must have the variant `LABEL_SUFFIX` on it, where
// SUFFIX is what follows `kernel_` in the kernel's label, so that its facts
// are pinned on every series; a test with a row the kernel lacks (6.18's
// fuse_io_uring on 6.12) has none, and NeedKernelProblems refuses one made.
std::vector<Refusal> NeedVariantProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels,
    std::string_view family);

// The guest tests tagged for a series kernel (dcfs-kernel-6-12 or
// dcfs-kernel-7-3, whatever their names) that do not run on it: each has that
// series' kernel among its inputs, `//test/env:kernel` with the suffix
// (`_6_12`, `_latest`) of its name's, and no other kernel of the list.
std::vector<Refusal> KernelTagProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedKernel> &kernels);

// The tests that opt out of kernel variants (tagged dcfs-kernel-series-off, by
// `kernel_series = "reason"`) against the rows of
// test/qemu/kernel_series_off.txt, the list that only shrinks: a row is a label
// or a family `PREFIX*`. A test with no row is a problem, so a new opt-out says
// so in a `Grows:` trailer; so is a row that no test matches.
std::vector<Refusal> KernelSeriesOffProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::string_view text);

// The guest tests of the graph with no row, or only cpus_faster rows: the
// ones that can run in any environment, since cpus_faster is not a need.
absl::btree_set<std::string> FitsAsItIs(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows);

// The guest tests of the graph with a row of a need other than cpus_faster.
absl::btree_set<std::string> WithNeeds(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows);

}  // namespace dcfs

#endif  // TOOLS_TEST_NEEDS_ROWS_H_
