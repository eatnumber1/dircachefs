// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one glob matcher of the tests and their checks: `*` for any run of
// characters, `?` for one. gtest's --gtest_filter patterns
// (tools/known_bug_tests.h) and the setid differential's divergence rows
// (test/qemu/guest/setid_diff.h) are globs of this kind.
#ifndef DCFS_TESTONLY_GLOB_MATCH_H_
#define DCFS_TESTONLY_GLOB_MATCH_H_

#include <string_view>

namespace dcfs {

// Whether `name` matches `pattern`, all of it.
bool GlobMatches(std::string_view pattern, std::string_view name);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_GLOB_MATCH_H_
