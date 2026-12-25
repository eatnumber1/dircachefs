// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The entries of one group (DCFS_SQL_GROUP, which BUILD.bazel defines for each
// group's target): dcfs/testonly/sql_entries.cc.
#include "dcfs/testonly/sql_entry_tests.h"

namespace dcfs {
namespace {

const bool kRegistered = RegisterEntryTests(DCFS_SQL_GROUP);

}  // namespace
}  // namespace dcfs
