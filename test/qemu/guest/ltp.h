// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_LTP_H_
#define TEST_QEMU_GUEST_LTP_H_

// Runs cases of LTP (github.com/linux-test-project/ltp) in a directory of any
// file system. A case is one program; its exit status is its verdict.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

enum class LtpVerdict { kPass, kFail, kSkip };

// What one case did.
struct LtpResult {
  LtpVerdict verdict = LtpVerdict::kPass;
  // The guest's CLOCK_MONOTONIC time around the run.
  double seconds = 0.0;
  // Why a case was skipped (empty when its output named no reason) or how a
  // failed one ended: "exited 2", "was killed by signal 9".
  std::string reason;
  std::string output;
};

// The lock cases among the files of `programs`, sorted
// (test/qemu/ltp_case_name.h). NotFound if it holds none.
absl::StatusOr<std::vector<std::string>> LtpLockCases(
    const std::string &programs);

// Runs each of `cases`, programs in the directory `programs`, once, in a new
// directory of its own below `directory`, and prints its verdict:
// "ltp: NAME pass|fail|skip SECONDS". The results are by case name. An error
// is a case that could not be run at all, which is no verdict.
absl::StatusOr<absl::btree_map<std::string, LtpResult>> RunLtp(
    std::string_view programs, std::span<const std::string> cases,
    std::string_view directory);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_LTP_H_
