// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_OWN_FILTER_H_
#define BEDROCK_TESTONLY_OWN_FILTER_H_

#include <optional>
#include <string>
#include <string_view>

namespace bedrock {

// F1560: `bazel test --test_filter` reaches a guest's gtest as GTEST_FILTER in
// its environment (`env_filter`), and gtest lets the target's own
// --gtest_filter argument (in `cmdline`, /proc/self/cmdline's NUL-separated
// arguments) win over it, so the run would be of other cases than the ones
// asked for. The message that says so, or "" when the run has no such pair.
std::string OwnFilterConflict(std::optional<std::string_view> env_filter,
                              std::string_view cmdline);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_OWN_FILTER_H_
