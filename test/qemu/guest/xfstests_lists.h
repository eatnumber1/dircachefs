// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_XFSTESTS_LISTS_H_
#define TEST_QEMU_GUEST_XFSTESTS_LISTS_H_

// Which of xfstests' tests run on a file system, and what each must do. The
// lists are the caller's texts, so nothing here names a file system.
//
// A list has one "generic/NNN <reason>" line per test; blank lines and lines
// starting with '#' are no lines of it. The outcome of every test that runs
// must be the listed one (XfstestsUnexpected), in both directions, so that the
// lists stay true: a listed failure that passes is as wrong as an unlisted one.

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"

namespace dcfs {

struct XfstestsEntry {
  std::string id;
  std::string reason;  // its words, each after one space
};

// The entries of the list `text`, in its order.
std::vector<XfstestsEntry> XfstestsEntries(std::string_view text);

struct XfstestsLists {
  std::vector<XfstestsEntry> expected_failures = {};
  // The tests that xfstests itself says cannot run, with the reason it gives
  // (XfstestsReason). One that differs between two kinds of guest is listed
  // for each, as `qemu: R1 || uml: R2`.
  std::vector<XfstestsEntry> not_run = {};
  // The tests that are never started, and why.
  std::vector<XfstestsEntry> excluded = {};
};

// The ids of the tests in `group` ("auto", "quick", ...), sorted, but for the
// excluded ones. `group_list` is the text of xfstests' tests/generic/group.list
// ("NNN group group..." per test).
std::vector<std::string> XfstestsInGroup(
    std::string_view group_list, std::string_view group,
    std::span<const XfstestsEntry> excluded);

// The tests of `ids` in shard `shard` of `shards`, 1 being the first, in their
// order. A test's shard is a hash of its name alone, so a test that is added or
// removed moves no other. InvalidArgument if there is no such shard, or for an
// id with a byte that is not printable ASCII.
absl::StatusOr<std::vector<std::string>> XfstestsShard(
    std::span<const std::string> ids, int shard, int shards);

// What is wrong with `lists`, one line each: an entry without a reason, listed
// twice or not in `group_list`, a test in two of the lists, and one that is
// expected to fail or not to run but is not in `selected`, the tests of all
// shards.
std::vector<std::string> XfstestsListProblems(
    std::string_view group_list, const XfstestsLists &lists,
    std::span<const std::string> selected);

// kNoResult is no outcome of a test that a list can name: xfstests ended
// without saying what it did.
enum class XfstestsOutcome { kPass, kFail, kNotRun, kNoResult };

struct XfstestsResult {
  std::string id;
  XfstestsOutcome outcome;
  // Why xfstests did not run it (XfstestsReason), or what is known of a
  // failure or of a run without a result.
  std::string detail = {};

  // How a failed EXPECT prints it.
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const XfstestsResult &result) {
    constexpr std::array<std::string_view, 4> kOutcomes = {
        "passed", "failed", "did not run", "had no result"};
    absl::Format(&sink, "%s %s: %s", result.id,
                 kOutcomes[static_cast<size_t>(result.outcome)], result.detail);
  }
};

// The first line of `text`, what xfstests wrote of a test it did not run, as
// the lists have it: a number is N, so that a size or a pid does not change it,
// white space is one space, and it is cut after 100 characters.
std::string XfstestsReason(std::string_view text);

// The reason that a list entry's `listed` has for the guest `guest`, "qemu" or
// "uml": all of it, unless it has one for each. None if it has none for it.
std::optional<std::string_view> XfstestsReasonIn(std::string_view listed,
                                                 std::string_view guest);

// How `results` differ from what `lists` say of `ids`, one line each; none if
// each test of `ids` has the outcome listed for it, a pass if none is. A test
// with no result, or with two, is a difference too, and so is a run with none.
// `guest` is "qemu" or "uml", whose reason counts where the lists have one for
// each.
std::vector<std::string> XfstestsUnexpected(
    const XfstestsLists &lists, std::span<const std::string> ids,
    std::span<const XfstestsResult> results, std::string_view guest);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_XFSTESTS_LISTS_H_
