// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a `Weakens:` line names a test target by its label (//PACKAGE:NAME): the
// one rule of the history gate's run-set stage (tools/history_gate.h,
// JudgeLostTest), which asks for each test that ran at BASE and not at TIP, and
// of the weakens check (tools/weakens.h), which tells the author at commit
// time what the gate will ask.
#ifndef DCFS_TOOLS_TEST_LABEL_H_
#define DCFS_TOOLS_TEST_LABEL_H_

#include <string_view>

namespace dcfs {

// Whether `line` holds `label` as a word: its whole text, with no name
// character on either side, except a colon or a full stop that ends the
// sentence (`//a:u: why`). A bare target name names nothing: the tree has
// several tests of one name in different packages.
bool NamesLabel(std::string_view line, std::string_view label);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TEST_LABEL_H_
