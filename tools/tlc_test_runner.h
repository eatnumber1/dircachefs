// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a tlc_test (third_party/tlaplus/tlc.bzl) runs and how it judges it: the
// options the rule writes, TLC's command line, and the verdict on what TLC
// printed and exited with. tools/tlc_test_main.cc runs TLC in between.
#ifndef DCFS_TOOLS_TLC_TEST_RUNNER_H_
#define DCFS_TOOLS_TLC_TEST_RUNNER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The attributes of a tlc_test. A path is relative to the runfiles, which are
// the working directory when the test starts.
struct TlcTestOptions {
  std::string java = {};
  std::string jar = {};
  std::string spec = {};
  std::string config = {};
  std::vector<std::string> srcs = {};
  std::vector<std::string> tlc_args = {};
  int workers = 0;
  // The JVM's heap limit, as -Xmx takes it.
  std::string xmx = {};
  // The outcome: a violation with this text, a deadlock, or, with neither, no
  // error.
  std::string expect_violation = {};
  bool expect_deadlock = false;
  // Lines TLC must print, whatever the outcome.
  std::vector<std::string> expect_output = {};
  std::optional<int64_t> expect_distinct_states = std::nullopt;
  // The committed coverage report, or empty.
  std::string coverage = {};
};

// Reads the options file the rule writes: a `key=value` line for each
// attribute, a list's key once for each element. An unknown key, a repeated
// one that is no list, a value that cannot be one and a missing key that every
// test has are errors.
absl::StatusOr<TlcTestOptions> ParseTlcTestOptions(std::string_view text);

// The inputs TLC reads, from the name each has in TLC's directory to its path.
// TLC reads every module from one directory, so two inputs that share a name
// are an error.
absl::StatusOr<absl::btree_map<std::string, std::string>> TlcInputs(
    const TlcTestOptions &options);

// TLC's command, for a run in `work` that starts from the runfiles `root` and
// keeps its temporary files in `tmp`. It has no more workers than `cpus`: a
// long check asks for more than a CI runner has, and the states are the same
// for any number.
std::vector<std::string> TlcArgv(const TlcTestOptions &options,
                                 std::string_view root, std::string_view work,
                                 std::string_view tmp, int cpus);

struct TlcVerdict {
  bool passed = false;
  // What the test says after TLC's own output, whole lines. A failure's reason
  // is the last of them. tools/mutation/mutate.py reads these texts.
  std::string report = {};
};

// Judges the TLC run that printed `output` and exited with `status`, or was
// ended by a signal, which is 128 more than the signal, as a shell has it.
// `coverage` is the text of the committed coverage report, if there is one.
// An error is a report that cannot be read.
absl::StatusOr<TlcVerdict> JudgeTlc(const TlcTestOptions &options, int status,
                                    std::string_view output,
                                    std::string_view coverage);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TLC_TEST_RUNNER_H_
