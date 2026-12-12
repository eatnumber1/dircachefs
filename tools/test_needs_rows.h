// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of test/qemu/test_needs.txt (`//label | need | evidence`) and the
// sets of guest tests they sort, for //tools:test_needs_test and
// //tools:test_needs_fit.
#ifndef TOOLS_TEST_NEEDS_ROWS_H_
#define TOOLS_TEST_NEEDS_ROWS_H_

#include <map>
#include <set>
#include <string>
#include <vector>

#include "tools/guest_test_graph.h"

namespace test_needs {

struct Row {
  int line = 0;
  std::string label;
  std::string need;
  std::string evidence;
};

// The rows of the file and a problem for each line that is not one.
std::vector<Row> ParseRows(const std::string &text,
                           std::vector<std::string> *problems);

// The guest tests of the graph with no row, or only cpus_faster rows: the
// ones that can run in any environment, since cpus_faster is not a need.
std::set<std::string> FitsAsItIs(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows);

// The guest tests of the graph with a row of a need other than cpus_faster.
std::set<std::string> WithNeeds(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows);

}  // namespace test_needs

#endif  // TOOLS_TEST_NEEDS_ROWS_H_
