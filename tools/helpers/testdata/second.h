// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixture of //tools/helpers:catalogue_test.
#ifndef DCFS_TOOLS_HELPERS_TESTDATA_SECOND_H_
#define DCFS_TOOLS_HELPERS_TESTDATA_SECOND_H_

#include "tools/helpers/testdata/first.h"

namespace dcfs {

inline int SecondFixture() { return FirstFixture() + 1; }

}  // namespace dcfs

#endif  // DCFS_TOOLS_HELPERS_TESTDATA_SECOND_H_
