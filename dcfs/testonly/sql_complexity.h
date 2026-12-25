// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SQL_COMPLEXITY_H_
#define DCFS_TESTONLY_SQL_COMPLEXITY_H_

// What makes the text of a SQL statement complex, from its tokens
// (sql_text.h): the number the ratchet of sql_simple_test.cc holds (F3097;
// russ, 2026-12-24: "ok").

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
namespace dcfs {

// A construct that makes SQL text complex: its kind (join, sub, compound,
// case, cond) and its tokens' text, spaced. Two of one kind and text are one
// construct.
using SqlConstruct = std::pair<std::string, std::string>;

// The constructs of `sql` (a statement, or a trigger's text): each JOIN, each
// subquery (a parenthesised SELECT, WITH or VALUES: EXISTS, IN, a scalar and a
// CTE alike), each compound part (UNION, INTERSECT, EXCEPT), each CASE branch
// (WHEN), and each AND and OR of a WHERE, an ON, a HAVING and a trigger's WHEN.
// A `--` comment is no text.
absl::btree_set<SqlConstruct> SqlConstructs(std::string_view sql);

// The number of constructs of all `texts` together: a piece of text two of
// them share counts once.
int SqlComplexity(const std::vector<std::string_view> &texts);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SQL_COMPLEXITY_H_
