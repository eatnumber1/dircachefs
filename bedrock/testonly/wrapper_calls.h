// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether each link-time wrapper of a test binary fired (F1546). A test
// wraps a function with -Wl,--wrap=X and defines __wrap_X; if the name goes
// stale but is still some real symbol (write, where the code now calls
// pwrite), or the code never reaches the wrapper, the test passes without
// its fault ever happening. Where a wrapper does its work (injects, records,
// diverts; not at its entry, which a libc function like write reaches from
// anywhere) it counts a firing:

//   [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit
//       WrapperCalls calls asm("__dcfs_wrapper_calls_X"){
//           WrapperScope::kScenario, ""};
//   calls.Fired();

// The static is in the section dcfs_wrappers, which the linker collects
// whether or not the wrapper ever runs, and its label carries the X of the
// wrapper's --wrap=X: //tools:wrap_binds_tree_test finds the label in each
// linked binary, so a --wrap without a counter fails the build.

// The target declares what its run covers, not the filter's shape:
// wrapped_qemu_cc_test (wrapper_calls.bzl) passes --dcfs_wrappers=suite
// (every counter is checked: the target runs all the tests that fire them) or
// =scenario (only kScenario ones: the target runs the scenario that fires
// them), and a run without the flag checks nothing.

// A gtest environment, linked in by Fired, fails the run for each counter
// that never fired, unless the check is off for the run: a filter that came
// from the environment and not from the target's arguments, GTEST_TOTAL_SHARDS
// above 1 (shards are separate guests whose firings cannot be summed: a
// sharded binary's wrappers are proven by its unsharded runs or not at all),
// a repeat, disabled tests, or a failed or skipped test. (A run of no test
// never reaches the environment: gtest sets environments up only if a test
// runs.)
#ifndef BEDROCK_TESTONLY_WRAPPER_CALLS_H_
#define BEDROCK_TESTONLY_WRAPPER_CALLS_H_

#include <atomic>
#include <cstdint>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bedrock {

// When a wrapper that never fired is a failure.
enum class WrapperScope {
  // In a target that declares scenario or suite: the wrapper is the fault of
  // a scenario, and the target runs that scenario.
  kScenario,
  // Only in a target that declares suite: the wrapper is a fake of the whole
  // suite, which a target running some of its tests need not reach.
  kSuite,
  // Never: installed, and legitimately not reached by the test; `reason`
  // says why.
  kOptional,
};

struct WrapperCalls {
  // `where` is the place of the counter: the wrapper, in a failure's report.
  constexpr WrapperCalls(
      WrapperScope scope_in, std::string_view reason_in,
      std::source_location where_in = std::source_location::current())
      : scope(scope_in), reason(reason_in), where(where_in) {}

  // Counts one firing. Out of line, so that a binary with a counter links
  // the check that reads it.
  void Fired();

  // The firings so far, those of a forked child that ran with the counters
  // of this process included.
  uint64_t Total() const;

  WrapperScope scope;
  std::string_view reason;
  std::source_location where;
  std::atomic<uint64_t> fires{0};
};

// The flags of a run's command line (/proc/self/cmdline, NUL-separated) that
// the check reads: --dcfs_wrappers, --dcfs_wrapper_cover and --gtest_filter, if
// present.
struct WrapperFlags {
  std::string declared;
  std::optional<std::string> gtest_filter;
  // More than one --gtest_filter: the target gave one, someone added another.
  bool filter_repeated = false;
  // --dcfs_wrapper_cover: the list in BUILD.bazel of the tests a suite target
  // runs, if it runs a list and not every test.
  std::string cover_list;
};
WrapperFlags ReadWrapperFlags(std::string_view cmdline);

// What the check needs to know of a run.
struct WrapperRun {
  // The target's --dcfs_wrappers: "suite", "scenario", or anything else for
  // none.
  std::string_view declared;
  // The list of tests the suite runs (WrapperFlags::cover_list), or empty.
  std::string_view cover_list = {};
  // The effective gtest filter is not the one of the target's arguments.
  bool filter_overridden = false;
  int total_shards = 1;
  int repeat = 1;
  bool also_run_disabled = false;
  bool failed = false;
  int skipped = 0;
};

// The counters linked into this binary.
std::span<const WrapperCalls> LinkedWrapperCalls();

// One line for each counter of `counters` that never fired and the target
// declared it would: none if the target declared nothing or the run was
// partial in any way WrapperRun has.
std::vector<std::string> UnfiredWrappers(std::span<const WrapperCalls> counters,
                                         const WrapperRun &run);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_WRAPPER_CALLS_H_
