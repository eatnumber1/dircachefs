// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CI's test driver (it was a bash script): `bazel test` of the suite or
// of one shard of it, through the Bazel gate. The arguments are Bazel's, bar
// the ones ParseOptions consumes. After the tests it says which accelerator
// they used, and a failed run's logs are kept in ci-test-logs/. The effects
// (running programs, files, output) are a CiHost's, so a test scripts them.
//   --targets=LABEL,-LABEL...  tests these, with nothing listed or dealt out
#ifndef DCFS_TOOLS_CI_TEST_DRIVER_H_
#define DCFS_TOOLS_CI_TEST_DRIVER_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/text_files.h"

namespace dcfs {

struct CiProcessResult {
  int exit_code = 0;
  std::string output = {};  // the standard output, when it was asked for
};

class CiHost {
 public:
  CiHost() = default;
  CiHost(const CiHost &) = delete;
  CiHost &operator=(const CiHost &) = delete;
  CiHost(CiHost &&) = delete;
  CiHost &operator=(CiHost &&) = delete;
  // Out of line (ci_test_driver.cc), so that the vtable is emitted once.
  virtual ~CiHost();

  // Runs `argv` to its end; argv[0] is looked up in PATH unless it has a '/'.
  // The child's standard error is the caller's. Its standard output is
  // returned when `capture_stdout`, else the caller's. A child that dies of
  // a signal has exit code 128 plus the signal, as a shell reports it.
  virtual absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                              bool capture_stdout) = 0;
  // mkdir -p.
  virtual absl::Status MakeDirectories(std::string_view path) = 0;
  // A new file holding `contents`; its path.
  virtual absl::StatusOr<std::string> WriteTemporaryFile(
      std::string_view contents) = 0;
  virtual void RemoveFile(std::string_view path) = 0;
  // As ReadTextFile and WriteTextFile (tools/text_files.h).
  virtual absl::StatusOr<std::string> ReadFile(std::string_view path) = 0;
  virtual absl::Status WriteFile(std::string_view path, std::string_view text,
                                 OldText old_text) = 0;
  // What tools/ci_test_logs.h does for the tests of the last `bazel test`:
  // their logs copied to ci-test-logs/`label`, and the line that says which
  // accelerator they used.
  virtual absl::Status KeepTestLogs(std::string_view label) = 0;
  virtual std::string AcceleratorLine() = 0;
  // Standard output and standard error, written at once.
  virtual void Out(std::string_view text) = 0;
  virtual void Err(std::string_view text) = 0;
};

// The environment variables the driver reads.
struct CiEnvironment {
  bool kvm = false;          // DCFS_CI_KVM is 1
  bool executors = false;    // DCFS_CI_EXECUTORS is 1: BuildBuddy runs actions
  std::string profile = {};  // DCFS_CI_PROFILE, or empty
  std::string summary = {};  // GITHUB_STEP_SUMMARY, or empty
};

// The tags of the tests that boot a guest, by its number of processors: every
// one of them has one (//tools:test_needs_test). They stay off BuildBuddy's
// executors, which have no KVM. User-Mode Linux needs none, but one of its
// guests, cancel_test_uml, which takes 83 s on a runner under ASan, was not
// done there after 735 s (2026-12-28).
inline constexpr std::string_view kCiGuestTags[] = {"cpu:1", "cpu:2", "cpu:3",
                                                    "cpu:4"};

// The command that gives Bazel `args`: the tools/bazel of the checkout.
std::vector<std::string> CiBazelArgv(std::span<const std::string> args);

// The options that write Bazel's profile to `profile`, whose directory is
// made.
absl::StatusOr<std::vector<std::string>> CiProfileArgs(std::string_view profile,
                                                       CiHost &host);

// `profile` with `-NAME` before its `.json.gz`: the profile of one of the
// Bazel commands of a job that runs several.
std::string CiProfileNamed(std::string_view profile, std::string_view name);

// Keeps the logs of the last run under `label`, and says so if it cannot.
void CiKeepLogs(std::string_view label, CiHost &host);

// Runs the driver on `args` (the command line without the program's name);
// the exit status of the command.
int DriveCiTest(std::span<const std::string> args,
                const CiEnvironment &environment, CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_TEST_DRIVER_H_
