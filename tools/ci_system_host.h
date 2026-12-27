// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The CiHost (ci_test_driver.h) of a real run: child processes, files and the
// process's own standard output and error.
#ifndef DCFS_TOOLS_CI_SYSTEM_HOST_H_
#define DCFS_TOOLS_CI_SYSTEM_HOST_H_

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "tools/ci_test_driver.h"
#include "tools/text_files.h"

namespace dcfs {

class CiSystemHost : public CiHost {
 public:
  // `path` is PATH, where programs are looked up; `temporary_directory` is
  // where WriteTemporaryFile makes its files.
  CiSystemHost(std::string path, std::string temporary_directory)
      : path_(std::move(path)),
        temporary_directory_(std::move(temporary_directory)) {}

  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool capture_stdout) override;
  absl::Status MakeDirectories(std::string_view path) override;
  absl::StatusOr<std::string> WriteTemporaryFile(
      std::string_view contents) override;
  void RemoveFile(std::string_view path) override;
  absl::StatusOr<std::string> ReadFile(std::string_view path) override;
  absl::Status WriteFile(std::string_view path, std::string_view text,
                         OldText old_text) override;
  absl::Status KeepTestLogs(std::string_view label) override;
  std::string AcceleratorLine() override;
  void Out(std::string_view text) override;
  void Err(std::string_view text) override;

  // From now on Run sends its child the signals that `signals` (a signalfd
  // whose signals the process has blocked) yields: bedrock/subprocess.h says
  // how.
  void ForwardSignals(FileDescriptor signals) { signals_ = std::move(signals); }

 private:
  std::optional<FileDescriptor> signals_;
  std::string path_;
  std::string temporary_directory_;
};

// The process's environment variables by name.
using CiVariables = absl::btree_map<std::string, std::string, std::less<>>;

// What a run of the driver in the environment `variables` uses: its CiHost,
// with PATH and the directory of temporary files (TMPDIR, else /tmp), and
// the variables the driver reads.
CiSystemHost CiHostFor(const CiVariables &variables);
CiEnvironment CiEnvironmentFor(const CiVariables &variables);

// `bazel run` starts a program in its runfiles, and the driver's paths are
// the checkout's: goes to BUILD_WORKSPACE_DIRECTORY, which it sets, if there
// is one.
absl::Status CiEnterWorkspace(const CiVariables &variables);

// Has `host` pass SIGINT and SIGTERM to the programs it runs. GitHub ends a
// step that reaches its timeout by signalling only the step's own process
// (SIGINT, SIGTERM, then SIGKILL), so the driver, which runs the Bazel gate,
// must pass them on: else the gate and `bazel test` run on as orphans and hold
// the Bazel server's lock. Blocks the two signals in the calling thread, so
// it comes before any other thread starts.
absl::Status CiForwardSignals(CiSystemHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_SYSTEM_HOST_H_
