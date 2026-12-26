// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The entries of one group (dcfs/testonly/sql_entries.cc), or one part of each
// of them: DCFS_SQL_GROUP, DCFS_SQL_PART and DCFS_SQL_PARTS, which BUILD.bazel
// defines for each target.
#include "dcfs/testonly/sql_entry_tests.h"
#include "dcfs/testonly/sql_exhaustive.h"

namespace dcfs {
namespace {

const bool kRegistered = RegisterEntryTests(
    DCFS_SQL_GROUP, SqlPart{.index = DCFS_SQL_PART, .count = DCFS_SQL_PARTS});

}  // namespace
}  // namespace dcfs
