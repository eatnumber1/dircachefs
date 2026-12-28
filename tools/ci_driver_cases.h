// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cases that pin what CI's test driver does (tools/ci_test_driver.h), and
// the stand-in for the Bazel gate they run against. The same cases ran against
// the bash script the driver replaced, and their goldens
// (tools/testdata/ci_test_driver/) are what that script did.
#ifndef DCFS_TOOLS_CI_DRIVER_CASES_H_
#define DCFS_TOOLS_CI_DRIVER_CASES_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What the stand-in answers.
struct CiCanned {
  absl::btree_map<std::string, std::vector<std::string>> labels_of_size;
  absl::btree_map<std::string, int> query_status_of_size;  // absent: 0
  // A cquery of a set that holds one of these labels fails.
  absl::btree_set<std::string> cquery_fails_for;
  absl::btree_set<std::string> incompatible;
  // The untagged targets the rounds of the search for dependents of the
  // analyzer's library find, round by round (a round past the end finds
  // none), and the exit status of the query. A label is a rule's; a file is
  // `generated file //x:y`, as --output=label_kind prints it.
  std::vector<std::vector<std::string>> analyzer_rounds;
  int analyzer_query_status = 0;
  int test_status = 0;
  // The exit statuses of the first `bazel test`s, before `test_status`.
  std::vector<int> first_test_statuses;
};

struct CiCase {
  std::string name;
  std::vector<std::string> args;
  bool kvm = false;     // DCFS_CI_KVM=1
  std::string profile;  // DCFS_CI_PROFILE, or empty: unset
  CiCanned canned;
};

std::vector<CiCase> CiCases();

struct CiReply {
  int exit_code = 0;
  std::string out = {};
  std::string err = {};
};

// The program the driver runs for Bazel (the gate).
// It answers from `canned` and records every call it gets in log(), in the
// form the goldens hold. The path of a --query_file is replaced by
// QUERY_FILE there, and the file's contents follow the call.
class CiGateDouble {
 public:
  explicit CiGateDouble(CiCanned canned) : canned_(std::move(canned)) {}

  CiReply Handle(
      std::span<const std::string> argv,
      absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)>
          read_file);
  const std::string &log() const { return log_; }

 private:
  // `bazel query` and `bazel cquery`, as the gate passes them on.
  CiReply Query(std::string_view expression) const;
  CiReply AnyQuery(std::string_view expression);
  CiReply AnalyzerDependents();
  CiReply Cquery(std::string_view query_file) const;

  // The exit status of a command the stand-in does not know: the shell's
  // "command not found".
  static constexpr int kUnknownCall = 127;

  CiCanned canned_;
  std::string log_;
  size_t analyzer_round_ = 0;
};

// What a run did, as far as the goldens see it.
struct CiOutcome {
  int exit_code = 0;
  std::string out;     // standard output
  std::string output;  // standard output and error, in the order written
  std::string calls;   // CiGateDouble::log(), and the logs kept
  std::string made_directory;  // the profile's directory, or empty
};

// The text of a golden: the case, then the outcome.
std::string CiGolden(const CiCase &test_case, const CiOutcome &outcome);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_DRIVER_CASES_H_
