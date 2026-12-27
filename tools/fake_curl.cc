// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A curl for the test of //tools:buildbuddy_log: it appends what it was
// started with (its arguments, its environment and its standard input) to
// $TEST_TMPDIR/curl.record, and answers by the URL it finds in its standard
// input: GetAction with $TEST_TMPDIR/actions.json (actions2.json for a request
// with a page_token), GetFile with the request line, the usage download with
// $TEST_TMPDIR/usage.csv, and, if actions2.json says
// ENDLESS, a next page token longer than the request's for every page after the
// first, and a URL with "Kill" in it with a SIGKILL of itself, and a URL with
// "Fail" in it with a hostile 403 that prints the whole of its standard input
// and exits 22, as curl --fail does.
#include <fcntl.h>
// SIGKILL: misc-include-cleaner attributes the signal numbers to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): it is defined here.
#include <signal.h>
#include <unistd.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"

namespace {

absl::Status Run() {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  std::string directory = environment["TEST_TMPDIR"];
  ASSIGN_OR_RETURN(std::string arguments,
                   dcfs::ReadFileToString("/proc/self/cmdline"));
  ASSIGN_OR_RETURN(std::string variables,
                   dcfs::ReadFileToString("/proc/self/environ"));
  // The standard input is a socket, which open(2) of /dev/stdin refuses.
  dcfs::BorrowedFd standard_input(STDIN_FILENO);
  ASSIGN_OR_RETURN(std::string input, dcfs::ReadAll(standard_input.get()));
  // 0644: a file for the test to read.
  constexpr auto kMode = 0644;
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor record,
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, directory + "/curl.record",
                          O_WRONLY | O_CREAT | O_APPEND, kMode));
  std::string entry = absl::StrCat(
      "ARGV\n", absl::StrReplaceAll(arguments, {{std::string(1, '\0'), "\n"}}),
      "\nENV\n", absl::StrReplaceAll(variables, {{std::string(1, '\0'), "\n"}}),
      "\nSTDIN\n", input, "\nEND\n");
  ASSIGN_OR_RETURN(size_t written,
                   dcfs::BackingWrite(record, entry.data(), entry.size()));
  static_cast<void>(written);
  if (absl::StrContains(input, "Kill")) {
    return dcfs::syscalls::kill(dcfs::syscalls::getpid(), SIGKILL);
  }
  if (absl::StrContains(input, "Fail")) {
    absl::FPrintF(stdout, "%s\n403", input);
    return absl::InternalError("fail");
  }
  if (absl::StrContains(input, "GetAction")) {
    std::string page = absl::StrContains(input, "page_token") ? "actions2.json"
                                                              : "actions.json";
    ASSIGN_OR_RETURN(std::string actions,
                     dcfs::ReadFileToString(directory + "/" + page));
    if (actions == "ENDLESS") {
      // A page with no actions whose next token is the request's, longer.
      constexpr std::string_view kMarker = R"(page_token\":\")";
      size_t start = input.find(kMarker) + kMarker.size();
      std::string token = input.substr(start, input.find('\\', start) - start);
      actions =
          absl::StrCat(R"({"action":[],"nextPageToken":")", token, "x\"}");
    }
    absl::FPrintF(stdout, "%s\n200", actions);
    return absl::OkStatus();
  }
  if (absl::StrContains(input, "/usage/download?")) {
    ASSIGN_OR_RETURN(std::string usage,
                     dcfs::ReadFileToString(directory + "/usage.csv"));
    absl::FPrintF(stdout, "%s\n200", usage);
    return absl::OkStatus();
  }
  std::string data;
  for (std::string_view line : absl::StrSplit(input, '\n')) {
    if (absl::StartsWith(line, "data-raw = ")) data = std::string(line);
  }
  absl::FPrintF(stdout, "%s\n200", data);
  return absl::OkStatus();
}

}  // namespace

int main() {
  constexpr int kFailed = 22;
  return Run().ok() ? 0 : kFailed;
}
