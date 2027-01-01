// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pinned instruction counts of dcfs's operations (row F1640): what the
// callgrind dumps say, what the checked-in pins file says, and the verdict
// between them. An operation's count is the instructions the request loop ran
// for its requests, with their callees (dcfs, SQLite, Abseil, libc), and none
// of the test's own code. The verdict for one binary never varies, so it is
// cacheable; the 1% is a policy, not a tolerance for noise.
#ifndef DCFS_TESTONLY_INSTRUCTION_PINS_H_
#define DCFS_TESTONLY_INSTRUCTION_PINS_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// A change of more than this percentage of the pin, up or down, fails the
// operation: up is a cost to explain, down is a gain to keep.
inline constexpr uint64_t kInstructionPolicyPercent = 1;

// How many functions of an operation (the most instructions of their own)
// the pins file keeps, to say what moved.
inline constexpr size_t kPinnedFunctionCount = 20;

// How many bytes of a function's name a row or a report has; a longer name is
// cut there and ends in "...". The rows are for a reader, and a visitor's
// mangled name, thousands of characters, changes with every handler. chosen:
// two lines of a wide terminal.
inline constexpr size_t kPinnedNameBytes = 200;

// One dump of callgrind (`CALLGRIND_DUMP_STATS_AT(name)`): one operation.
struct OperationProfile {
  std::string name;
  // The instructions of the calls into the request loop, with their callees,
  // less `test_code`.
  uint64_t served = 0;
  // The part of those calls that is the test's own code running inside the
  // loop: its hooks (with what they call) and the trampolines of its wrapped
  // calls.
  uint64_t test_code = 0;
  // Every instruction of the dump, the test's own code outside the loop
  // included.
  uint64_t total = 0;
  // Instructions of each function's own code, by demangled name, less the
  // test's own functions.
  absl::btree_map<std::string, uint64_t> self;
  // Test-only functions the loop reached that are none of the known hooks or
  // trampolines: test code that is not accounted for, which fails the test.
  std::vector<std::string> unexpected;
};

// Which functions of a dump are the test's own, by the prefix of their
// demangled names.
struct CountedCode {
  // The function whose calls are the operation: its callees are `served`.
  std::string_view loop_entry;
  // Every function that is test code (hooks, wrappers, fixtures).
  std::span<const std::string_view> test_only;
  // Test code that calls the real function it wraps: only its own
  // instructions are the test's.
  std::span<const std::string_view> trampolines;
  // Test code that may run inside the loop, hooks the production code calls:
  // all of their instructions, and those of what they call, are the test's.
  std::span<const std::string_view> hooks;
};

// Reads a callgrind output file written with `--compress-strings=no
// --compress-pos=no`. The name is the dump's `desc: Trigger: Client Request:`.
absl::StatusOr<OperationProfile> ParseCallgrindDump(std::string_view dump,
                                                    const CountedCode &code);

// Instructions of an operation that a compiler could take away, and ours does
// not yet: a coroutine's frame, a nested one's, resume and suspend code, a call
// that could be inlined. What the program asks for is none of that, such as SQL
// statements, transactions and locks. russ, 2027-01-01: "'Future LLVM pass'
// becomes a valid exemption reason to the instruction ratchet. We note down
// each one, and work on them later."
struct FuturePass {
  // What the pass would do, in a word: `no-frame-until-a-wait`.
  std::string name;
  // Measured in the build that the pins are of, for as many of the operation.
  uint64_t count = 0;
  // Whether the pass would be right and useful for any C++ program, and the
  // place in the source. `general: PLACE`, or `russ DATE: PLACE` for one that
  // is not and that he has reviewed: "If there's anything that sits in between
  // (can be an LLVM pass but is not generic and without it it complicates the
  // code), I want to review it" (russ, 2027-01-01).
  std::string place;
};

// What the pins file keeps of an operation.
struct Pin {
  // The instructions less those of `future_passes`.
  uint64_t served = 0;
  std::vector<FuturePass> future_passes = {};
  // Function and its own instructions, the most first.
  std::vector<std::pair<std::string, uint64_t>> top = {};
};

// The pins file: `op/NAME COUNT` lines (the rows of the ratchet that
// //tools:grows_tool holds, `# shrink-only: count prefix=op/ prefix=pass/`),
// `pass/NAME/PASS COUNT | PLACE` lines (FuturePass), each after the `op/` line
// of its operation, and `fn/NAME`, tab, count, tab, function lines; `#` lines
// are comments.
absl::StatusOr<absl::btree_map<std::string, Pin>> ParsePins(
    std::string_view text);

// The pins file of `measured` (the operations in `order`, those measured),
// with the header comment `header` and the `future_passes` of `pins`.
std::string RenderPins(
    std::string_view header, std::span<const std::string_view> order,
    const absl::btree_map<std::string, Pin> &pins,
    const absl::btree_map<std::string, OperationProfile> &measured);

// The failures of `measured` against `pins`, one report per operation that,
// less its `future_passes`, is more than kInstructionPolicyPercent of its pin
// above or below it, or that has no pin or no measurement; empty when every
// operation holds. A report of an operation that moved has the functions that
// moved most.
std::vector<std::string> ComparePins(
    const absl::btree_map<std::string, Pin> &pins,
    const absl::btree_map<std::string, OperationProfile> &measured);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_INSTRUCTION_PINS_H_
