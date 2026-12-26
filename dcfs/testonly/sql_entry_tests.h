// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SQL_ENTRY_TESTS_H_
#define DCFS_TESTONLY_SQL_ENTRY_TESTS_H_

// One registered test for each entry of a group (SqlEntry::group,
// dcfs/testonly/sql_entries.cc): the function against its specification over
// every database of the derived scope, and every mutant found
// (sql_exhaustive.h). A target registers its own group, so that no target
// holds more than a minute or so of them.

#include <string_view>

#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {

// Registers the tests of `part` of each entry of the group of that name
// (SqlGroupName); true, so that a target can call it from the initializer of a
// variable. A name that is no group's, or a group with no entry, registers a
// test that fails, so that the target does not pass with nothing run.
bool RegisterEntryTests(std::string_view name, SqlPart part);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SQL_ENTRY_TESTS_H_
