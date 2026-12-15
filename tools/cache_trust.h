// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tests that Bazel cannot trust the cache for: a tag that takes a test
// out of the cache or the sandbox, or pins it to this machine, needs a line
// in tools/cache_trust_allow.txt that says why (//tools:cache_trust_test).
#ifndef TOOLS_CACHE_TRUST_H_
#define TOOLS_CACHE_TRUST_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "tools/guest_test_graph.h"

namespace cache_trust {

// The label of the one no-sandbox line that covers every guest test.
inline constexpr std::string_view kGuestTests = "<guest tests>";

// One message for each way the tests of the graph and the allowlist text
// disagree; empty when they agree. row_exists says whether the follow-up
// row of that id has a file.
std::vector<std::string> Problems(
    const std::map<std::string, guest_graph::Rule> &rules,
    std::string_view allowlist,
    absl::FunctionRef<bool(const std::string &)> row_exists);

}  // namespace cache_trust

#endif  // TOOLS_CACHE_TRUST_H_
