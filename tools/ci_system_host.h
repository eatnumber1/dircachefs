// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The CiHost (ci_test_driver.h) of a real run: child processes, files and the
// process's own standard output and error.
#ifndef DCFS_TOOLS_CI_SYSTEM_HOST_H_
#define DCFS_TOOLS_CI_SYSTEM_HOST_H_

#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/ci_test_driver.h"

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
  void Out(std::string_view text) override;
  void Err(std::string_view text) override;

 private:
  std::string path_;
  std::string temporary_directory_;
};

// The process's environment variables by name.
using CiVariables = std::map<std::string, std::string, std::less<>>;

// What a run of the driver in the environment `variables` uses: its CiHost,
// with PATH and the directory of temporary files (TMPDIR, else /tmp), and
// the variables the driver reads.
CiSystemHost CiHostFor(const CiVariables &variables);
CiEnvironment CiEnvironmentFor(const CiVariables &variables);

// `bazel run` starts a program in its runfiles, and the driver's paths are
// the checkout's: goes to BUILD_WORKSPACE_DIRECTORY, which it sets, if there
// is one.
absl::Status CiEnterWorkspace(const CiVariables &variables);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_SYSTEM_HOST_H_
