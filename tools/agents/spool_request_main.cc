// SPDX-License-Identifier: MIT
// spool_request --spool=DIR --kind=KIND --lane=N --branch=B [--name=NAME]
// Asks the merge spool for one operation (spool_client.h): it submits the
// request and waits for the answer, and prints the answer's reason and output
// tail, each non-empty one on its own line. Exit codes: 0 granted; 1 refused;
// 2 usage or an I/O error.
#include <string>
#include <string_view>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_client.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, spool, "", "the spool directory (required).");
ABSL_FLAG(std::string, kind, "",
          "the operation: check, merge or keep_ref (required).");
ABSL_FLAG(std::string, lane, "", "the lane's number, 1 to 3 digits.");
ABSL_FLAG(std::string, branch, "", "the branch, as the lane names it.");
ABSL_FLAG(std::string, name, "", "the ref's name, for the keep_ref kind.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "spool_request --spool=DIR --kind=KIND --lane=N --branch=B "
    "[--name=NAME]: asks the merge spool for one operation and prints the "
    "answer.";
constexpr int kUsageExit = 2;
constexpr int kRefusedExit = 1;

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  absl::ParseCommandLine(argc, argv);
  std::string spool = absl::GetFlag(FLAGS_spool);
  std::string kind = absl::GetFlag(FLAGS_kind);
  std::string lane = absl::GetFlag(FLAGS_lane);
  std::string branch = absl::GetFlag(FLAGS_branch);
  std::string name = absl::GetFlag(FLAGS_name);
  if (spool.empty() || kind.empty() || lane.empty() || branch.empty()) {
    absl::FPrintF(stderr, "%s\n", kUsage);
    return kUsageExit;
  }
  // The request's fields, the id unset: the client stamps its own.
  dcfs::spool::SpoolRequest request;
  request.set_kind(kind);
  request.set_lane(lane);
  request.set_branch(branch);
  request.set_name(name);
  dcfs::spool::SystemIdSource ids;
  dcfs::spool::SpoolClient client(spool, ids);
  absl::StatusOr<std::string> submitted = client.Submit(request);
  if (!submitted.ok()) {
    absl::FPrintF(stderr, "spool_request: %s\n", submitted.status().ToString());
    return kUsageExit;
  }
  absl::StatusOr<dcfs::spool::SpoolAnswer> answer = client.Await(*submitted);
  if (!answer.ok()) {
    absl::FPrintF(stderr, "spool_request: %s\n", answer.status().ToString());
    return kUsageExit;
  }
  // The answer's fields, the empty ones omitted: the granted answer's reason
  // is "", and the refused answer's output tail may be "".
  for (std::string_view field : {answer->reason(), answer->output_tail()}) {
    if (!field.empty()) absl::FPrintF(stdout, "%s\n", field);
  }
  return answer->verdict() == "granted" ? 0 : kRefusedExit;
}
