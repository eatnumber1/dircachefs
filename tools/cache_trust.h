// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tests that Bazel cannot trust the cache for: a tag that takes a test
// out of the cache or the sandbox, or pins it to this machine, needs a line
// in tools/cache_trust_allow.txt that says why (//tools:cache_trust_test).
#ifndef TOOLS_CACHE_TRUST_H_
#define TOOLS_CACHE_TRUST_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

// The label of the one no-sandbox line that covers every guest test.
inline constexpr std::string_view kCacheTrustGuestTests = "<guest tests>";

// One refusal for each way the tests of the graph and the allowlist text
// disagree (groundrules/refusal.h); empty when they agree. row_exists says
// whether the follow-up row of that id has a file.
std::vector<Refusal> CacheTrustProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::string_view allowlist,
    absl::FunctionRef<bool(const std::string &)> row_exists);

}  // namespace dcfs

#endif  // TOOLS_CACHE_TRUST_H_
