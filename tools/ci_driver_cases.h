// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cases that pin what CI's test driver does (tools/ci_test_driver.h), and
// the stand-in for the Bazel gate they run against. The same cases ran against
// the script the driver replaced, .github/ci/test.sh, and their goldens
// (tools/testdata/ci_test_driver/) are what that script did.
#ifndef DCFS_TOOLS_CI_DRIVER_CASES_H_
#define DCFS_TOOLS_CI_DRIVER_CASES_H_

#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs::ci {

// What the stand-in answers.
struct Canned {
  std::map<std::string, std::vector<std::string>> labels_of_size;
  std::map<std::string, int> query_status_of_size;  // absent: 0
  // A cquery of a set that holds one of these labels fails.
  std::set<std::string> cquery_fails_for;
  std::set<std::string> incompatible;
  int test_status = 0;
};

struct Case {
  std::string name;
  std::vector<std::string> args;
  bool kvm = false;     // DCFS_CI_KVM=1
  std::string profile;  // DCFS_CI_PROFILE, or empty: unset
  Canned canned;
};

std::vector<Case> Cases();

struct Reply {
  int exit_code = 0;
  std::string out;
  std::string err;
};

// The program the driver runs for Bazel (the gate) and for the log collector.
// It answers from `canned` and records every call it gets in log(), in the
// form the goldens hold. The path of a --query_file is replaced by
// QUERY_FILE there, and the file's contents follow the call.
class GateDouble {
 public:
  explicit GateDouble(Canned canned) : canned_(std::move(canned)) {}

  Reply Handle(
      std::span<const std::string> argv,
      absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)>
          read_file);
  const std::string &log() const { return log_; }

 private:
  // `bazel query` and `bazel cquery`, as the gate passes them on.
  Reply Query(std::string_view expression) const;
  Reply Cquery(std::string_view query_file) const;

  // The exit status of a command the stand-in does not know: the shell's
  // "command not found".
  static constexpr int kUnknownCall = 127;

  Canned canned_;
  std::string log_;
};

// What a run did, as far as the goldens see it.
struct Outcome {
  int exit_code = 0;
  std::string out;     // standard output
  std::string output;  // standard output and error, in the order written
  std::string calls;   // GateDouble::log()
  std::string made_directory;  // the profile's directory, or empty
};

// The text of a golden: the case, then the outcome.
std::string Golden(const Case &test_case, const Outcome &outcome);

}  // namespace dcfs::ci

#endif  // DCFS_TOOLS_CI_DRIVER_CASES_H_
