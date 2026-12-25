// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The entries of the dirty group (the dirty set and the recovery after a
// crash): dcfs/testonly/sql_entries.cc.
#include "dcfs/testonly/sql_entry_tests.h"

namespace dcfs {
namespace {

const bool kRegistered = RegisterEntryTests("dirty");

}  // namespace
}  // namespace dcfs
