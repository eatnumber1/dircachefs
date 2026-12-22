// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The needs of test/qemu/test_needs.txt and which of them
// //tools:test_needs_test derives both ways, for that test and for the
// weakens check (tools/weakens_lists.h), which holds the others to a person's
// judgement.
#ifndef TOOLS_TEST_NEEDS_VOCABULARY_H_
#define TOOLS_TEST_NEEDS_VOCABULARY_H_

#include <string>
#include <vector>

#include "absl/container/btree_set.h"

namespace dcfs {

// The modules every guest test loads for its filesystems and disks; a row
// names the modules beyond these.
const absl::btree_set<std::string> &NeedBaseline();

// Module names as the bundle a qemu_test loads spells them
// (modules_<name>_<name>.cpio.gz); names contain underscores.
const std::vector<std::string> &NeedKnownModules();

// The needs a row may name. cpus_faster is not a need: it marks a test with
// two or more CPUs that keeps them because it is faster or behaves differently
// with one, and needs no real parallelism.
const absl::btree_set<std::string> &NeedVocabulary();

// Needs the check derives both ways: a row exists exactly when the derivation
// finds the need (one module_<name> for each module of the bundle beyond the
// baseline). The others are derived one way (a derived need needs its row) or
// are hand-listed: a row of one is a person's claim.
bool IsDerivedBothWays(const std::string &need);

}  // namespace dcfs

#endif  // TOOLS_TEST_NEEDS_VOCABULARY_H_
