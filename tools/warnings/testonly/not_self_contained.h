// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A header that does not compile alone: size_t is not declared here. The
// style lint refuses it: //tools:style_matchers_test expects the refusal
// (test_a_header_that_does_not_compile_alone_is_refused).
#ifndef DCFS_TOOLS_WARNINGS_TESTONLY_NOT_SELF_CONTAINED_H_
#define DCFS_TOOLS_WARNINGS_TESTONLY_NOT_SELF_CONTAINED_H_

namespace dcfs {
size_t NotSelfContained();
}  // namespace dcfs

#endif  // DCFS_TOOLS_WARNINGS_TESTONLY_NOT_SELF_CONTAINED_H_
