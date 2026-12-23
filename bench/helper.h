// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The helper subcommands of dcfs_bench, which the guest scripts use:
// "mktree ROOT ENTRIES BIG" and "dm-delay NAME DEV MS".
#ifndef DCFS_BENCH_HELPER_H_
#define DCFS_BENCH_HELPER_H_

#include <optional>
#include <string_view>
#include <vector>

namespace dcfs {

// argv[0], the subcommand, then three arguments. The exit status when argv is
// one of the two helpers, else nothing: the run is a benchmark run.
std::optional<int> RunBenchHelper(const std::vector<std::string_view> &argv);

}  // namespace dcfs

#endif  // DCFS_BENCH_HELPER_H_
