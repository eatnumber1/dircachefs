// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_INVARIANT_RULES_H_
#define DCFS_TESTONLY_INVARIANT_RULES_H_

// The invariants of the database that are one SQL text each: "a row for each
// violation". The invariant checker (invariant_checker.cc) runs them on the
// live cache, and the exhaustive tests (sql_exhaustive.cc) run them on every
// database of a scope, before the function (a database no run of dcfs makes
// is not one to ask it about) and after (a function that makes one out of a
// possible one is found).

#include "dcfs/fixed_string.h"

namespace dcfs {

// A stub row (subvolumes) and its name (dentries): a refused name has its
// stub and a present or absent one has none; a stub has a name that is
// refused or unknown. One row for each violation: the table and the rowid.
inline constexpr auto kSqlStubRuleViolations = FixedString(
    "SELECT 'dentries', d.rowid FROM dentries AS d "
    "WHERE (d.state = 'refused') > EXISTS (SELECT 1 FROM subvolumes AS s "
    "WHERE s.parent = d.parent AND s.name = d.name) "
    "OR (d.state IN ('present', 'absent') AND EXISTS (SELECT 1 FROM "
    "subvolumes AS s WHERE s.parent = d.parent AND s.name = d.name)) "
    "UNION ALL SELECT 'subvolumes', s.rowid FROM subvolumes AS s "
    "WHERE NOT EXISTS (SELECT 1 FROM dentries AS d WHERE d.parent = s.parent "
    "AND d.name = s.name AND d.state IN ('refused', 'unknown'))");

}  // namespace dcfs

#endif  // DCFS_TESTONLY_INVARIANT_RULES_H_
