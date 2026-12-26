// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stands in for xfstests' `check` in xfstests_test.cc: prints and writes what
// check does for the tests it is given (check, xfstests 2026.05.17: the name
// when a test starts, the results/ files, and the last lines `Ran:`, `Not run:`
// and `Failures:`). The file `plan` of the current directory says what each
// does, one `ID WHAT` per line: fail, notrun, interrupt (check gets a signal in
// the test), interrupt-once, daemon (the test leaves a process behind that has
// the output, until the FIFO `daemon` is written to) or watch (the test ends
// when its name has come out of the FIFO `log`, the runner's output); any other
// test passes. Each call adds a line with its arguments to the file `calls`.
#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

// Leaves a process that has this one's output, as a mount leaves a daemon.
absl::Status LeaveDaemon() {
  static_cast<void>(std::fflush(stdout));
  ASSIGN_OR_RETURN(pid_t pid, dcfs::syscalls::fork());
  if (pid != 0) return absl::OkStatus();
  bool released = dcfs::ReadFileToString("daemon").ok();
  dcfs::syscalls::_exit(released ? EXIT_SUCCESS : EXIT_FAILURE);
}

// Returns when the log, which stays open, has the name of the test `id`.
absl::Status WaitForNameInLog(std::string_view id) {
  static_cast<void>(std::fflush(stdout));
  ASSIGN_OR_RETURN(dcfs::FileDescriptor log,
                   dcfs::BackingOpenat(dcfs::DirFd::kCwd, "log", O_RDONLY));
  std::string seen;
  while (!absl::StrContains(seen, id)) {
    // chosen: more than check prints before the name.
    constexpr size_t kPiece = 256;
    std::array<char, kPiece> piece = {};
    ASSIGN_OR_RETURN(size_t size,
                     dcfs::BackingRead(log, piece.data(), piece.size()));
    if (size == 0) return dcfs::InternalErrorBuilder() << "the log ended";
    absl::StrAppend(&seen, std::string_view(piece.data(), size));
  }
  return absl::OkStatus();
}

// What the test `id` does beside its result.
absl::Status RunTest(std::string_view id, std::string_view what) {
  if (what == "watch") return WaitForNameInLog(id);
  return what == "daemon" ? LeaveDaemon() : absl::OkStatus();
}

// `check` has an empty input: a test that read one would wait for a person.
absl::Status ExpectNoInput() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the program has one thread
  if (std::getchar() != EOF) {
    return dcfs::FailedPreconditionErrorBuilder() << "check has an input";
  }
  return absl::OkStatus();
}

absl::Status Check(std::span<const std::string> ids) {
  RETURN_IF_ERROR(ExpectNoInput());
  ASSIGN_OR_RETURN(std::string plan_text, dcfs::ReadFileToString("plan"));
  ASSIGN_OR_RETURN(std::string calls, dcfs::ReadFileToString("calls"));
  ASSIGN_OR_RETURN(std::string lines,
                   dcfs::EnvironmentValueOfThisProcess("DIFF_LENGTH"));
  bool first = calls.empty();
  RETURN_IF_ERROR(dcfs::WriteStringToFile(
      "calls", absl::StrCat(calls, absl::StrJoin(ids, " "), "\n")));
  absl::btree_map<std::string, std::string> plan;
  for (std::string_view line :
       absl::StrSplit(plan_text, '\n', absl::SkipEmpty())) {
    std::pair<std::string, std::string> entry = absl::StrSplit(line, ' ');
    plan.insert(entry);
  }
  absl::PrintF("FSTYP         -- fake\n\n");
  std::vector<std::string> ran;
  std::vector<std::string> not_run;
  std::vector<std::string> failures;
  bool interrupted = false;
  for (const std::string &id : ids) {
    std::string what = plan[id];
    absl::PrintF("%s       ", id);
    ran.push_back(id);
    interrupted = what == "interrupt" || (what == "interrupt-once" && first);
    if (interrupted) break;
    RETURN_IF_ERROR(RunTest(id, what));
    std::string result = absl::StrCat("results/", id);
    if (what == "notrun") {
      RETURN_IF_ERROR(dcfs::WriteStringToFile(absl::StrCat(result, ".notrun"),
                                              "needs  5GB on /mnt\nmore\n"));
      absl::PrintF("[not run] needs 5GB on /mnt\n");
      not_run.push_back(id);
    } else if (what == "fail") {
      RETURN_IF_ERROR(
          dcfs::WriteStringToFile(absl::StrCat(result, ".full"), "one\ntwo\n"));
      absl::PrintF("- output mismatch (%s lines shown)\n", lines);
      failures.push_back(id);
    } else {
      absl::PrintF(" 1s\n");
    }
  }
  absl::PrintF("Ran: %s\n", absl::StrJoin(ran, " "));
  if (interrupted) absl::PrintF("Interrupted!\n");
  if (!not_run.empty()) {
    absl::PrintF("Not run: %s\n", absl::StrJoin(not_run, " "));
  }
  if (!failures.empty()) {
    absl::PrintF("Failures: %s\n", absl::StrJoin(failures, " "));
  }
  return absl::OkStatus();
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> ids(words.begin() + 1, words.end());
  absl::Status checked = Check(ids);
  if (!checked.ok()) absl::PrintF("fake check: %s\n", checked.ToString());
  // As check's after a failure: the runner must not go by it.
  return EXIT_FAILURE;
}
